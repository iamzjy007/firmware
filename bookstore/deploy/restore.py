#!/usr/bin/env python3
"""Restore to a new directory only; never overwrite a live installation."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import sqlite3
import tarfile
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("--archive", type=Path, required=True)
parser.add_argument("--destination", type=Path, required=True)
args = parser.parse_args()
if args.destination.exists() or args.destination.is_symlink():
    parser.error("destination must not already exist; the live installation is preserved")
checksum_file = args.archive.with_name(args.archive.name + ".sha256")
if not checksum_file.is_file():
    parser.error("matching .sha256 file is required")
expected = checksum_file.read_text().split()[0]
actual = hashlib.sha256()
with args.archive.open("rb") as archive_file:
    for chunk in iter(lambda: archive_file.read(1024 * 1024), b""):
        actual.update(chunk)
if actual.hexdigest() != expected:
    parser.error("archive checksum mismatch")
args.destination.parent.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix="bookstore-restore-", dir=args.destination.parent) as temporary:
    stage = Path(temporary)
    with tarfile.open(args.archive, "r:gz") as archive:
        members = archive.getmembers()
        total = 0
        for member in members:
            path = PurePosixPath(member.name)
            if path.is_absolute() or ".." in path.parts or not path.parts or path.parts[0] not in {"data", "runtime.env", "manifest.json"}:
                parser.error("unsafe archive path")
            if not member.isdir() and not member.isfile():
                parser.error("archive links/devices are not allowed")
            total += member.size
        if total * 1.1 > shutil.disk_usage(stage).free:
            parser.error("not enough disk space for restore")
        for member in members:
            output = stage / member.name
            if member.isdir():
                output.mkdir(parents=True, exist_ok=True, mode=0o700)
            else:
                output.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
                with archive.extractfile(member) as source, output.open("xb") as destination:
                    shutil.copyfileobj(source, destination)
                os.chmod(output, 0o600)
    manifest = json.loads((stage / "manifest.json").read_text())
    if manifest.get("format") != 1:
        parser.error("unsupported backup format")
    database = sqlite3.connect(stage / "data/db.sqlite3")
    if database.execute("PRAGMA integrity_check").fetchone()[0] != "ok":
        parser.error("restored database integrity check failed")
    database.close()
    # Point the recovered environment at its NEW data location, not the live DB.
    env = stage / "runtime.env"
    lines = env.read_text().splitlines()
    lines = [f"BOOKSTORE_DATA_DIR={args.destination.resolve() / 'data'}" if line.startswith("BOOKSTORE_DATA_DIR=")
             else f"BOOKSTORE_IMAGE={manifest['image']}" if line.startswith("BOOKSTORE_IMAGE=") else line for line in lines]
    env.write_text("\n".join(lines) + "\n")
    os.chmod(env, 0o600)
    if os.geteuid() == 0:
        for path in [stage / "data", *(stage / "data").rglob("*")]:
            os.chown(path, 10001, 10001)
    os.rename(stage, args.destination)
print(f"Restored to new directory: {args.destination}; select its runtime.env and the matching image before startup")
