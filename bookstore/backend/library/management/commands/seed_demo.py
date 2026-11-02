"""Explicit original demo data, using the same bounded job queue as uploads."""
from contextlib import contextmanager
import fcntl
import hashlib
import os
from pathlib import Path
import time
import uuid

from django.conf import settings
from django.contrib.auth import get_user_model
from django.core.management.base import BaseCommand, CommandError
from django.db import transaction
from django.utils import timezone
from library.models import AuditEvent, Content, Job, Membership, Tenant

MARKER = 'original-system-demo-v1'
LICENSE = '本内容为本项目自创的产品演示文本，允许在本项目中转换、展示和分发；不是实际教会的公告或聚会安排。'
TEXT = '第一章 留一点安静\n清晨，把手机放到一旁，留几分钟读一页书。慢下来，记住今天想完成的一件小事。\n\n第二章 彼此照顾\n认真听完对方的话，给需要帮助的人留一点时间。小小的关心，也可以成为一天里温暖的开始。\n'


@contextmanager
def seed_lock():
    with (Path(settings.DATA_DIR) / 'seed-demo.lock').open('a+') as handle:
        try:
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise CommandError('另一个示例初始化进程正在运行，请稍后重试。') from error
        try:
            yield
        finally:
            fcntl.flock(handle, fcntl.LOCK_UN)


class Command(BaseCommand):
    help = 'Create labelled original demo drafts/jobs without demo accounts. --publish explicitly approves only ready demo content.'

    def add_arguments(self, parser):
        parser.add_argument('--username', help='Existing platform administrator; defaults to the first active superuser.')
        parser.add_argument('--publish', action='store_true', help='Explicitly approve and publish this command\'s original demo content.')
        parser.add_argument('--wait-seconds', type=int, default=0, help='Wait at most 60 seconds for the separately running worker; never convert in the web process.')

    def handle(self, *args, **options):
        if not 0 <= options['wait_seconds'] <= 60:
            raise CommandError('wait-seconds须在0到60之间。')
        users = get_user_model().objects.filter(is_superuser=True, is_active=True)
        admin = users.filter(username=options['username']).first() if options['username'] else users.order_by('pk').first()
        if not admin:
            raise CommandError('请先通过init_admin创建平台管理员。')
        with seed_lock():
            self.prepare(admin, options)

    def prepare(self, admin, options):
        spaces = []
        for slug, name in [('system-demo-church', '示例教会 · 体验空间'), ('system-demo-community', '示例读书小组')]:
            tenant, created = Tenant.objects.get_or_create(slug=slug, defaults={
                'name': name, 'description': f'【{MARKER}】自创产品演示空间，不代表任何实际教会；公开内容供功能预览。'})
            if not created and MARKER not in tenant.description:
                raise CommandError(f'保留已有空间 {slug}：该标识已被其他内容使用，未覆盖。')
            if not tenant.is_active:
                raise CommandError(f'示例空间 {slug} 已被停用，初始化不会将其重新启用。')
            Membership.objects.get_or_create(tenant=tenant, user=admin, defaults={'role': 'owner'})
            spaces.append(tenant)
        primary, secondary = spaces
        definitions = [
            (primary, 'book', 'quiet-book', '在安静中读一页 · 自创示例', TEXT),
            (primary, 'announcement', 'welcome', '欢迎来到本周空间 · 演示', '这是一条自创演示公告。你可以按栏目自愿订阅，也可以随时退订。'),
            (primary, 'service', 'sunday', '本周聚会安排 · 演示', '这是主日材料的示例，不对应真实聚会。实际使用时由教会同工填写时间、主题、经文和地点，并完成审核。'),
            (primary, 'choir', 'choir', '诗班排练准备 · 演示', '这份自创示例展示诗班材料的发布方式。请使用获授权的学习材料，并以实际负责人安排为准。'),
            (primary, 'frame', 'quiet-frame', '安静片刻 · 示例相框', '给今天留一点安静\n也给身边的人一点关心'),
            (secondary, 'announcement', 'second-space', '独立空间公告 · 演示', '这是另一个空间的公开演示公告。关注不自动获得成员身份，管理权限也不会跨空间继承。'),
        ]
        seeded = []
        for tenant, kind, key, title, body in definitions:
            source = None
            try:
                with transaction.atomic():
                    content = Content.objects.filter(tenant=tenant, metadata__system_demo=MARKER, metadata__seed_key=key).first()
                    if content is None:
                        if Content.objects.filter(tenant=tenant, kind=kind, title=title).exists():
                            raise CommandError('已有同名内容不属于初始化示例，保留原内容并停止。')
                        content = Content.objects.create(tenant=tenant, created_by=admin, kind=kind, title=title,
                            author='本项目自创演示', description='自创产品演示材料；非真实教会发布。',
                            body='' if kind == 'book' else body, license_holder='本项目自创演示',
                            license_declaration=LICENSE, audience='public', status='draft',
                            metadata={'system_demo': MARKER, 'seed_key': key, 'footer': '自创演示 · 非真实教会发布'})
                        if kind in ['book', 'frame']:
                            if kind == 'book':
                                from library.views import check_queue_quota, check_storage_quota
                                raw = body.encode('utf-8')
                                check_storage_quota(content, admin, len(raw))
                                relative = f'sources/{tenant.pk}/demo-{uuid.uuid4().hex}.txt'
                                source = Path(settings.MEDIA_ROOT) / relative
                                source.parent.mkdir(parents=True, exist_ok=True)
                                with source.open('xb') as handle:
                                    handle.write(raw)
                                content.source = relative
                                content.source_name = '原创演示小册.txt'
                                content.source_size_bytes = len(raw)
                            from library.views import check_queue_quota
                            check_queue_quota(content, admin)
                            content.status = 'processing'
                            content.save()
                            Job.objects.create(content=content, created_by=admin, kind='convert' if kind == 'book' else 'render')
                        AuditEvent.objects.create(actor=admin, tenant=tenant, action='demo.create', target=str(content.pk), details={'original_content': True})
                    seeded.append(content.pk)
            except BaseException:
                if source:
                    source.unlink(missing_ok=True)
                raise
        deadline = time.monotonic() + options['wait_seconds']
        while Job.objects.filter(content_id__in=seeded, status__in=['queued', 'running']).exists() and time.monotonic() < deadline:
            time.sleep(min(0.5, max(0, deadline - time.monotonic())))
        if not options['publish']:
            self.stdout.write('示例草稿与转换任务已准备；未自动订阅任何用户、未创建示例账号、未自动发布。')
            return
        published = 0
        waiting = []
        for content_id in seeded:
            with transaction.atomic():
                content = Content.objects.get(pk=content_id)
                if content.status in ['published', 'withdrawn']:
                    continue  # Do not resurrect a publication the operator withdrew.
                if content.status not in ['draft', 'ready', 'approved'] or (
                    content.kind in ['book', 'frame'] and (not content.artifact or content.render_required)
                ):
                    waiting.append(content.pk)
                    continue
                if content.kind in ['book', 'frame']:
                    if not Path(content.artifact.path).is_file() or not content.file_sha256:
                        waiting.append(content.pk)
                        continue
                else:
                    data = content.body.encode('utf-8')
                    content.profile, content.size_bytes = 'TEXT-CARD/1.0', len(data)
                    content.file_sha256 = hashlib.sha256(data).hexdigest()
                content.status, content.reviewed_by = 'published', admin
                content.publish_at = content.publish_at or timezone.now()
                content.save()
                AuditEvent.objects.create(actor=admin, tenant=content.tenant, action='demo.explicit_publish', target=str(content.pk), details={'original_content': True, 'self_review': True})
                published += 1
        self.stdout.write(f'明确批准的自创示例已发布 {published} 项；现有内容、已撤回内容和管理员凭据均保留。')
        if waiting:
            raise CommandError('部分示例仍在转换或失败；请检查worker/任务，然后重新执行同一命令。未就绪成品没有发布。')
