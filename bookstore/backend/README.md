# 低内存书城 API

Django 5.2 LTS / DRF，默认 SQLite WAL，数据库任务队列。API/角色/状态契约见 [API.md](API.md)。现有 ESP32 固件没有接入云 API；设备登记只用于 API 联调，不是物理认领证明。付费书城/微信支付未启用。

安装 `requirements.txt` 的精确版本。在 shell 安全设置 `DJANGO_SECRET_KEY`；生产使用 `DJANGO_DEBUG=0`、准确的 `DJANGO_ALLOWED_HOSTS`、HTTPS 域名的 `DJANGO_CSRF_TRUSTED_ORIGINS`。本地可用 `DJANGO_DEBUG=1`，默认数据在 `backend/var`。

```sh
python manage.py migrate --noinput
python manage.py init_admin
python manage.py collectstatic --noinput
python manage.py runserver 127.0.0.1:8000
# 第二进程：一个 worker；转换有独立进程资源/时间上限
python manage.py process_jobs
```

`init_admin` 使用 `BOOKSTORE_ADMIN_USERNAME`、`BOOKSTORE_ADMIN_PASSWORD`、`BOOKSTORE_ADMIN_EMAIL`，已有账号不改密码；不要把密码写入命令参数或版本库。显式 `python manage.py seed_demo` 建立标注为演示的自创草稿，并把书籍与相框交给独立 worker 转换；不创建演示账号或替用户订阅。现有 worker 运行后，可显式执行 `python manage.py seed_demo --publish --wait-seconds 60`，仅发布已经就绪的自创示例。重跑不重复建任务，不重新发布已撤回的内容。

生产可用 `gunicorn config.wsgi:application --workers 1 --threads 2 --bind 0.0.0.0:8000 --timeout 120`。单 worker 命令内部有进程锁，不需要 Redis/Celery。原生 Django 管理入口是 `/system-admin/`，产品管理工作台是 `/admin/` SPA。

源文件和成品必须保持私有：不能让 nginx 直接 serve MEDIA_ROOT 或 `/media/`。只有 API 的权限检查下载路径可读。STATIC_ROOT 是独立公开目录；Whitenoise 仅提供构建后的前端/static。

`python manage.py prune_data` 清理过期运维记录和两天前未引用文件；worker 定时调用。回执、manifest和作业历史默认7天，审计30天，并有单设备/租户数量上限。上传/排队/设备数量限制见API.md。备份须同时保存 SQLite一致性备份及私有媒体，不能只复制运行中db文件而漏WAL；恢复需同步数据库及文件版本。

保留 `DB_ENGINE=mysql` 及 DB_NAME/USER/PASSWORD/HOST/PORT 配置入口（PyMySQL驱动已固定版本），本次未连接真实 MySQL 做功能或并发验收，实际验证使用 SQLite。转换和上传文件 I/O 不占用长期数据库写事务。
