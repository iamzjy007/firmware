from pathlib import Path
from django.conf import settings
from django.contrib import admin
from django.http import FileResponse, Http404
from django.urls import include, path, re_path
from rest_framework.routers import DefaultRouter
from library import views
router=DefaultRouter()
router.register('tenants',views.TenantViewSet,basename='tenant')
router.register('contents',views.ContentViewSet,basename='content')
router.register('subscriptions',views.SubscriptionViewSet,basename='subscription')
router.register('jobs',views.JobViewSet,basename='job')
router.register('audit',views.AuditViewSet,basename='audit')
router.register('devices',views.DeviceViewSet,basename='device')

def spa(request,route=''):
    if route.split('/')[0] in ['api','system-admin','media','static','private-media-never-served'] or request.method!='GET' or 'text/html' not in request.headers.get('Accept',''): raise Http404()
    index=settings.FRONTEND_ROOT/'index.html'
    if not index.is_file(): raise Http404()
    response=FileResponse(index.open('rb'),content_type='text/html; charset=utf-8')
    response['Cache-Control']='no-store'
    return response

urlpatterns=[path('system-admin/',admin.site.urls),path('api/v1/health/',views.health),path('api/v1/capabilities/',views.CapabilitiesView.as_view()),path('api/v1/auth/csrf/',views.csrf),path('api/v1/auth/register/',views.RegisterView.as_view()),path('api/v1/auth/login/',views.LoginView.as_view()),path('api/v1/auth/logout/',views.LogoutView.as_view()),path('api/v1/auth/me/',views.MeView.as_view()),path('api/v1/platform/accounts/',views.AccountsView.as_view()),path('api/v1/stats/',views.StatsView.as_view()),path('api/v1/device/manifest/',views.ManifestView.as_view()),path('api/v1/device/receipts/',views.DeviceReceiptView.as_view()),path('api/v1/',include(router.urls)),re_path(r'^(?P<route>.*)$',spa)]
