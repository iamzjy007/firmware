import signal
import threading
import logging
import time
from django.core.management import call_command
from django.core.management.base import BaseCommand, CommandError
from library.worker import WorkerBusy, process_one_job, recover_stale_jobs, single_worker_lock


class Command(BaseCommand):
    help = "Run the bounded single content worker (conversion/rendering never run in the web process)"

    def add_arguments(self, parser):
        parser.add_argument("--once", action="store_true", help="Process at most one queued job then exit")
        parser.add_argument("--poll-seconds", type=float, default=1.0)

    def handle(self, *args, **options):
        stop = threading.Event()
        next_maintenance = time.monotonic() + 3600
        next_sessions = time.monotonic() + 86400
        previous = {}
        for signum in (signal.SIGINT, signal.SIGTERM):
            previous[signum] = signal.signal(signum, lambda signum, frame: stop.set())
        try:
            with single_worker_lock():
                recovered = recover_stale_jobs()
                if recovered:
                    self.stdout.write(f"Recovered {recovered} interrupted jobs")
                while not stop.is_set():
                    processed = process_one_job(stop)
                    if options["once"]:
                        self.stdout.write("Processed one job" if processed else "No queued jobs")
                        return
                    if not processed:
                        recover_stale_jobs()
                        if time.monotonic() >= next_maintenance:
                            try:
                                call_command("prune_data", stdout=self.stdout)
                                if time.monotonic() >= next_sessions:
                                    call_command("clearsessions")
                                    next_sessions = time.monotonic() + 86400
                            except Exception:
                                logging.getLogger(__name__).exception("Worker retention maintenance failed")
                            next_maintenance = time.monotonic() + 3600
                        stop.wait(max(0.1, min(10.0, options["poll_seconds"])))
        except WorkerBusy as error:
            raise CommandError(str(error)) from error
        finally:
            for signum, handler in previous.items():
                signal.signal(signum, handler)
