"""Start one process; schema changes run explicitly before starting services."""
import os
import sys


def bounded_integer(name, default, minimum, maximum):
    value = int(os.environ.get(name, default))
    if not minimum <= value <= maximum:
        raise SystemExit(f"{name} must be between {minimum} and {maximum}")
    return str(value)


def main():
    arguments = sys.argv[1:] or ["web"]
    if arguments[0] == "web":
        arguments = [
            "gunicorn", "config.wsgi:application", "--bind", "0.0.0.0:8000",
            "--worker-class", "gthread",
            "--workers", bounded_integer("GUNICORN_WORKERS", "1", 1, 2),
            "--threads", bounded_integer("GUNICORN_THREADS", "2", 1, 4),
            "--timeout", bounded_integer("GUNICORN_TIMEOUT", "60", 15, 180),
            "--graceful-timeout", "30", "--max-requests", "800", "--max-requests-jitter", "100",
            "--access-logfile", "-", "--error-logfile", "-", "--capture-output",
        ]
    elif arguments[0] == "worker":
        arguments = ["python", "manage.py", "process_jobs"]
    os.execvp(arguments[0], arguments)


if __name__ == "__main__":
    main()
