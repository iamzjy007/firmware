import hashlib
import secrets
import time
from datetime import timedelta
from django.utils import timezone
from django.conf import settings
from django.db import transaction
from django.db.models import F
from rest_framework.exceptions import AuthenticationFailed, Throttled
from .models import Device, RateBucket

def throttle(request, scope, limit=30, seconds=300, subject=''):
    address = request.META.get('REMOTE_ADDR','unknown')
    if settings.BOOKSTORE_TRUST_PROXY:
        address = request.META.get('HTTP_X_REAL_IP',address)
    key = hashlib.sha256(f'{scope}:{seconds}:{address}:{subject.lower()}'.encode()).hexdigest()
    window = int(time.time()) // seconds
    with transaction.atomic():
        bucket,_ = RateBucket.objects.get_or_create(key=key,window=window,defaults={'expires_at':timezone.now()+timedelta(seconds=seconds*2)})
        if bucket.count >= limit: raise Throttled(wait=seconds-int(time.time())%seconds)
        RateBucket.objects.filter(pk=bucket.pk).update(count=F('count')+1)
    # Finite retained windows without Redis; old auth attempts contain hashes only.
    RateBucket.objects.filter(expires_at__lt=timezone.now()).delete()

def new_device_token():
    raw = 'dev_' + secrets.token_urlsafe(32)
    return raw,hashlib.sha256(raw.encode()).hexdigest()

def device_from_request(request, required=True):
    authorization = request.META.get('HTTP_AUTHORIZATION','')
    if not authorization.startswith('Bearer '):
        if required: raise AuthenticationFailed('需要独立的设备凭据。')
        return None
    raw = authorization[7:]
    if len(raw)>160: raise AuthenticationFailed('设备凭据无效。')
    digest = hashlib.sha256(raw.encode()).hexdigest()
    device = Device.objects.filter(token_hash=digest,is_active=True,owner__is_active=True).select_related('owner').first()
    if not device: raise AuthenticationFailed('设备凭据无效或已撤销。')
    return device
