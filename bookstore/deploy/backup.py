#!/usr/bin/env python3
"""Produce a private, consistent archive after all application writers stop."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import tarfile
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("--data", type=Path, required=True)
parser.add_argument("--config", type=Path, required=True)
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--image", required=True)
args = parser.parse_args()
if args.output.exists():
    parser.error("refusing to replace an existing backup")
if not (args.data / "db.sqlite3").is_file():
    parser.error("SQLite database is missing")
if args.data.is_symlink() or args.config.is_symlink():
    parser.error("data/config cannot be symlinks")
for path in args.data.rglob("*"):
    if path.is_symlink():
        parser.error("backup refuses symlinks inside data")
if args.data.resolve() in args.output.resolve().parents:
    parser.error("backup output must be outside the application data tree")
args.output.parent.mkdir(parents=True, exist_ok=True)
estimated = sum(path.stat().st_size for path in args.data.rglob("*")
                if path.is_file() and path.relative_to(args.data).parts[0] != "static")
if shutil.disk_usage(args.output.parent).free < estimated * 3 + 32 * 1024 * 1024:
    parser.error("not enough disk space for a staged backup plus archive")
deployed_image = args.data / "deployed-image.txt"
image = deployed_image.read_text().strip() if deployed_image.is_file() else args.image
with tempfile.TemporaryDirectory(prefix="bookstore-backup-", dir=args.output.parent) as temporary:
    stage = Path(temporary)
    data = stage / "data"
    data.mkdir(mode=0o700)
    # Writers are stopped by backup.sh. Copy the complete SQLite state first;
    # opening a WAL DB may need to create -shm even for read-only connections.
    # Recover/checkpoint only this private writable copy, never the live mount.
    sqlite_input = stage / "sqlite-input"
    sqlite_input.mkdir(mode=0o700)
    for name in ("db.sqlite3", "db.sqlite3-wal", "db.sqlite3-journal"):
        original = args.data / name
        if original.is_file():
            shutil.copyfile(original, sqlite_input / name)
    source = sqlite3.connect(sqlite_input / "db.sqlite3")
    destination = sqlite3.connect(data / "db.sqlite3")
    with source, destination:
        source.backup(destination)
        if destination.execute("PRAGMA integrity_check").fetchone()[0] != "ok":
            raise SystemExit("SQLite backup integrity check failed")
    source.close()
    destination.close()
    for path in args.data.iterdir():
        if path.name in {"db.sqlite3", "db.sqlite3-wal", "db.sqlite3-shm", "db.sqlite3-journal", "static"}:
            continue
        if path.is_dir():
            shutil.copytree(path, data / path.name)
        else:
            shutil.copy2(path, data / path.name)
    shutil.copyfile(args.config, stage / "runtime.env")
    os.chmod(stage / "runtime.env", 0o600)
    (stage / "manifest.json").write_text(json.dumps({
        "format": 1, "created_utc": datetime.now(timezone.utc).isoformat(),
        "image": image, "includes_private_credentials": True,
    }, indent=2) + "\n")
    descriptor = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(descriptor, "wb") as output, tarfile.open(fileobj=output, mode="w:gz") as archive:
            for name in ("data", "runtime.env", "manifest.json"):
                archive.add(stage / name, arcname=name)
        digest = hashlib.sha256()
        with args.output.open("rb") as stored:
            for chunk in iter(lambda: stored.read(1024 * 1024), b""):
                digest.update(chunk)
        checksum = args.output.with_name(args.output.name + ".sha256")
        checksum.write_text(f"{digest.hexdigest()}  {args.output.name}\n")
        os.chmod(checksum, 0o600)
    except BaseException:
        args.output.unlink(missing_ok=True)
        raise
print(f"Backup created: {args.output}")
