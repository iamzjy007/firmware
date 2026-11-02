import hashlib
import json
import os
import re
import shutil
import uuid
from datetime import timedelta
from pathlib import Path
from django.conf import settings
from django.contrib.auth import authenticate, get_user_model, login, logout
from django.contrib.auth.password_validation import validate_password
from django.core.exceptions import ValidationError as DjangoValidationError
from django.db import IntegrityError, connection, transaction
from django.db.models import Count, Q, Sum
from django.http import FileResponse, Http404, HttpResponse, JsonResponse
from django.middleware.csrf import get_token
from django.shortcuts import get_object_or_404
from django.utils import timezone
from django.utils.decorators import method_decorator
from django.views.decorators.csrf import csrf_protect, ensure_csrf_cookie
from django.views.decorators.http import require_GET
from rest_framework import mixins, permissions, serializers, status, viewsets
from rest_framework.decorators import action
from rest_framework.exceptions import NotAuthenticated, PermissionDenied, ValidationError
from rest_framework.response import Response
from rest_framework.views import APIView
from . import models
from .access import effective, manageable, managed_tenants, platform, require_role, tenant_role, visible
from .security import device_from_request, new_device_token, throttle
from .serializers import AuditSerializer, ContentSerializer, DeviceSerializer, JobSerializer, MembershipSerializer, ReceiptSerializer, SubscriptionSerializer, TenantSerializer

User = get_user_model()

def audit(user,tenant,verb,target,details=None):
    event=models.AuditEvent.objects.create(actor=user if user and user.is_authenticated else None, tenant_id=tenant, action=verb, target=str(target), details=details or {})
    if models.AuditEvent.objects.filter(tenant_id=tenant).count()>2000:
        keep=models.AuditEvent.objects.filter(tenant_id=tenant).order_by('-id').values('pk')[:2000]
        models.AuditEvent.objects.filter(tenant_id=tenant).exclude(pk__in=keep).delete()

def user_data(user):
    return {'id':user.pk,'username':user.username,'email':user.email,'is_platform_admin':platform(user),
            'memberships':MembershipSerializer(user.church_memberships.filter(tenant__is_active=True).select_related('tenant','user'),many=True).data,
            'subscriptions':SubscriptionSerializer(models.Subscription.objects.filter(user=user).select_related('tenant'),many=True).data}

def valid_account(data):
    if not isinstance(data,dict): raise ValidationError("请求必须为对象。")
    if not isinstance(data.get('username'),str): raise ValidationError({'username':'请输入用户名。'})
    username = data['username'].strip()
    if not re.fullmatch(r'[\w.@+-]{3,150}',username): raise ValidationError({'username':'用户名须为3-150位字母、数字或.@+-_。'})
    password = data.get('password','')
    if not isinstance(password,str) or len(password)>256: raise ValidationError({'password':'无效密码。'})
    email = serializers.EmailField(required=False,allow_blank=True).run_validation(data.get('email',''))
    user = User(username=username,email=email)
    try: validate_password(password,user)
    except DjangoValidationError as exc: raise ValidationError({'password':exc.messages})
    return username,email,password

@require_GET
@ensure_csrf_cookie
def csrf(request): return JsonResponse({'csrfToken':get_token(request)})

@method_decorator(csrf_protect,name='dispatch')
class RegisterView(APIView):
    permission_classes = [permissions.AllowAny]
    authentication_classes = []
    def post(self,request):
        if not settings.BOOKSTORE_REGISTRATION: raise PermissionDenied('暂不开放注册。')
        throttle(request,'register',limit=10,seconds=3600)
        username,email,password = valid_account(request.data)
        try:
            with transaction.atomic():
                user = User.objects.create_user(username=username,email=email,password=password)
                audit(user,None,'account.register',user.pk)
        except IntegrityError: raise ValidationError({'username':'该用户名不可用。'})
        login(request._request,user)
        return Response({**user_data(user),'csrfToken':get_token(request._request)},status=201)

@method_decorator(csrf_protect,name='dispatch')
class LoginView(APIView):
    permission_classes = [permissions.AllowAny]
    authentication_classes = []
    def post(self,request):
        if not isinstance(request.data.get('password',''),str): raise ValidationError('无效登录参数。')
        username = str(request.data.get('username',''))[:150]
        throttle(request,'login.ip',limit=30,seconds=300)
        throttle(request,'login.account',limit=10,seconds=300,subject=username)
        user = authenticate(request._request,username=username,password=request.data.get('password',''))
        if not user: return Response({'detail':'用户名或密码不正确。'},status=401)
        login(request._request,user)
        return Response({**user_data(user),'csrfToken':get_token(request._request)})

@method_decorator(csrf_protect,name='dispatch')
class LogoutView(APIView):
    permission_classes = [permissions.AllowAny]
    def post(self,request):
        logout(request._request)
        return Response({'ok':True,'csrfToken':get_token(request._request)})

class MeView(APIView):
    permission_classes = [permissions.IsAuthenticated]
    def get(self,request): return Response(user_data(request.user))

@require_GET
def health(request):
    try:
        with connection.cursor() as cursor: cursor.execute('SELECT 1')
        return JsonResponse({'ok':True,'status':'ok'})
    except Exception: return JsonResponse({'ok':False,'status':'database_unavailable'},status=503)

class CapabilitiesView(APIView):
    permission_classes = [permissions.AllowAny]
    def get(self,request):
        from library_pipeline import capabilities
        return Response({'pipeline':capabilities(),'max_upload_bytes':settings.BOOKSTORE_MAX_UPLOAD_BYTES,'device_firmware_connected':False,'payments_enabled':False})

class AccountsView(APIView):
    permission_classes = [permissions.IsAuthenticated]
    def get(self,request):
        if not platform(request.user): raise PermissionDenied()
        qs = User.objects.order_by('-id')
        if request.query_params.get('search'): qs = qs.filter(username__icontains=request.query_params['search'][:100])
        return Response({'count':qs.count(),'results':list(qs.values('id','username','email','is_active','is_superuser')[:100]),'next':None,'previous':None})
    def post(self,request):
        if not platform(request.user): raise PermissionDenied()
        username,email,password = valid_account(request.data)
        try: user = User.objects.create_user(username=username,email=email,password=password)
        except IntegrityError: raise ValidationError({'username':'用户名不可用。'})
        audit(request.user,None,'account.create',user.pk)
        return Response(user_data(user),status=201)

class TenantViewSet(mixins.ListModelMixin,mixins.RetrieveModelMixin,mixins.CreateModelMixin,mixins.UpdateModelMixin,viewsets.GenericViewSet):
    lookup_value_regex = r'\d+'
    serializer_class = TenantSerializer
    def get_queryset(self):
        qs = models.Tenant.objects.all() if platform(self.request.user) else models.Tenant.objects.filter(is_active=True)
        if self.request.query_params.get('slug'): qs = qs.filter(slug=self.request.query_params['slug'])
        return qs.order_by('name')
    def create(self,request,*args,**kwargs):
        if not platform(request.user): raise PermissionDenied()
        serializer = self.get_serializer(data=request.data); serializer.is_valid(raise_exception=True)
        username = request.data.get('owner_username')
        owner = get_object_or_404(User,username=username,is_active=True) if username else None
        with transaction.atomic():
            tenant = serializer.save()
            if owner: models.Membership.objects.create(tenant=tenant,user=owner,role='owner')
            audit(request.user,tenant.pk,'tenant.create',tenant.pk)
        return Response(self.get_serializer(tenant).data,status=201)
    def update(self,request,*args,**kwargs):
        tenant = self.get_object(); require_role(request.user,tenant.pk,['owner'])
        if 'is_active' in request.data and not platform(request.user): raise PermissionDenied('仅平台可停用教会空间。')
        result = super().update(request,*args,**kwargs)
        audit(request.user,tenant.pk,'tenant.update',tenant.pk)
        return result
    @action(detail=True,methods=['get','post'])
    def members(self,request,pk=None):
        tenant = self.get_object(); require_role(request.user,tenant.pk,['owner'])
        if request.method == 'GET':
            qs = models.Membership.objects.filter(tenant=tenant).select_related('tenant','user')
            return Response({'count':qs.count(),'results':MembershipSerializer(qs[:200],many=True).data,'next':None,'previous':None})
        role = request.data.get('role')
        if role not in models.ROLES: raise ValidationError({'role':'无效角色。'})
        user = get_object_or_404(User,username=request.data.get('username'),is_active=True)
        with transaction.atomic():
            models.Tenant.objects.select_for_update().get(pk=tenant.pk)
            current = models.Membership.objects.filter(tenant=tenant,user=user).first()
            if current and current.role=='owner' and role!='owner' and not models.Membership.objects.filter(tenant=tenant,role='owner').exclude(pk=current.pk).exists(): raise ValidationError('不能移除最后一位负责人。')
            membership,_ = models.Membership.objects.update_or_create(tenant=tenant,user=user,defaults={'role':role})
            audit(request.user,tenant.pk,'membership.assign',membership.pk,{'role':role})
        return Response(MembershipSerializer(membership).data)
    @action(detail=True,methods=['delete'],url_path=r'members/(?P<membership_id>\d+)')
    def remove_member(self,request,pk=None,membership_id=None):
        tenant = self.get_object(); require_role(request.user,tenant.pk,['owner'])
        with transaction.atomic():
            models.Tenant.objects.select_for_update().get(pk=tenant.pk)
            member = get_object_or_404(models.Membership,pk=membership_id,tenant=tenant)
            if member.role=='owner' and not models.Membership.objects.filter(tenant=tenant,role='owner').exclude(pk=member.pk).exists(): raise ValidationError('不能移除最后一位负责人。')
            audit(request.user,tenant.pk,'membership.remove',member.pk); member.delete()
        return Response(status=204)

class SubscriptionViewSet(mixins.ListModelMixin,mixins.CreateModelMixin,mixins.UpdateModelMixin,mixins.DestroyModelMixin,viewsets.GenericViewSet):
    lookup_value_regex = r'\d+'
    permission_classes = [permissions.IsAuthenticated]
    serializer_class = SubscriptionSerializer
    def get_queryset(self): return models.Subscription.objects.filter(user=self.request.user).select_related('tenant').order_by('-created_at')
    def create(self,request,*args,**kwargs):
        serializer = self.get_serializer(data=request.data); serializer.is_valid(raise_exception=True)
        tenant = serializer.validated_data['tenant']
        if not tenant.is_active: raise ValidationError('教会空间暂不可订阅。')
        if models.Subscription.objects.filter(user=request.user).count()>=30 and not models.Subscription.objects.filter(user=request.user,tenant=tenant).exists(): raise ValidationError('最多订阅30个教会空间。')
        item,_ = models.Subscription.objects.update_or_create(user=request.user,tenant=tenant,defaults={'channels':serializer.validated_data['channels']})
        return Response(self.get_serializer(item).data,status=201)
    def perform_update(self,serializer):
        if 'tenant' in serializer.validated_data and serializer.validated_data['tenant'].pk != serializer.instance.tenant_id: raise ValidationError('不能转移订阅归属。')
        serializer.save()


def check_queue_quota(content,user):
    if models.Job.objects.filter(content__tenant_id=content.tenant_id).count()>=500:
        raise ValidationError('作业历史配额已满，请联系管理员或等待保留期清理。')
    active = models.Job.objects.filter(status__in=['queued','running'])
    if active.filter(content=content).exists(): raise ValidationError('该内容已有活动作业。')
    if active.filter(content__tenant_id=content.tenant_id).count()>=5 or active.count()>=40: raise ValidationError('转换队列已满，请稍后再试。')

def check_storage_quota(content,user,size):
    from .quotas import QuotaExceeded, ensure_storage_quota
    try: ensure_storage_quota(content,user,size)
    except (QuotaExceeded,OSError) as error: raise ValidationError(str(error) if isinstance(error,QuotaExceeded) else '存储暂不可用。')

class ContentViewSet(viewsets.ModelViewSet):
    lookup_value_regex = r'\d+'
    serializer_class = ContentSerializer
    def get_queryset(self):
        user = self.request.user
        if self.action=='list':
            if self.request.query_params.get('manage')=='1':
                if not user.is_authenticated: raise NotAuthenticated()
                qs = manageable(user)
            elif self.request.query_params.get('library')=='1':
                if not user.is_authenticated: raise NotAuthenticated()
                qs = visible(user,library=True)
            else: qs = visible(user)
        else:
            qs = models.Content.objects.filter(Q(pk__in=manageable(user).values('pk')) | Q(pk__in=visible(user).values('pk')))
        qs = qs.select_related('tenant','created_by','reviewed_by')
        if 'tenant' in self.request.query_params:
            tenant = self.request.query_params['tenant']
            qs = qs.filter(tenant__isnull=True) if tenant in ['null','platform'] else qs.filter(tenant_id=tenant) if tenant.isdigit() else qs.none()
        for field in ['kind','status']:
            if self.request.query_params.get(field): qs = qs.filter(**{field:self.request.query_params[field]})
        if self.request.query_params.get('search'): qs = qs.filter(Q(title__icontains=self.request.query_params['search'][:100])|Q(author__icontains=self.request.query_params['search'][:100]))
        return qs.order_by('-created_at')
    def perform_create(self,serializer):
        tenant = serializer.validated_data.get('tenant')
        require_role(self.request.user,tenant.pk if tenant else None,['owner','editor'])
        if tenant and not tenant.is_active: raise ValidationError('教会空间已停用。')
        if models.Content.objects.filter(tenant=tenant).count()>=1000: raise ValidationError('内容条目已达配额。')
        content = serializer.save(created_by=self.request.user)
        audit(self.request.user,content.tenant_id,'content.create',content.pk)
    def update(self,request,*args,**kwargs):
        with transaction.atomic():
            content = self.get_object()
            content = models.Content.objects.select_for_update().get(pk=content.pk)
            require_role(request.user,content.tenant_id,['owner','editor'])
            if content.status not in ['draft','ready','failed','withdrawn']: raise ValidationError('请先撤回已发布内容或结束审核/转换。')
            serializer = self.get_serializer(content,data=request.data,partial=kwargs.get('partial',False)); serializer.is_valid(raise_exception=True)
            resets={}
            if content.kind!='book' and (content.artifact or content.render_required or content.kind=='frame') and any(key in serializer.validated_data and serializer.validated_data[key]!=getattr(content,key) for key in ['title','body','metadata']):
                resets={'artifact':'','profile':'','file_sha256':'','package_sha256':'','size_bytes':0,'preview':'','warnings':[],'render_required':True}
            serializer.save(status='draft',reviewed_by=None,review_reason='',version=content.version+1,**resets)
            audit(request.user,content.tenant_id,'content.update',content.pk)
        return Response(serializer.data)
    def destroy(self,request,*args,**kwargs):
        content = self.get_object(); require_role(request.user,content.tenant_id,['owner','editor'])
        if content.status not in ['draft','failed'] or content.jobs.exists() or models.Receipt.objects.filter(content=content).exists(): raise ValidationError('有发布或作业历史的内容请撤回，不可直接删除。')
        audit(request.user,content.tenant_id,'content.delete',content.pk)
        paths = [f.path for f in [content.source,content.artifact] if f]
        content.delete()
        for p in paths:
            try: Path(p).unlink(missing_ok=True)
            except OSError: pass
        return Response(status=204)
    @action(detail=True,methods=['post'])
    def upload(self,request,pk=None):
        content = self.get_object(); require_role(request.user,content.tenant_id,['owner','editor'])
        if content.status not in ['draft','ready','failed','withdrawn']: raise ValidationError('当前状态不可替换原稿。')
        uploaded = request.FILES.get('file')
        if not uploaded: raise ValidationError({'file':'请选择文件。'})
        suffix = Path(uploaded.name).suffix.lower()
        allowed = {'.txt','.epub','.epb','.pdf','.mobi','.azw3'} if content.kind=='book' else {'.jpg','.jpeg','.png','.bmp'}
        if suffix not in allowed: raise ValidationError({'file':'不支持该源格式。请查看处理能力。'})
        if not 0 < uploaded.size <= settings.BOOKSTORE_MAX_UPLOAD_BYTES: raise ValidationError({'file':'文件为空或超过上传上限。'})
        check_storage_quota(content,request.user,uploaded.size)
        check_queue_quota(content,request.user)
        relative = f'sources/{content.tenant_id or "platform"}/{request.user.pk}/{uuid.uuid4().hex}{suffix}'
        destination = Path(settings.MEDIA_ROOT)/relative; destination.parent.mkdir(parents=True,exist_ok=True)
        count=0
        try:
            with destination.open('xb') as target:
                for chunk in uploaded.chunks():
                    count+=len(chunk)
                    if count>settings.BOOKSTORE_MAX_UPLOAD_BYTES: raise ValidationError('上传超过上限。')
                    target.write(chunk)
            with transaction.atomic():
                content = models.Content.objects.select_for_update().get(pk=content.pk)
                require_role(request.user,content.tenant_id,['owner','editor'])
                if content.status not in ['draft','ready','failed','withdrawn']: raise ValidationError('内容状态已改变，请重试。')
                check_queue_quota(content,request.user); check_storage_quota(content,request.user,0)
                old_source = content.source.name
                content.render_required=content.kind!='book'
                content.source=relative; content.source_name=Path(uploaded.name).name[:255]; content.source_size_bytes=count
                content.status='processing'; content.reviewed_by=None; content.version+=1
                content.artifact=''; content.profile=''; content.file_sha256=''; content.package_sha256=''; content.size_bytes=0; content.preview=''; content.warnings=[]
                content.save()
                job = models.Job.objects.create(content=content,created_by=request.user,kind='convert' if content.kind=='book' else 'render')
                audit(request.user,content.tenant_id,'content.upload',content.pk,{'job_id':job.pk,'bytes':count})
            if old_source:
                try: (Path(settings.MEDIA_ROOT)/old_source).unlink(missing_ok=True)
                except OSError: pass
        except OSError:
            destination.unlink(missing_ok=True)
            raise ValidationError('存储暂不可用，未提交作业。')
        except Exception:
            destination.unlink(missing_ok=True); raise
        return Response({'content':self.get_serializer(content).data,'job':JobSerializer(job).data},status=202)
    @action(detail=True,methods=['post'])
    def render(self,request,pk=None):
        with transaction.atomic():
            content = self.get_object()
            content = models.Content.objects.select_for_update().get(pk=content.pk)
            require_role(request.user,content.tenant_id,['owner','editor'])
            if content.kind=='book' or content.status not in ['draft','ready','failed','withdrawn']: raise ValidationError('当前内容不可渲染。')
            check_queue_quota(content,request.user)
            if request.data:
                serializer = self.get_serializer(content,data={k:v for k,v in request.data.items() if k in ['body','metadata']},partial=True)
                serializer.is_valid(raise_exception=True); content=serializer.save()
            if len(content.title)+len(content.body)>1600: raise ValidationError('相框卡片文字过长，请缩短至1600字以内。')
            content.render_required=True
            content.status='processing'; content.reviewed_by=None; content.version+=1
            content.artifact=''; content.profile=''; content.file_sha256=''; content.package_sha256=''; content.size_bytes=0; content.preview=''; content.warnings=[]
            content.save()
            job = models.Job.objects.create(content=content,created_by=request.user,kind='render')
            audit(request.user,content.tenant_id,'content.render',content.pk,{'job_id':job.pk})
        return Response({'content':self.get_serializer(content).data,'job':JobSerializer(job).data},status=202)
    def transition(self,request,name):
        with transaction.atomic():
            content = self.get_object()
            content = models.Content.objects.select_for_update().get(pk=content.pk)
            require_role(request.user,content.tenant_id,['owner','editor'] if name=='submit' else ['owner','reviewer'])
            expected = {'submit':['draft','ready','withdrawn'],'approve':['pending_review'],'reject':['pending_review','approved'],'publish':['approved'],'withdraw':['published','approved','pending_review']}
            if content.status not in expected[name]: raise ValidationError(f'当前状态 {content.status} 不允许该操作。')
            if name in ['submit','approve','publish']:
                if not content.license_holder.strip() or not content.license_declaration.strip(): raise ValidationError('必须填写内容权利人与授权声明。')
                if content.render_required: raise ValidationError('卡片内容已变更，必须重新渲染并检查成品。')
                if content.kind in ['book','frame'] and (not content.artifact or not content.file_sha256): raise ValidationError('先转换/渲染并检查成品。')
                if content.kind not in ['book','frame'] and not content.body.strip() and not content.artifact: raise ValidationError('内容不能为空。')
                if content.expires_at and content.expires_at<=timezone.now(): raise ValidationError('内容已超过失效时间。')
            content.status = {'submit':'pending_review','approve':'approved','reject':'draft','publish':'published','withdraw':'withdrawn'}[name]
            content.review_reason = str(request.data.get('reason',''))[:2000]
            if name=='approve': content.reviewed_by=request.user
            if name=='publish':
                content.publish_at=content.publish_at or timezone.now()
                if not content.artifact:
                    data=content.body.encode('utf-8'); content.profile='TEXT-CARD/1.0'; content.size_bytes=len(data); content.file_sha256=hashlib.sha256(data).hexdigest()
            if name in ['reject','withdraw']: content.reviewed_by=None
            content.save(); audit(request.user,content.tenant_id,'content.'+name,content.pk,{'self_review':name=='approve' and content.created_by_id==request.user.pk})
        return Response(self.get_serializer(content).data)
    @action(detail=True,methods=['post'])
    def submit(self,request,pk=None): return self.transition(request,'submit')
    @action(detail=True,methods=['post'])
    def approve(self,request,pk=None): return self.transition(request,'approve')
    @action(detail=True,methods=['post'])
    def reject(self,request,pk=None): return self.transition(request,'reject')
    @action(detail=True,methods=['post'])
    def publish(self,request,pk=None): return self.transition(request,'publish')
    @action(detail=True,methods=['post'])
    def withdraw(self,request,pk=None): return self.transition(request,'withdraw')
    @action(detail=True,methods=['get'])
    def source(self,request,pk=None):
        content=self.get_object(); require_role(request.user,content.tenant_id)
        return private_file(content.source,content.source_name or 'source')
    @action(detail=True,methods=['get'],permission_classes=[permissions.AllowAny])
    def artifact(self,request,pk=None):
        # Session auth is still present through Django middleware. Bearer tokens
        # are deliberately NOT an authentication class for the management API.
        content=get_object_or_404(models.Content,pk=pk)
        device=device_from_request(request,required=False)
        user=device.owner if device else request.user
        permitted = visible(user,library=bool(device)).filter(pk=content.pk).exists()
        if not device and tenant_role(user,content.tenant_id) in ['owner','editor','reviewer']: permitted=True
        if device:
            profiles=device.capabilities.get('profiles',[])
            manifest=models.Manifest.objects.filter(device=device,valid_until__gt=timezone.now()).order_by('-created_at').first()
            granted=bool(manifest and any(item['content_id']==content.pk and item['file_sha256']==content.file_sha256 for item in manifest.payload.get('assets',[])))
            permitted=permitted and content.profile in profiles and granted
        if not permitted: raise Http404()
        if content.artifact: return private_file(content.artifact,content.title+('.epb' if content.kind=='book' else '.jpg'))
        if content.kind not in ['book','frame'] and content.body:
            response=HttpResponse(content.body,content_type='text/plain; charset=utf-8'); response['Cache-Control']='private, no-store'; response['Content-Disposition']='attachment; filename="content.txt"'; return response
        raise Http404()

def private_file(field,filename):
    if not field: raise Http404()
    try:
        root=Path(settings.MEDIA_ROOT).resolve(); path=Path(field.path).resolve()
        if not path.is_relative_to(root) or not path.is_file(): raise Http404()
        response=FileResponse(path.open('rb'),as_attachment=True,filename=filename)
        response['Cache-Control']='private, no-store'; response['X-Content-Type-Options']='nosniff'
        return response
    except OSError: raise Http404()

class JobViewSet(mixins.ListModelMixin,mixins.RetrieveModelMixin,viewsets.GenericViewSet):
    lookup_value_regex = r'\d+'
    permission_classes=[permissions.IsAuthenticated]
    serializer_class=JobSerializer
    def get_queryset(self):
        qs=models.Job.objects.filter(content_id__in=manageable(self.request.user).values('pk')).select_related('content').order_by('-created_at')
        if self.request.query_params.get('tenant','').isdigit(): qs=qs.filter(content__tenant_id=self.request.query_params['tenant'])
        if self.request.query_params.get('status'): qs=qs.filter(status=self.request.query_params['status'])
        return qs
    @action(detail=True,methods=['post'])
    def cancel(self,request,pk=None):
        with transaction.atomic():
            job=self.get_object(); require_role(request.user,job.content.tenant_id,['owner','editor'])
            if job.status not in ['queued','running']: raise ValidationError('该作业已经结束。')
            job.cancel_requested=True
            if job.status=='queued':
                job.status='cancelled'; job.finished_at=timezone.now()
                models.Content.objects.filter(pk=job.content_id,status='processing').update(status='draft',updated_at=timezone.now())
            job.save(); audit(request.user,job.content.tenant_id,'job.cancel',job.pk)
        return Response(self.get_serializer(job).data)
    @action(detail=True,methods=['post'])
    def retry(self,request,pk=None):
        with transaction.atomic():
            job=self.get_object(); content=job.content; require_role(request.user,content.tenant_id,['owner','editor'])
            if job.status not in ['failed','cancelled'] or content.status not in ['failed','draft','ready']: raise ValidationError('当前状态不可重试。')
            check_queue_quota(content,request.user)
            new=models.Job.objects.create(content=content,created_by=request.user,kind=job.kind)
            content.status='processing'; content.reviewed_by=None; content.save()
            audit(request.user,content.tenant_id,'job.retry',new.pk,{'previous_job':job.pk})
        return Response(self.get_serializer(new).data,status=202)

class AuditViewSet(mixins.ListModelMixin,viewsets.GenericViewSet):
    lookup_value_regex = r'\d+'
    permission_classes=[permissions.IsAuthenticated]
    serializer_class=AuditSerializer
    def get_queryset(self):
        qs=models.AuditEvent.objects.all() if platform(self.request.user) else models.AuditEvent.objects.filter(tenant_id__in=managed_tenants(self.request.user))
        if self.request.query_params.get('tenant','').isdigit(): qs=qs.filter(tenant_id=self.request.query_params['tenant'])
        return qs.select_related('actor').order_by('-created_at')

class StatsView(APIView):
    permission_classes=[permissions.IsAuthenticated]
    def get(self,request):
        qs=manageable(request.user); tenant=request.query_params.get('tenant')
        if tenant:
            if not tenant.isdigit(): raise ValidationError('无效教会。')
            require_role(request.user,int(tenant)); qs=qs.filter(tenant_id=int(tenant))
        jobs=models.Job.objects.filter(content_id__in=qs.values('pk'))
        receipts=models.Receipt.objects.filter(content_id__in=qs.values('pk'))
        counts={kind:receipts.filter(status=kind).count() for kind in ['downloaded','applied','displayed','failed']}
        subscriptions=models.Subscription.objects.filter(tenant_id__in=qs.exclude(tenant__isnull=True).values('tenant_id')).count()
        return Response({'contents_total':qs.count(),'published':qs.filter(status='published').count(),'pending_review':qs.filter(status='pending_review').count(),'jobs_queued':jobs.filter(status='queued').count(),'jobs_running':jobs.filter(status='running').count(),'jobs_failed':jobs.filter(status='failed').count(),'subscriptions':subscriptions,'devices':models.Device.objects.filter(is_active=True,**({} if platform(request.user) else {'owner':request.user})).count(),'receipts':counts,'receipt_retention_days':7})

class DeviceViewSet(mixins.ListModelMixin,mixins.CreateModelMixin,mixins.DestroyModelMixin,mixins.RetrieveModelMixin,viewsets.GenericViewSet):
    lookup_value_regex = r'[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}'
    permission_classes=[permissions.IsAuthenticated]
    serializer_class=DeviceSerializer
    def get_queryset(self): return models.Device.objects.filter(owner=self.request.user,is_active=True).order_by('-created_at')
    def create(self,request,*args,**kwargs):
        serializer=self.get_serializer(data=request.data); serializer.is_valid(raise_exception=True)
        with transaction.atomic():
            if self.get_queryset().count()>=5 or models.Device.objects.filter(owner=request.user).count()>=20: raise ValidationError('试点每账户最多5台有效设备、20条设备登记历史。')
            token,digest=new_device_token()
            device=serializer.save(owner=request.user,token_hash=digest,serial=serializer.validated_data.get('serial') or 'pilot-'+uuid.uuid4().hex)
            audit(request.user,None,'device.register',device.pk)
        return Response({**self.get_serializer(device).data,'token':token,'notice':'实验云接口登记；现有终端固件尚未接入，非实机认领。'},status=201)
    def destroy(self,request,*args,**kwargs):
        device=self.get_object(); device.is_active=False; device.token_hash=new_device_token()[1]; device.save(update_fields=['is_active','token_hash'])
        audit(request.user,None,'device.revoke',device.pk)
        return Response(status=204)
    @action(detail=True,methods=['post'],url_path='rotate-token')
    def rotate_token(self,request,pk=None):
        device=self.get_object(); token,digest=new_device_token(); device.token_hash=digest; device.save(update_fields=['token_hash'])
        audit(request.user,None,'device.rotate',device.pk)
        return Response({'token':token})
    @action(detail=True,methods=['get'])
    def receipts(self,request,pk=None):
        device=self.get_object(); qs=models.Receipt.objects.filter(device=device)
        page=self.paginate_queryset(qs)
        return self.get_paginated_response(ReceiptSerializer(page,many=True).data)

class ManifestView(APIView):
    permission_classes=[permissions.AllowAny]
    authentication_classes=[]
    def get(self,request):
        device=device_from_request(request)
        throttle(request,'manifest',limit=60,seconds=300,subject=str(device.pk))
        assets=[]; size=0
        profiles=device.capabilities.get('profiles',[])
        for content in visible(device.owner,library=True).filter(profile__in=profiles).order_by('id')[:64]:
            if not content.artifact and (content.kind in ['book','frame'] or not content.body): continue
            entry={'content_id':content.pk,'publication_id':content.pk,'origin_tenant_id':content.tenant_id,'title':content.title,'kind':content.kind,'version':content.version,'profile':content.profile,'file_sha256':content.file_sha256,'package_sha256':content.package_sha256,'size_bytes':content.size_bytes,'download_url':f'/api/v1/contents/{content.pk}/artifact/','publish_at':content.publish_at.isoformat() if content.publish_at else None,'expires_at':content.expires_at.isoformat() if content.expires_at else None}
            amount=len(json.dumps(entry).encode())
            if size+amount>14000: break
            assets.append(entry); size+=amount
        fingerprint=hashlib.sha256(json.dumps(assets,sort_keys=True).encode()).hexdigest()
        now=timezone.now()
        with transaction.atomic():
            device=get_object_or_404(models.Device.objects.select_for_update(),pk=device.pk,is_active=True)
            latest=models.Manifest.objects.filter(device=device).order_by('-created_at').first()
            if latest and latest.fingerprint==fingerprint and latest.valid_until>now:
                manifest=latest
            else:
                old={item['publication_id'] for item in latest.payload.get('assets',[])} if latest else set()
                current={item['publication_id'] for item in assets}
                device.revision+=1; device.save(update_fields=['revision'])
                manifest=models.Manifest.objects.create(device=device,revision=device.revision,fingerprint=fingerprint,valid_until=now+timedelta(hours=24),payload={'assets':assets,'removed_publication_ids':sorted(old-current)})
                keep=models.Manifest.objects.filter(device=device).order_by('-created_at').values('pk')[:50]
                models.Manifest.objects.filter(device=device).exclude(pk__in=keep).delete()
        return Response({'schema_version':1,'manifest_id':str(manifest.pk),'revision':manifest.revision,'device_id':str(device.pk),'valid_until':manifest.valid_until.isoformat(),**manifest.payload,'firmware_integration':'not_implemented'})

class DeviceReceiptView(APIView):
    permission_classes=[permissions.AllowAny]
    authentication_classes=[]
    def post(self,request):
        device=device_from_request(request)
        throttle(request,'receipt',limit=120,seconds=300,subject=str(device.pk))
        class Input(serializers.Serializer):
            manifest_id=serializers.UUIDField()
            content_id=serializers.IntegerField(min_value=1)
            artifact_sha256=serializers.RegexField(r'^[0-9a-f]{64}$')
            status=serializers.ChoiceField(choices=['downloaded','applied','displayed','failed'])
            error_code=serializers.CharField(max_length=80,required=False,allow_blank=True,default='')
            event_id=serializers.UUIDField()
        serializer=Input(data=request.data); serializer.is_valid(raise_exception=True); data=serializer.validated_data
        previous=models.Receipt.objects.filter(device=device,event_id=data['event_id']).first()
        if previous:
            if (previous.manifest_id==data['manifest_id'] and previous.content_id==data['content_id'] and previous.artifact_sha256==data['artifact_sha256'] and previous.status==data['status'] and previous.error_code==data['error_code']):
                return Response({'ok':True,'created':False,'id':previous.pk})
            return Response({'detail':'event_id已用于另一条回执。'},status=409)
        manifest=get_object_or_404(models.Manifest,pk=data['manifest_id'],device=device)
        if manifest.valid_until<=timezone.now(): raise ValidationError('清单已过期，请重新取得清单后上报。')
        grant=next((item for item in manifest.payload.get('assets',[]) if item['content_id']==data['content_id'] and item['file_sha256']==data['artifact_sha256']),None)
        if not grant: raise PermissionDenied('回执不匹配已授权的清单资产。')
        with transaction.atomic():
            receipt,created=models.Receipt.objects.get_or_create(device=device,event_id=data['event_id'],defaults={'manifest':manifest,'content_id':data['content_id'],'artifact_sha256':data['artifact_sha256'],'status':data['status'],'error_code':data['error_code']})
            if not created and (receipt.manifest_id!=manifest.pk or receipt.content_id!=data['content_id'] or receipt.artifact_sha256!=data['artifact_sha256'] or receipt.status!=data['status'] or receipt.error_code!=data['error_code']): return Response({'detail':'event_id已用于另一条回执。'},status=409)
        if created:
            keep=models.Receipt.objects.filter(device=device).order_by('-created_at').values('pk')[:500]
            models.Receipt.objects.filter(device=device).exclude(pk__in=keep).delete()
        return Response({'ok':True,'created':created,'id':receipt.pk},status=201 if created else 200)
