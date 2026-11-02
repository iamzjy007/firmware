"""Bound operational history and remove only old, unreferenced private files."""
from datetime import timedelta
from pathlib import Path
from django.conf import settings
from django.core.management.base import BaseCommand
from django.utils import timezone
from library.models import AuditEvent, Content, Job, Manifest, RateBucket, Receipt

class Command(BaseCommand):
    help='Prune 7-day delivery/job history, 30-day audit, expired rate buckets and old unreferenced files.'
    def handle(self,*args,**options):
        now=timezone.now()
        RateBucket.objects.filter(expires_at__lt=now).delete()
        Receipt.objects.filter(created_at__lt=now-timedelta(days=7)).delete()
        Manifest.objects.filter(created_at__lt=now-timedelta(days=7)).delete()
        AuditEvent.objects.filter(created_at__lt=now-timedelta(days=30)).delete()
        referenced=set(Content.objects.exclude(source='').values_list('source',flat=True)) | set(Content.objects.exclude(artifact='').values_list('artifact',flat=True))
        root=Path(settings.MEDIA_ROOT).resolve()
        cutoff=(now-timedelta(days=2)).timestamp()
        removed=0
        # Generated file trees are private and controlled; never follow symlinks.
        for directory in ['sources','artifacts']:
            location=root/directory
            if not location.is_dir(): continue
            for path in location.rglob('*'):
                if path.is_symlink() or not path.is_file(): continue
                resolved=path.resolve()
                if not resolved.is_relative_to(root): continue
                try:
                    if path.stat().st_mtime<cutoff and str(path.relative_to(root)) not in referenced:
                        # Retain all output from active jobs, even while not published.
                        if directory=='artifacts' and any(str(job) in path.parts for job in Job.objects.filter(status__in=['queued','running']).values_list('pk',flat=True)): continue
                        path.unlink(); removed+=1
                except OSError: continue
        # Accounting for historical output depends on job actor until the file
        # is removed; retire old job rows only AFTER successful orphan cleanup.
        old_jobs=Job.objects.filter(status__in=['succeeded','failed','cancelled'],created_at__lt=now-timedelta(days=7))
        for job in old_jobs.iterator(chunk_size=100):
            path=root/'artifacts'/str(job.content_id)/str(job.pk)
            remaining=[item.resolve() for item in path.rglob('*') if item.is_file()] if path.is_dir() else []
            # Retire accounting only if no bytes remain, or EVERY remaining
            # file is the current artifact with its persisted storage owner.
            current=(root/job.content.artifact.name).resolve() if job.content.artifact else None
            if not remaining or (current and job.content.artifact_owner_id==job.created_by_id and all(item==current for item in remaining)):
                job.delete()
        self.stdout.write(f'History retention applied; removed {removed} unreferenced files.')
