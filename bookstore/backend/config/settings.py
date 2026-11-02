"""Small-host settings. Uploaded sources/artifacts are PRIVATE, never static media."""
import os
from pathlib import Path
from django.core.exceptions import ImproperlyConfigured
BASE_DIR = Path(__file__).resolve().parent.parent
DEBUG = os.environ.get('DJANGO_DEBUG', '0') == '1'
SECRET_KEY = os.environ.get('DJANGO_SECRET_KEY', '')
if not SECRET_KEY:
    if DEBUG:
        SECRET_KEY = 'development-only-do-not-deploy-this-key'
    else:
        raise ImproperlyConfigured('DJANGO_SECRET_KEY is required')
ALLOWED_HOSTS = [x.strip() for x in os.environ.get('DJANGO_ALLOWED_HOSTS', 'localhost,127.0.0.1,testserver').split(',') if x.strip()]
INSTALLED_APPS = ['django.contrib.admin', 'django.contrib.auth', 'django.contrib.contenttypes', 'django.contrib.sessions', 'django.contrib.messages', 'django.contrib.staticfiles', 'rest_framework', 'library.apps.LibraryConfig']
MIDDLEWARE = ['django.middleware.security.SecurityMiddleware', 'whitenoise.middleware.WhiteNoiseMiddleware', 'django.contrib.sessions.middleware.SessionMiddleware', 'django.middleware.common.CommonMiddleware', 'django.middleware.csrf.CsrfViewMiddleware', 'django.contrib.auth.middleware.AuthenticationMiddleware', 'django.contrib.messages.middleware.MessageMiddleware', 'django.middleware.clickjacking.XFrameOptionsMiddleware']
ROOT_URLCONF = 'config.urls'
TEMPLATES = [{'BACKEND': 'django.template.backends.django.DjangoTemplates', 'DIRS': [], 'APP_DIRS': True, 'OPTIONS': {'context_processors': ['django.template.context_processors.request', 'django.contrib.auth.context_processors.auth', 'django.contrib.messages.context_processors.messages']}}]
WSGI_APPLICATION = 'config.wsgi.application'
DATA_DIR = Path(os.environ.get('BOOKSTORE_DATA_DIR', str(BASE_DIR / 'var'))).resolve()
DATA_DIR.mkdir(parents=True, exist_ok=True)
if os.environ.get('DB_ENGINE', 'sqlite') == 'mysql':
    import pymysql
    pymysql.install_as_MySQLdb()
    DATABASES = {'default': {'ENGINE': 'django.db.backends.mysql', 'NAME': os.environ.get('DB_NAME', 'bookstore'), 'USER': os.environ.get('DB_USER', 'bookstore'), 'PASSWORD': os.environ.get('DB_PASSWORD', ''), 'HOST': os.environ.get('DB_HOST', 'localhost'), 'PORT': os.environ.get('DB_PORT', '3306'), 'OPTIONS': {'charset': 'utf8mb4'}, 'CONN_MAX_AGE': 60}}
else:
    DATABASES = {'default': {'ENGINE': 'django.db.backends.sqlite3', 'NAME': DATA_DIR / 'db.sqlite3', 'OPTIONS': {'timeout': 20, 'transaction_mode': 'IMMEDIATE'}}}
AUTH_PASSWORD_VALIDATORS = [{'NAME': 'django.contrib.auth.password_validation.UserAttributeSimilarityValidator'}, {'NAME': 'django.contrib.auth.password_validation.MinimumLengthValidator', 'OPTIONS': {'min_length': 10}}, {'NAME': 'django.contrib.auth.password_validation.CommonPasswordValidator'}, {'NAME': 'django.contrib.auth.password_validation.NumericPasswordValidator'}]
LANGUAGE_CODE = 'zh-hans'
TIME_ZONE = 'UTC'
USE_I18N = True
USE_TZ = True
DEFAULT_AUTO_FIELD = 'django.db.models.BigAutoField'
STATIC_URL = '/static/'
STATIC_ROOT = DATA_DIR / 'static'
MEDIA_ROOT = DATA_DIR / 'media'
MEDIA_ROOT.mkdir(parents=True, exist_ok=True)
MEDIA_URL = '/private-media-never-served/'
FRONTEND_ROOT = Path(os.environ.get('DJANGO_FRONTEND_ROOT', str(BASE_DIR.parent / 'frontend/dist')))
WHITENOISE_ROOT = str(FRONTEND_ROOT) if FRONTEND_ROOT.exists() else None
STORAGES = {'default': {'BACKEND': 'django.core.files.storage.FileSystemStorage'}, 'staticfiles': {'BACKEND': 'whitenoise.storage.CompressedManifestStaticFilesStorage'}}
REST_FRAMEWORK = {'DEFAULT_PARSER_CLASSES': ['library.parsers.ObjectJSONParser','rest_framework.parsers.FormParser','rest_framework.parsers.MultiPartParser'], 'DEFAULT_AUTHENTICATION_CLASSES': ['rest_framework.authentication.SessionAuthentication'], 'DEFAULT_PERMISSION_CLASSES': ['rest_framework.permissions.IsAuthenticatedOrReadOnly'], 'DEFAULT_PAGINATION_CLASS': 'rest_framework.pagination.PageNumberPagination', 'PAGE_SIZE': 30, 'DEFAULT_RENDERER_CLASSES': ['rest_framework.renderers.JSONRenderer']}
CSRF_TRUSTED_ORIGINS = [x.strip() for x in os.environ.get('DJANGO_CSRF_TRUSTED_ORIGINS', '').split(',') if x.strip()]
SESSION_COOKIE_HTTPONLY = True
SESSION_COOKIE_SAMESITE = 'Lax'
CSRF_COOKIE_SAMESITE = 'Lax'
SESSION_COOKIE_SECURE = os.environ.get('DJANGO_SECURE_COOKIES', os.environ.get('DJANGO_COOKIE_SECURE', '0')) == '1'
CSRF_COOKIE_SECURE = SESSION_COOKIE_SECURE
SECURE_SSL_REDIRECT = os.environ.get('DJANGO_SECURE_SSL_REDIRECT', os.environ.get('DJANGO_SSL_REDIRECT', '0')) == '1'
SECURE_PROXY_SSL_HEADER = ('HTTP_X_FORWARDED_PROTO', 'https') if os.environ.get('DJANGO_TRUST_PROXY', '0') == '1' else None
SECURE_CONTENT_TYPE_NOSNIFF = True
X_FRAME_OPTIONS = 'DENY'
FILE_UPLOAD_MAX_MEMORY_SIZE = 128 * 1024
DATA_UPLOAD_MAX_MEMORY_SIZE = 2 * 1024 * 1024
DATA_UPLOAD_MAX_NUMBER_FIELDS = 80
BOOKSTORE_MAX_UPLOAD_BYTES = int(os.environ.get('BOOKSTORE_MAX_UPLOAD_BYTES', 20 * 1024 * 1024))
BOOKSTORE_WORKER_TIMEOUT = int(os.environ.get('BOOKSTORE_WORKER_TIMEOUT', '120'))
BOOKSTORE_REGISTRATION = os.environ.get('BOOKSTORE_REGISTRATION', '1') == '1'
BOOKSTORE_TRUST_PROXY = os.environ.get('DJANGO_TRUST_PROXY', '0') == '1'
LOGGING = {'version': 1, 'disable_existing_loggers': False, 'handlers': {'console': {'class': 'logging.StreamHandler'}}, 'root': {'handlers': ['console'], 'level': 'INFO'}}

BOOKSTORE_TENANT_QUOTA = int(os.environ.get("BOOKSTORE_TENANT_QUOTA", 200 * 1024 * 1024))
BOOKSTORE_USER_QUOTA = int(os.environ.get("BOOKSTORE_USER_QUOTA", 100 * 1024 * 1024))
BOOKSTORE_MIN_DISK_FREE = int(os.environ.get("BOOKSTORE_MIN_DISK_FREE", 200 * 1024 * 1024))
BOOKSTORE_MAX_JSON_BYTES = 512 * 1024
SECURE_HSTS_SECONDS = int(os.environ.get('DJANGO_HSTS_SECONDS','0'))
SECURE_HSTS_INCLUDE_SUBDOMAINS = False
SECURE_HSTS_PRELOAD = False
