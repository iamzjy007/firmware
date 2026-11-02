from django.contrib import admin
from .models import Tenant, Membership, Content, Job, AuditEvent
@admin.register(Tenant)
class TenantAdmin(admin.ModelAdmin):
    list_display=['name','slug','is_active']
@admin.register(Membership)
class MembershipAdmin(admin.ModelAdmin):
    list_display=['tenant','user','role']
@admin.register(Content)
class ContentAdmin(admin.ModelAdmin):
    list_display=['title','tenant','kind','status']
    readonly_fields=[field.name for field in Content._meta.fields]
    def has_add_permission(self,request): return False
    def has_delete_permission(self,request,obj=None): return False
@admin.register(Job)
class JobAdmin(admin.ModelAdmin):
    list_display=['id','content','kind','status']
    readonly_fields=[field.name for field in Job._meta.fields]
    def has_add_permission(self,request): return False
    def has_delete_permission(self,request,obj=None): return False
@admin.register(AuditEvent)
class AuditAdmin(admin.ModelAdmin):
    list_display=['actor','tenant','action','created_at']
    readonly_fields=[field.name for field in AuditEvent._meta.fields]
    def has_add_permission(self,request): return False
    def has_delete_permission(self,request,obj=None): return False
