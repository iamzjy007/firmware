from django.db.models import Q
from django.utils import timezone
from rest_framework.exceptions import PermissionDenied
from .models import Content, Membership, Subscription
STAFF_ROLES = ['owner','editor','reviewer']

def platform(user): return bool(user and user.is_authenticated and user.is_superuser)

def tenant_role(user, tenant_id):
    if platform(user): return 'owner'
    if not user or not user.is_authenticated or tenant_id is None: return None
    return Membership.objects.filter(user=user, tenant_id=tenant_id, tenant__is_active=True).values_list('role', flat=True).first()

def require_role(user, tenant_id, roles=STAFF_ROLES):
    if tenant_role(user, tenant_id) not in roles: raise PermissionDenied('当前账户没有该教会的操作权限。')

def managed_tenants(user):
    if not user or not user.is_authenticated: return []
    return Membership.objects.filter(user=user, role__in=STAFF_ROLES, tenant__is_active=True).values_list('tenant_id', flat=True)

def effective(qs=None):
    now = timezone.now()
    return (qs if qs is not None else Content.objects.all()).filter(status='published').filter(Q(tenant__isnull=True)|Q(tenant__is_active=True)).filter(Q(publish_at__isnull=True)|Q(publish_at__lte=now)).filter(Q(expires_at__isnull=True)|Q(expires_at__gt=now))

def visible(user, *, library=False):
    qs = effective()
    if not user or not user.is_authenticated: return qs.filter(audience='public')
    subscriptions = list(Subscription.objects.filter(user=user, tenant__is_active=True).values('tenant_id','channels'))
    subscribed = Q(pk__in=[])
    for sub in subscriptions:
        subscribed |= Q(tenant_id=sub['tenant_id'], kind__in=sub['channels'])
    memberships = Membership.objects.filter(user=user, tenant__is_active=True).values_list('tenant_id', flat=True)
    audience = Q(audience='public') | (Q(audience='subscribers') & subscribed) | Q(audience='members', tenant_id__in=memberships)
    qs = qs.filter(audience)
    if library:
        qs = qs.filter(Q(tenant__isnull=True, audience='public') | subscribed)
    return qs.distinct()

def manageable(user, qs=None):
    qs = qs if qs is not None else Content.objects.all()
    return qs if platform(user) else qs.filter(tenant_id__in=managed_tenants(user))
