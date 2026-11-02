"""Single-worker job execution. Database transactions never span conversion."""
from contextlib import contextmanager
from datetime import timedelta
import fcntl
import hashlib
import json
import logging
from pathlib import Path
import shutil
import threading
import time

from django.conf import settings
from django.db import close_old_connections, connection, transaction
from django.db.models import Q
from django.utils import timezone

from library_pipeline import PipelineError, convert_book, render_frame
from .models import AuditEvent, Content, Job
from .quotas import QuotaExceeded, ensure_storage_quota

logger = logging.getLogger(__name__)


class WorkerBusy(Exception):
    pass


@contextmanager
def single_worker_lock():
    """Shared DATA_DIR lock also works for SQLite; avoids parallel RAM peaks."""
    path = Path(settings.DATA_DIR) / "content-worker.lock"
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a+") as lock:
        try:
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise WorkerBusy("Another process_jobs worker already holds this data directory") from error
        try:
            yield
        finally:
            fcntl.flock(lock.fileno(), fcntl.LOCK_UN)


def _fingerprint(content: Content) -> str:
    data = {"version": content.version, "source": content.source.name,
            "title": content.title, "body": content.body, "kind": content.kind,
            "metadata": content.metadata, "source_name": content.source_name}
    return hashlib.sha256(json.dumps(data, sort_keys=True, ensure_ascii=False).encode()).hexdigest()


def _output_dir(job: Job) -> Path:
    return Path(settings.MEDIA_ROOT).resolve() / "artifacts" / str(job.content_id) / str(job.pk)


def _remove_output(job: Job) -> None:
    directory = _output_dir(job)
    content = Content.objects.filter(pk=job.content_id).only("artifact").first()
    if content and content.artifact:
        active = Path(content.artifact.path).resolve()
        if active.is_relative_to(directory):
            return  # Never remove an already committed artifact during recovery.
    if directory.exists():
        shutil.rmtree(directory)


def recover_stale_jobs() -> int:
    """Only expired leases are failed; a retried job gets its own output dir."""
    threshold = timezone.now() - timedelta(seconds=max(180, settings.BOOKSTORE_WORKER_TIMEOUT + 60))
    stale = Job.objects.filter(status="running").filter(
        Q(heartbeat_at__lt=threshold) | Q(heartbeat_at__isnull=True, started_at__lt=threshold)
    )
    recovered = 0
    for candidate in stale.select_related("content"):
        with transaction.atomic():
            job = Job.objects.select_for_update().get(pk=candidate.pk)
            if job.status != "running" or (job.heartbeat_at and job.heartbeat_at >= threshold):
                continue
            job.status = "cancelled" if job.cancel_requested else "failed"
            job.error_code = "cancelled" if job.cancel_requested else "worker_interrupted"
            job.error = "任务执行进程中断；请重试"
            job.finished_at = timezone.now()
            job.save(update_fields=["status", "error_code", "error", "finished_at"])
            if not Job.objects.filter(content_id=job.content_id, status__in=["running", "queued"]).exists():
                Content.objects.filter(pk=job.content_id, status="processing").update(
                    status="draft" if job.cancel_requested else "failed")
        _remove_output(candidate)
        recovered += 1
    return recovered


def _claim() -> Job | None:
    with transaction.atomic():
        locks = {"skip_locked": True} if connection.features.has_select_for_update_skip_locked else {}
        job = Job.objects.filter(status="queued").order_by("created_at", "pk").select_for_update(**locks).first()
        if job is None:
            return None
        content = Content.objects.select_for_update().get(pk=job.content_id)
        # The immutable snapshot is checked again before publishing the result.
        job.result = {"input_fingerprint": _fingerprint(content), "input_version": content.version}
        job.status, job.started_at, job.heartbeat_at = "running", timezone.now(), timezone.now()
        job.error, job.error_code = "", ""
        job.save(update_fields=["status", "started_at", "heartbeat_at", "error", "error_code", "result"])
        return job


class _Cancellation:
    def __init__(self, job_id: int, stop_event: threading.Event):
        self.job_id, self.stop_event = job_id, stop_event
        self.checked_at = self.heartbeat_at = 0.0
        self.cancelled = False

    def is_set(self) -> bool:
        if self.stop_event.is_set() or self.cancelled:
            return True
        now = time.monotonic()
        if now - self.checked_at < 0.2:
            return False
        self.checked_at = now
        state = Job.objects.filter(pk=self.job_id).values("status", "cancel_requested").first()
        self.cancelled = not state or state["status"] != "running" or state["cancel_requested"]
        if not self.cancelled and now - self.heartbeat_at >= 2:
            Job.objects.filter(pk=self.job_id, status="running").update(heartbeat_at=timezone.now())
            self.heartbeat_at = now
        return self.cancelled


def _source_path(content: Content) -> Path:
    if not content.source:
        raise PipelineError("missing_source", "书籍或上传图片缺少源文件")
    source = Path(content.source.path).resolve()
    if not source.is_relative_to((Path(settings.MEDIA_ROOT) / "sources").resolve()):
        raise PipelineError("invalid_source", "源文件不在受控上传目录")
    return source


def _execute(job: Job, cancellation: _Cancellation) -> dict:
    content = Content.objects.get(pk=job.content_id)
    output = _output_dir(job)
    timeout = min(300, max(1, settings.BOOKSTORE_WORKER_TIMEOUT))
    if job.kind == "convert":
        source = _source_path(content)
        format = Path(content.source_name or source.name).suffix.lower().lstrip(".")
        return convert_book(source, format, output, timeout=timeout,
                            cancel_event=cancellation, title=content.title)
    if job.kind == "render":
        image = _source_path(content) if content.source else None
        metadata = content.metadata if isinstance(content.metadata, dict) else {}
        card = {"title": content.title, "subtitle": metadata.get("subtitle", ""),
                "body": content.body, "theme": metadata.get("theme", "light"),
                "time": metadata.get("time", ""), "footer": metadata.get("footer", "")}
        return render_frame(card, output, image_path=image, timeout=min(30, timeout), cancel_event=cancellation)
    raise PipelineError("unsupported_job", "不支持的任务类型")


def _succeed(job: Job, result: dict) -> None:
    field = "epb_path" if job.kind == "convert" else "image_path"
    artifact = Path(result[field]).resolve()
    if not artifact.is_relative_to(_output_dir(job)) or not artifact.is_file():
        raise PipelineError("invalid_artifact", "成品不在该任务的受控目录")
    if artifact.stat().st_size != result["size_bytes"]:
        raise PipelineError("invalid_artifact", "成品长度不一致")
    try:
        # Includes this already-written job output and retained old versions.
        ensure_storage_quota(job.content, job.created_by, 0)
    except QuotaExceeded as error:
        raise PipelineError("quota_exceeded", str(error)) from error
    with transaction.atomic():
        current = Job.objects.select_for_update().get(pk=job.pk)
        content = Content.objects.select_for_update().get(pk=job.content_id)
        if current.status != "running" or current.cancel_requested:
            raise PipelineError("cancelled", "任务已取消")
        if (content.status != "processing" or content.version != job.result["input_version"] or
            _fingerprint(content) != job.result["input_fingerprint"] or
            Job.objects.filter(content_id=job.content_id, pk__gt=job.pk,
                               status__in=["queued", "running"]).exists()):
            raise PipelineError("stale_input", "源内容已变更；本次成品不再应用")
        content.artifact.name = str(artifact.relative_to(Path(settings.MEDIA_ROOT).resolve()))
        content.artifact_owner = current.created_by
        content.file_sha256 = result["file_sha256"]
        content.package_sha256 = result.get("package_sha256", "")
        content.size_bytes = result["size_bytes"]
        content.profile = result["profile"]
        content.preview = result.get("preview", "")
        content.warnings = result.get("warnings", [])
        content.render_required = False
        content.status = "ready"  # Explicit review/publication remains a separate operation.
        content.save(update_fields=["artifact", "artifact_owner", "file_sha256", "package_sha256", "size_bytes", "profile",
                                    "preview", "warnings", "render_required", "status", "updated_at"])
        # Store relative paths in database/API results; do not disclose host paths.
        result = dict(result)
        result[field] = content.artifact.name
        current.result, current.status, current.finished_at = result, "succeeded", timezone.now()
        current.heartbeat_at = current.finished_at
        current.save(update_fields=["result", "status", "finished_at", "heartbeat_at"])
        AuditEvent.objects.create(actor=current.created_by, tenant=content.tenant,
                                  action="job.succeeded", target=str(content.pk),
                                  details={"job_id": current.pk, "profile": content.profile})


def _fail(job: Job, code: str, message: str, shutdown: bool) -> None:
    with transaction.atomic():
        current = Job.objects.select_for_update().get(pk=job.pk)
        if current.status != "running":
            return
        cancelled = current.cancel_requested or code == "cancelled"
        if shutdown and not current.cancel_requested:
            current.status = "queued"
            current.started_at = current.finished_at = current.heartbeat_at = None
            code, message = "worker_shutdown", "worker停止；任务将重新执行"
        else:
            current.status = "cancelled" if cancelled else "failed"
            current.finished_at = timezone.now()
        current.error_code, current.error = code[:80], message[:2000]
        current.save(update_fields=["status", "started_at", "finished_at", "heartbeat_at", "error_code", "error"])
        content = Content.objects.select_for_update().get(pk=job.content_id)
        if (_fingerprint(content) == job.result.get("input_fingerprint") and content.status == "processing" and
            not Job.objects.filter(content_id=job.content_id, pk__gt=job.pk,
                                   status__in=["queued", "running"]).exists()):
            content.status = "processing" if current.status == "queued" else ("draft" if cancelled else "failed")
            content.save(update_fields=["status", "updated_at"])
        AuditEvent.objects.create(actor=current.created_by, tenant=content.tenant,
                                  action="job." + current.status, target=str(content.pk),
                                  details={"job_id": current.pk, "code": code})


def process_one_job(stop_event: threading.Event | None = None) -> bool:
    """Process at most one queued job; caller holds single_worker_lock()."""
    close_old_connections()
    stop_event = stop_event or threading.Event()
    job = _claim()
    if job is None:
        return False
    cancellation = _Cancellation(job.pk, stop_event)
    try:
        if cancellation.is_set():
            raise PipelineError("cancelled", "任务已取消")
        result = _execute(job, cancellation)
        if cancellation.is_set():
            raise PipelineError("cancelled", "任务已取消")
        _succeed(job, result)
    except PipelineError as error:
        _fail(job, error.code, error.message, stop_event.is_set())
        _remove_output(job)
    except Exception:
        logger.exception("Content job %s failed", job.pk)
        _fail(job, "worker_error", "任务执行失败；请查看服务端任务日志", stop_event.is_set())
        _remove_output(job)
    finally:
        close_old_connections()
    return True
