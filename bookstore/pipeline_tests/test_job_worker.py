"""Real SQLite/ORM + subprocess conversion tests for the standalone worker.

Each test starts a fresh Django process and DATA_DIR. The test runner can also
discover this alongside the pipeline tests without reconfiguring global Django.
"""
from __future__ import annotations

from datetime import timedelta
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

REPOSITORY = Path(__file__).resolve().parents[2]
BACKEND = REPOSITORY / 'bookstore' / 'backend'
PYTHON = Path('/workspace/.setup/bookstore-venv/bin/python')
if not PYTHON.is_file():
    PYTHON = Path(sys.executable)
sys.path.insert(0, str(BACKEND))
sys.path.insert(0, str(REPOSITORY / 'firmware' / 'tools' / 'epb'))


def _run_case(case: str) -> None:
    import django
    django.setup()
    from django.conf import settings
    from django.contrib.auth import get_user_model
    from django.core.files.base import ContentFile
    from django.core.management import call_command
    from django.test import override_settings
    from django.utils import timezone
    from library import worker
    from library.models import AuditEvent, Content, Job, Tenant
    from epb_tool import HEADER, build_txt, verify
    from PIL import Image

    call_command('migrate', verbosity=0, interactive=False, skip_checks=False)
    tenant = Tenant.objects.create(name='管线集成测试教会', slug='pipeline-worker-test')
    user = get_user_model().objects.create_user(username='pipeline-worker-test')
    check = unittest.TestCase()

    def fixtures(*, data: bytes | None = None, suffix='txt', kind='book', body=''):
        content = Content.objects.create(
            tenant=tenant, created_by=user, kind=kind, title='转换测试', body=body,
            status='processing', source_name='book.' + suffix,
            license_holder='测试作者', license_declaration='仅限自动化测试使用',
        )
        if kind == 'book' or data is not None:
            if data is None:
                data = '第一章 开始\n这是工作队列的真实正文。'.encode()
            content.source.save('book.' + suffix, ContentFile(data), save=True)
        job = Job.objects.create(content=content, created_by=user,
                                 kind='convert' if kind == 'book' else 'render')
        return content, job

    def process():
        with worker.single_worker_lock():
            check.assertTrue(worker.process_one_job())

    if case == 'success':
        content, job = fixtures()
        process()
        content.refresh_from_db(); job.refresh_from_db()
        check.assertEqual((content.status, job.status), ('ready', 'succeeded'))
        check.assertNotEqual(content.status, 'published')
        artifact = Path(content.artifact.path)
        check.assertTrue(artifact.is_file())
        data = artifact.read_bytes()
        check.assertIn('真实正文', verify(data)['text'])
        check.assertEqual(content.file_sha256, hashlib.sha256(data).hexdigest())
        check.assertEqual(content.package_sha256, hashlib.sha256(data[HEADER.size:]).hexdigest())
        check.assertNotEqual(content.file_sha256, content.package_sha256)
        check.assertEqual(content.size_bytes, len(data))
        check.assertEqual(content.artifact_owner_id, job.created_by_id)
        check.assertFalse(Path(job.result['epb_path']).is_absolute())
        check.assertTrue(AuditEvent.objects.filter(action='job.succeeded', actor=user, tenant=tenant).exists())

    elif case == 'bad_epb':
        data = bytearray(build_txt('第一章\n原文。'.encode()))
        data[-1] ^= 1
        content, job = fixtures(data=bytes(data), suffix='epb')
        process()
        content.refresh_from_db(); job.refresh_from_db()
        check.assertEqual((content.status, job.status), ('failed', 'failed'))
        check.assertEqual(job.error_code, 'invalid_epb')
        check.assertFalse(content.artifact)
        check.assertFalse(worker._output_dir(job).exists())

    elif case == 'quota':
        from library.quotas import usage, ensure_storage_quota
        content, job = fixtures(data=b'A' * 700)
        content.source_size_bytes = 700
        content.save(update_fields=['source_size_bytes'])
        with override_settings(BOOKSTORE_USER_QUOTA=1000, BOOKSTORE_TENANT_QUOTA=1000):
            # The source was admissible; the subsequently generated EPB makes
            # actual filesystem usage exceed the quota, despite metadata alone.
            check.assertEqual(usage(content, user), (700, 700))
            ensure_storage_quota(content, user)
            process()
            content.refresh_from_db(); job.refresh_from_db()
            check.assertEqual((content.status, job.status, job.error_code),
                              ('failed', 'failed', 'quota_exceeded'))
            check.assertFalse(content.artifact)
            check.assertFalse(worker._output_dir(job).exists())
            check.assertEqual(usage(content, user), (700, 700))

    elif case == 'artifact_actor':
        from library.quotas import usage
        content, job = fixtures()
        actor = get_user_model().objects.create_user(username='separate-artifact-actor')
        job.created_by = actor; job.save(update_fields=['created_by'])
        process()
        content.refresh_from_db(); job.refresh_from_db()
        check.assertEqual((content.status, job.status), ('ready', 'succeeded'))
        check.assertEqual(content.created_by_id, user.pk)
        check.assertEqual(content.artifact_owner_id, actor.pk)
        source_bytes = content.source.size
        artifact_bytes = Path(content.artifact.path).stat().st_size
        # The new artifact belongs to the job actor, not the original author.
        check.assertEqual(usage(content, user), (source_bytes + artifact_bytes, source_bytes))
        check.assertEqual(usage(content, actor), (source_bytes + artifact_bytes, artifact_bytes))

    elif case == 'cancel_queued':
        content, job = fixtures()
        job.cancel_requested = True; job.save(update_fields=['cancel_requested'])
        process()
        content.refresh_from_db(); job.refresh_from_db()
        check.assertEqual((content.status, job.status), ('draft', 'cancelled'))
        check.assertEqual(job.error_code, 'cancelled')
        check.assertFalse(content.artifact)
        check.assertFalse(worker._output_dir(job).exists())

    elif case == 'render':
        content, job = fixtures(kind='frame', body='欢迎参加本周聚会。\n中文卡片。')
        content.metadata = {'time': '2026-11-02', 'subtitle': '本周主题副标题', 'theme': 'dark'}
        content.save(update_fields=['metadata'])
        process()
        content.refresh_from_db(); job.refresh_from_db()
        check.assertEqual((content.status, job.status), ('ready', 'succeeded'))
        data = Path(content.artifact.path).read_bytes()
        check.assertEqual(content.file_sha256, hashlib.sha256(data).hexdigest())
        check.assertEqual(content.package_sha256, '')
        with Image.open(content.artifact.path) as image:
            image.load()
            check.assertEqual((image.size, image.mode, image.format), ((1872, 1404), 'L', 'JPEG'))
            check.assertEqual(image.getpixel((0, 0)), 0)

    elif case == 'stale':
        for cancelled in (False, True):
            content, job = fixtures()
            old = timezone.now() - timedelta(minutes=20)
            Job.objects.filter(pk=job.pk).update(status='running', cancel_requested=cancelled,
                                                 started_at=old, heartbeat_at=old)
            directory = worker._output_dir(job); directory.mkdir(parents=True)
            (directory / 'partial.epb').write_bytes(b'incomplete')
            with worker.single_worker_lock():
                check.assertEqual(worker.recover_stale_jobs(), 1)
            content.refresh_from_db(); job.refresh_from_db()
            check.assertEqual(job.status, 'cancelled' if cancelled else 'failed')
            check.assertEqual(job.error_code, 'cancelled' if cancelled else 'worker_interrupted')
            check.assertEqual(content.status, 'draft' if cancelled else 'failed')
            check.assertFalse(directory.exists())
        # A live lease is neither failed nor deleted by recovery.
        content, job = fixtures()
        Job.objects.filter(pk=job.pk).update(status='running', started_at=timezone.now(), heartbeat_at=timezone.now())
        directory = worker._output_dir(job); directory.mkdir(parents=True)
        (directory / 'in-flight').write_bytes(b'active')
        with worker.single_worker_lock():
            check.assertEqual(worker.recover_stale_jobs(), 0)
        job.refresh_from_db(); check.assertEqual(job.status, 'running')
        check.assertTrue((directory / 'in-flight').exists())

    elif case == 'active_artifact':
        content, job = fixtures()
        directory = worker._output_dir(job); directory.mkdir(parents=True)
        artifact = directory / 'committed.epb'; artifact.write_bytes(b'already committed')
        content.artifact.name = str(artifact.relative_to(settings.MEDIA_ROOT))
        content.status = 'ready'; content.save(update_fields=['artifact', 'status'])
        old = timezone.now() - timedelta(minutes=20)
        Job.objects.filter(pk=job.pk).update(status='running', started_at=old, heartbeat_at=old)
        with worker.single_worker_lock():
            check.assertEqual(worker.recover_stale_jobs(), 1)
        check.assertEqual(artifact.read_bytes(), b'already committed')
        content.refresh_from_db(); check.assertEqual(content.status, 'ready')

    elif case == 'lock':
        with worker.single_worker_lock():
            with check.assertRaises(worker.WorkerBusy):
                with worker.single_worker_lock():
                    check.fail('second lock unexpectedly acquired')
        with worker.single_worker_lock():
            pass  # The failed acquisition did not damage subsequent ownership.

    elif case == 'late_version':
        content, job = fixtures()
        original_execute = worker._execute
        def execute_then_edit(claimed, cancellation):
            result = original_execute(claimed, cancellation)
            # Inject the actual edit/result race after a real converter finishes.
            Content.objects.filter(pk=content.pk).update(version=2, status='draft')
            return result
        with patch.object(worker, '_execute', side_effect=execute_then_edit):
            process()
        content.refresh_from_db(); job.refresh_from_db()
        check.assertEqual((content.status, content.version), ('draft', 2))
        check.assertEqual((job.status, job.error_code), ('failed', 'stale_input'))
        check.assertFalse(content.artifact)
        check.assertFalse(worker._output_dir(job).exists())

    elif case == 'shutdown':
        content, job = fixtures()
        stop = threading.Event(); stop.set()
        with worker.single_worker_lock():
            check.assertTrue(worker.process_one_job(stop))
        content.refresh_from_db(); job.refresh_from_db()
        check.assertEqual((content.status, job.status), ('processing', 'queued'))
        check.assertEqual(job.error_code, 'worker_shutdown')
        check.assertIsNone(job.started_at)
        check.assertFalse(content.artifact)

    elif case == 'timeout':
        # A real blocking converter process makes the deadline deterministic;
        # this does not depend on machine speed or an input taking "long enough".
        from test_library_pipeline import make_pdf
        source = Path(settings.DATA_DIR) / 'source.pdf'; make_pdf(source)
        content, job = fixtures(data=source.read_bytes(), suffix='pdf')
        helpers = Path(settings.DATA_DIR) / 'helpers'; helpers.mkdir()
        helper = helpers / 'pdftotext'
        helper.write_text('#!' + sys.executable + '\nimport pathlib,os,time\n'
                          'pathlib.Path(__file__).with_suffix(".pid").write_text(str(os.getpid()))\n'
                          'time.sleep(30)\n', encoding='utf-8')
        helper.chmod(0o700)
        started = time.monotonic()
        with override_settings(BOOKSTORE_WORKER_TIMEOUT=1), patch.dict(
            os.environ, {'PATH': str(helpers) + os.pathsep + os.environ.get('PATH', '')}
        ):
            process()
        check.assertLess(time.monotonic() - started, 6)
        content.refresh_from_db(); job.refresh_from_db()
        check.assertEqual((content.status, job.status, job.error_code), ('failed', 'failed', 'timeout'))
        check.assertFalse(worker._output_dir(job).exists())
        marker = helper.with_suffix('.pid')
        if marker.exists():
            pid = int(marker.read_text())
            for _ in range(50):
                status = Path(f'/proc/{pid}/stat')
                if not status.exists() or status.read_text().split()[2] == 'Z':
                    break
                time.sleep(0.02)
            else:
                check.fail('converter process survived the hard timeout')
    else:
        raise AssertionError('unknown worker test case: ' + case)


class JobWorkerTests(unittest.TestCase):
    def case(self, name: str) -> None:
        with tempfile.TemporaryDirectory(prefix='bookstore-worker-test-') as data:
            environment = {**os.environ, 'DJANGO_SETTINGS_MODULE': 'config.settings',
                           'DJANGO_DEBUG': '1', 'BOOKSTORE_DATA_DIR': data, 'DB_ENGINE': 'sqlite'}
            result = subprocess.run([str(PYTHON), str(Path(__file__).resolve()), '--case', name],
                                    cwd=BACKEND, env=environment, capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

    def test_real_txt_job_becomes_ready_not_published(self): self.case('success')
    def test_bad_epb_job_fails_and_cleans_output(self): self.case('bad_epb')
    def test_generated_artifact_is_charged_before_ready_and_cleaned_on_quota_failure(self): self.case('quota')
    def test_artifact_quota_owner_is_job_actor_not_content_creator(self): self.case('artifact_actor')
    def test_queued_cancel_flag_returns_content_to_draft(self): self.case('cancel_queued')
    def test_card_render_job_produces_real_jpeg(self): self.case('render')
    def test_expired_lease_recovery_and_live_lease_preservation(self): self.case('stale')
    def test_recovery_never_deletes_current_committed_artifact(self): self.case('active_artifact')
    def test_single_worker_lock_exclusion(self): self.case('lock')
    def test_late_edited_version_rejects_real_conversion_result(self): self.case('late_version')
    def test_shutdown_requeues_without_applying_result(self): self.case('shutdown')

    @unittest.skipUnless(shutil.which('pdfinfo'), 'Timeout helper requires Poppler pdfinfo')
    def test_real_converter_process_hard_timeout(self): self.case('timeout')


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--case':
        _run_case(sys.argv[2])
    else:
        unittest.main()
