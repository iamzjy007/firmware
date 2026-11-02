import json
from django.contrib.auth import get_user_model
from rest_framework import serializers
from . import models
from .access import tenant_role

class TenantSerializer(serializers.ModelSerializer):
    class Meta:
        model = models.Tenant
        fields = ['id','name','slug','description','is_active','created_at']
        read_only_fields = ['created_at']

class MembershipSerializer(serializers.ModelSerializer):
    username = serializers.CharField(source='user.username', read_only=True)
    user_id = serializers.IntegerField(read_only=True)
    tenant_name = serializers.CharField(source='tenant.name', read_only=True)
    tenant_slug = serializers.CharField(source='tenant.slug', read_only=True)
    class Meta:
        model = models.Membership
        fields = ['id','tenant','tenant_name','tenant_slug','user','user_id','username','role']

class SubscriptionSerializer(serializers.ModelSerializer):
    tenant_name = serializers.CharField(source='tenant.name', read_only=True)
    tenant_slug = serializers.CharField(source='tenant.slug', read_only=True)
    class Meta:
        model = models.Subscription
        fields = ['id','tenant','tenant_name','tenant_slug','channels','created_at']
        read_only_fields = ['created_at']
        validators = []
    def validate_channels(self, value):
        if not isinstance(value,list) or not value or any(v not in models.KINDS for v in value):
            raise serializers.ValidationError('请选择有效栏目。')
        return sorted(set(value))

class ContentSerializer(serializers.ModelSerializer):
    tenant_name = serializers.CharField(source='tenant.name', read_only=True, default='平台书库')
    artifact_url = serializers.SerializerMethodField()
    source_url = serializers.SerializerMethodField()
    class Meta:
        model = models.Content
        fields = ['id','tenant','tenant_name','kind','title','author','description','body','license_holder','license_declaration','audience','status','publish_at','expires_at','metadata','artifact_url','source_url','profile','file_sha256','package_sha256','size_bytes','preview','warnings','version','review_reason','render_required','created_at','updated_at']
        read_only_fields = ['status','profile','file_sha256','package_sha256','size_bytes','preview','warnings','version','review_reason','render_required','created_at','updated_at']
    def to_representation(self,obj):
        data=super().to_representation(obj)
        request=self.context.get('request')
        manager=bool(request and tenant_role(request.user,obj.tenant_id) in ['owner','editor','reviewer'])
        if not manager:
            for key in ['review_reason','source_url','license_declaration','warnings']:
                data.pop(key,None)
            data['metadata']={key:value for key,value in data.get('metadata',{}).items() if key in ['subtitle','footer','theme','time']}
        return data
    def get_artifact_url(self,obj):
        return f'/api/v1/contents/{obj.pk}/artifact/' if obj.artifact or (obj.body and obj.kind not in ['book','frame']) else None
    def get_source_url(self,obj):
        req = self.context.get('request')
        return f'/api/v1/contents/{obj.pk}/source/' if obj.source and req and tenant_role(req.user,obj.tenant_id) in ['owner','editor','reviewer'] else None
    def validate_metadata(self,value):
        if not isinstance(value,dict) or len(json.dumps(value,ensure_ascii=False).encode()) > 16000:
            raise serializers.ValidationError('metadata必须是16KB以内对象。')
        return value
    def validate(self, attrs):
        instance = self.instance
        if instance:
            for key in ['tenant','kind']:
                if key in attrs and attrs[key] != getattr(instance,key): raise serializers.ValidationError({key:'创建后不能更改归属或类型。'})
        tenant = attrs.get('tenant',instance.tenant if instance else None)
        audience = attrs.get('audience',instance.audience if instance else 'public')
        if tenant is None and audience != 'public': raise serializers.ValidationError({'audience':'平台内容仅支持公开受众。'})
        start = attrs.get('publish_at',instance.publish_at if instance else None)
        end = attrs.get('expires_at',instance.expires_at if instance else None)
        if start and end and end <= start: raise serializers.ValidationError({'expires_at':'失效时间须晚于生效时间。'})
        return attrs

class JobSerializer(serializers.ModelSerializer):
    tenant = serializers.IntegerField(source='content.tenant_id', read_only=True, allow_null=True)
    title = serializers.CharField(source='content.title', read_only=True)
    class Meta:
        model = models.Job
        fields = ['id','content','tenant','title','kind','status','cancel_requested','error_code','error','result','started_at','finished_at','created_at']
        read_only_fields = fields
    def to_representation(self,obj):
        data = super().to_representation(obj)
        # Worker metadata must never expose machine-private source/output paths.
        data['result'] = {k:v for k,v in (data.get('result') or {}).items() if not k.endswith('_path')}
        return data

class AuditSerializer(serializers.ModelSerializer):
    actor_name = serializers.CharField(source='actor.username', read_only=True, default='系统')
    class Meta:
        model = models.AuditEvent
        fields = ['id','actor_name','tenant','action','target','details','created_at']

class DeviceSerializer(serializers.ModelSerializer):
    firmware_connected = serializers.SerializerMethodField()
    class Meta:
        model = models.Device
        fields = ['id','name','serial','capabilities','is_active','revision','firmware_connected','created_at']
        read_only_fields = ['id','is_active','revision','firmware_connected','created_at']
        # The web form sends an empty string for the optional serial. The
        # creation endpoint replaces it with a unique generated pilot serial.
        extra_kwargs = {'serial':{'required':False,'allow_blank':True}}
    def get_firmware_connected(self,obj): return False
    def validate_capabilities(self,value):
        if not isinstance(value,dict) or len(json.dumps(value).encode()) > 4096: raise serializers.ValidationError('无效设备能力。')
        profiles = value.get('profiles',[])
        if not isinstance(profiles,list) or len(profiles)>16 or any(not isinstance(v,str) or len(v)>80 for v in profiles): raise serializers.ValidationError('无效profiles。')
        return value

class ReceiptSerializer(serializers.ModelSerializer):
    class Meta:
        model = models.Receipt
        fields = ['id','manifest','content','event_id','artifact_sha256','status','error_code','created_at']
        read_only_fields = fields
