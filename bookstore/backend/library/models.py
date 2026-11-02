import uuid
from django.conf import settings
from django.db import models

KINDS = ['book', 'announcement', 'service', 'choir', 'frame']
ROLES = ['owner', 'editor', 'reviewer', 'member']
STATUSES = ['draft', 'processing', 'ready', 'pending_review', 'approved', 'published', 'withdrawn', 'failed']

def source_path(instance, filename):
    from pathlib import Path
    return f'sources/{instance.tenant_id or "platform"}/{instance.created_by_id}/{uuid.uuid4().hex}{Path(filename).suffix.lower()}'

class Tenant(models.Model):
    name = models.CharField(max_length=120)
    slug = models.SlugField(max_length=80, unique=True)
    description = models.TextField(blank=True, max_length=10000)
    is_active = models.BooleanField(default=True)
    created_at = models.DateTimeField(auto_now_add=True)
    def __str__(self): return self.name

class Membership(models.Model):
    tenant = models.ForeignKey(Tenant, on_delete=models.CASCADE, related_name='memberships')
    user = models.ForeignKey(settings.AUTH_USER_MODEL, on_delete=models.CASCADE, related_name='church_memberships')
    role = models.CharField(max_length=16, choices=[(v,v) for v in ROLES])
    created_at = models.DateTimeField(auto_now_add=True)
    class Meta:
        constraints = [models.UniqueConstraint(fields=['tenant','user'], name='one_tenant_membership')]

class Subscription(models.Model):
    tenant = models.ForeignKey(Tenant, on_delete=models.CASCADE)
    user = models.ForeignKey(settings.AUTH_USER_MODEL, on_delete=models.CASCADE)
    channels = models.JSONField(default=list)
    created_at = models.DateTimeField(auto_now_add=True)
    class Meta:
        constraints = [models.UniqueConstraint(fields=['tenant','user'], name='one_tenant_subscription')]

class Content(models.Model):
    tenant = models.ForeignKey(Tenant, null=True, blank=True, on_delete=models.PROTECT)
    created_by = models.ForeignKey(settings.AUTH_USER_MODEL, on_delete=models.PROTECT, related_name='created_content')
    reviewed_by = models.ForeignKey(settings.AUTH_USER_MODEL, null=True, blank=True, on_delete=models.SET_NULL, related_name='reviewed_content')
    kind = models.CharField(max_length=20, choices=[(v,v) for v in KINDS])
    title = models.CharField(max_length=200)
    author = models.CharField(max_length=200, blank=True)
    description = models.TextField(blank=True, max_length=12000)
    body = models.TextField(blank=True, max_length=50000)
    license_holder = models.CharField(max_length=200)
    license_declaration = models.TextField(max_length=10000)
    audience = models.CharField(max_length=20, choices=[(v,v) for v in ['public','subscribers','members']], default='public')
    status = models.CharField(max_length=24, choices=[(v,v) for v in STATUSES], default='draft', db_index=True)
    publish_at = models.DateTimeField(null=True, blank=True)
    expires_at = models.DateTimeField(null=True, blank=True)
    metadata = models.JSONField(default=dict)
    source = models.FileField(upload_to=source_path, blank=True)
    source_name = models.CharField(max_length=255, blank=True)
    source_size_bytes = models.PositiveBigIntegerField(default=0)
    artifact = models.FileField(upload_to='artifacts/', blank=True)
    artifact_owner = models.ForeignKey(settings.AUTH_USER_MODEL, null=True, blank=True, on_delete=models.SET_NULL, related_name='owned_artifacts')
    profile = models.CharField(max_length=80, blank=True)
    file_sha256 = models.CharField(max_length=64, blank=True)
    package_sha256 = models.CharField(max_length=64, blank=True)
    size_bytes = models.PositiveBigIntegerField(default=0)
    preview = models.TextField(blank=True)
    warnings = models.JSONField(default=list)
    version = models.PositiveIntegerField(default=1)
    review_reason = models.TextField(blank=True, max_length=2000)
    render_required = models.BooleanField(default=False)
    created_at = models.DateTimeField(auto_now_add=True)
    updated_at = models.DateTimeField(auto_now=True)
    class Meta:
        ordering = ['-created_at']
        indexes = [models.Index(fields=['tenant','status','kind'])]

class Job(models.Model):
    content = models.ForeignKey(Content, on_delete=models.PROTECT, related_name='jobs')
    created_by = models.ForeignKey(settings.AUTH_USER_MODEL, on_delete=models.PROTECT)
    kind = models.CharField(max_length=20, choices=[('convert','convert'),('render','render')])
    status = models.CharField(max_length=16, default='queued', choices=[(v,v) for v in ['queued','running','succeeded','failed','cancelled']], db_index=True)
    cancel_requested = models.BooleanField(default=False)
    error_code = models.CharField(max_length=80, blank=True)
    error = models.TextField(blank=True, max_length=2000)
    result = models.JSONField(default=dict)
    started_at = models.DateTimeField(null=True)
    finished_at = models.DateTimeField(null=True)
    heartbeat_at = models.DateTimeField(null=True)
    created_at = models.DateTimeField(auto_now_add=True)
    class Meta:
        ordering = ['-created_at']

class AuditEvent(models.Model):
    actor = models.ForeignKey(settings.AUTH_USER_MODEL, null=True, on_delete=models.SET_NULL)
    tenant = models.ForeignKey(Tenant, null=True, on_delete=models.SET_NULL)
    action = models.CharField(max_length=80)
    target = models.CharField(max_length=100)
    details = models.JSONField(default=dict)
    created_at = models.DateTimeField(auto_now_add=True)
    class Meta: ordering = ['-created_at']

class Device(models.Model):
    id = models.UUIDField(primary_key=True, default=uuid.uuid4, editable=False)
    owner = models.ForeignKey(settings.AUTH_USER_MODEL, on_delete=models.CASCADE)
    name = models.CharField(max_length=100)
    serial = models.CharField(max_length=100, unique=True)
    token_hash = models.CharField(max_length=64, unique=True)
    capabilities = models.JSONField(default=dict)
    is_active = models.BooleanField(default=True)
    revision = models.PositiveIntegerField(default=0)
    created_at = models.DateTimeField(auto_now_add=True)

class Manifest(models.Model):
    id = models.UUIDField(primary_key=True, default=uuid.uuid4, editable=False)
    device = models.ForeignKey(Device, on_delete=models.CASCADE)
    revision = models.PositiveIntegerField()
    fingerprint = models.CharField(max_length=64)
    payload = models.JSONField(default=dict)
    valid_until = models.DateTimeField()
    created_at = models.DateTimeField(auto_now_add=True)

class Receipt(models.Model):
    device = models.ForeignKey(Device, on_delete=models.CASCADE)
    manifest = models.ForeignKey(Manifest, on_delete=models.CASCADE)
    content = models.ForeignKey(Content, on_delete=models.PROTECT)
    event_id = models.UUIDField()
    artifact_sha256 = models.CharField(max_length=64)
    status = models.CharField(max_length=16, choices=[(v,v) for v in ['downloaded','applied','displayed','failed']])
    error_code = models.CharField(max_length=80, blank=True)
    created_at = models.DateTimeField(auto_now_add=True)
    class Meta:
        constraints = [models.UniqueConstraint(fields=['device','event_id'], name='idempotent_device_receipt')]
        ordering = ['-created_at']

class RateBucket(models.Model):
    key = models.CharField(max_length=64)
    window = models.BigIntegerField()
    count = models.PositiveIntegerField(default=0)
    expires_at = models.DateTimeField(db_index=True)
    class Meta:
        constraints = [models.UniqueConstraint(fields=['key','window'], name='one_rate_window')]
