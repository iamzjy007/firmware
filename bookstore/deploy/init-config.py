#!/usr/bin/env python3
"""Create a private deployment configuration without printing credentials."""
import argparse
import os
from pathlib import Path
import re
import secrets

parser = argparse.ArgumentParser()
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--data-dir", type=Path, default=Path("/opt/epdiy-bookstore/data"))
parser.add_argument("--hostname", default="book.zjy7.top")
parser.add_argument("--image", default="epdiy-bookstore:local")
args = parser.parse_args()
if not re.fullmatch(r"[a-zA-Z0-9](?:[a-zA-Z0-9.-]*[a-zA-Z0-9])?", args.hostname):
    parser.error("hostname must be a DNS name without scheme or path")
if not args.data_dir.is_absolute() or args.data_dir == Path("/"):
    parser.error("data-dir must be an absolute application directory")
if any(c in str(args.data_dir) + args.image for c in "\r\n#$\"' "):
    parser.error("paths/image must not contain dotenv interpolation or whitespace")
settings = {
    "BOOKSTORE_IMAGE": args.image,
    "BOOKSTORE_PORT": "18080",
    "BOOKSTORE_DATA_DIR": str(args.data_dir),
    "DJANGO_SECRET_KEY": secrets.token_urlsafe(48),
    "DJANGO_DEBUG": "0",
    "DJANGO_ALLOWED_HOSTS": f"{args.hostname},127.0.0.1,localhost",
    "DJANGO_CSRF_TRUSTED_ORIGINS": f"https://{args.hostname}",
    "DJANGO_TRUST_PROXY": "1",
    "DJANGO_SECURE_COOKIES": "1",
    # Redirect is enabled only after an actual certificate is installed.
    "DJANGO_SECURE_SSL_REDIRECT": "0",
    "GUNICORN_WORKERS": "1", "GUNICORN_THREADS": "2", "GUNICORN_TIMEOUT": "60",
    "WEB_MEMORY_LIMIT": "256m", "WORKER_MEMORY_LIMIT": "384m",
    "WEB_CPUS": "0.75", "WORKER_CPUS": "0.75",
}
args.output.parent.mkdir(parents=True, exist_ok=True)
descriptor = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
with os.fdopen(descriptor, "w") as output:
    output.write("# Private runtime settings. Never commit this file.\n")
    for key, value in settings.items():
        output.write(f"{key}={value}\n")
print(f"Created private configuration: {args.output}")
