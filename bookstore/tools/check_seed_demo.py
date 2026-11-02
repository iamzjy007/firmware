"""Exercise demo setup against a disposable real SQLite DB and real worker.

    python bookstore/tools/check_seed_demo.py

Uses the backend dependencies. Never opens or modifies an existing data tree.
"""
import io
import json
import os
from pathlib import Path
import secrets
import sys
import tempfile

REPOSITORY = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPOSITORY / 'bookstore' / 'backend'))


def main():
    with tempfile.TemporaryDirectory(prefix='bookstore-seed-verification-') as temporary:
        os.environ.update({
            'DJANGO_SETTINGS_MODULE': 'config.settings', 'DJANGO_DEBUG': '0',
            'DJANGO_SECRET_KEY': secrets.token_urlsafe(48), 'DB_ENGINE': 'sqlite',
            'BOOKSTORE_DATA_DIR': temporary,
        })
        import django
        django.setup()
        from django.contrib.auth import get_user_model
        from django.core.management import call_command
        from library.access import effective
        from library.models import Content, Job, Membership, Subscription, Tenant
        from library.worker import process_one_job, single_worker_lock

        call_command('migrate', verbosity=0, stdout=io.StringIO())
        get_user_model().objects.create_superuser('seed-test-owner', password=secrets.token_urlsafe(24))
        call_command('seed_demo', stdout=io.StringIO())
        assert Content.objects.count() == 6
        assert effective().count() == 0, 'Seed must not publish unfinished content'
        assert Job.objects.filter(status='queued').count() == 2
        assert get_user_model().objects.count() == 1, 'Seed must not create privileged demo accounts'
        assert Subscription.objects.count() == 0, 'Seed must not subscribe a user without consent'
        with single_worker_lock():
            for _ in range(2):
                assert process_one_job()
        assert Job.objects.filter(status='succeeded').count() == 2
        call_command('seed_demo', publish=True, stdout=io.StringIO())
        assert effective().count() == 6
        for content in Content.objects.filter(kind__in=['book', 'frame']):
            assert content.artifact and Path(content.artifact.path).is_file()
            assert content.file_sha256 and not content.render_required
        before = (Content.objects.count(), Job.objects.count(), Tenant.objects.count(), Membership.objects.count())
        call_command('seed_demo', publish=True, stdout=io.StringIO())
        assert before == (Content.objects.count(), Job.objects.count(), Tenant.objects.count(), Membership.objects.count()), 'Re-running the seed must not duplicate work'
        frame = Content.objects.get(kind='frame')
        frame.status = 'withdrawn'
        frame.save(update_fields=['status'])
        call_command('seed_demo', publish=True, stdout=io.StringIO())
        frame.refresh_from_db()
        assert frame.status == 'withdrawn', 'A withdrawn demo must not be silently re-published'
        assert not list(Path(temporary).glob('*credentials*')), 'Seed must not create or reset credentials'
        print(json.dumps({'status': 'passed', 'checks': ['drafts before conversion', 'real queued conversion and rendering', 'explicit publication', 'idempotent rerun', 'withdrawal preserved', 'no demo accounts or implicit subscriptions'], 'isolated_database': True}, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
