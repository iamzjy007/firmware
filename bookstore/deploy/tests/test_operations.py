import hashlib
import io
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tarfile
import tempfile
import unittest


DEPLOY = Path(__file__).resolve().parents[1]


class OperationsTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="bookstore-ops-")
        self.root = Path(self.temporary.name)

    def tearDown(self):
        self.temporary.cleanup()

    def run_script(self, name, *arguments, success=True):
        result = subprocess.run([sys.executable, str(DEPLOY / name), *map(str, arguments)],
                                text=True, capture_output=True, timeout=15)
        self.assertEqual(result.returncode == 0, success, result.stderr)
        return result

    def configuration(self):
        config = self.root / "runtime.env"
        self.run_script("init-config.py", "--output", config, "--data-dir", self.root / "data")
        return config

    def test_configuration_is_private_and_cannot_overwrite(self):
        config = self.configuration()
        before = config.read_bytes()
        self.assertEqual(config.stat().st_mode & 0o777, 0o600)
        self.assertNotIn(b"generate-with-init-config", before)
        self.run_script("init-config.py", "--output", config, success=False)
        self.assertEqual(config.read_bytes(), before)

    def backup(self):
        config = self.configuration()
        data = self.root / "data"
        (data / "media/private").mkdir(parents=True)
        (data / "media/private/book.epub").write_bytes(b"private-source-fixture")
        (data / "deployed-image.txt").write_text("epdiy-bookstore:previous-tested\n")
        connection = sqlite3.connect(data / "db.sqlite3")
        connection.execute("PRAGMA journal_mode=WAL")
        connection.execute("CREATE TABLE example(value TEXT)")
        connection.execute("INSERT INTO example VALUES ('persisted')")
        connection.commit()
        archive = self.root / "backup.tar.gz"
        self.run_script("backup.py", "--data", data, "--config", config,
                        "--image", "epdiy-bookstore:new-not-migrated", "--output", archive)
        connection.close()
        return data, archive

    def test_backup_restore_round_trip_preserves_private_media_wal_and_release(self):
        _, archive = self.backup()
        self.assertEqual(archive.stat().st_mode & 0o777, 0o600)
        destination = self.root / "recovered"
        self.run_script("restore.py", "--archive", archive, "--destination", destination)
        restored = sqlite3.connect(destination / "data/db.sqlite3")
        self.assertEqual(restored.execute("SELECT value FROM example").fetchall(), [("persisted",)])
        restored.close()
        self.assertEqual((destination / "data/media/private/book.epub").read_bytes(), b"private-source-fixture")
        config = (destination / "runtime.env").read_text()
        self.assertIn(f"BOOKSTORE_DATA_DIR={destination / 'data'}", config)
        self.assertIn("BOOKSTORE_IMAGE=epdiy-bookstore:previous-tested", config)
        self.assertEqual((destination / "runtime.env").stat().st_mode & 0o777, 0o600)

    def test_restore_never_overwrites_live_data(self):
        data, archive = self.backup()
        self.run_script("restore.py", "--archive", archive, "--destination", data, success=False)
        self.assertEqual((data / "media/private/book.epub").read_bytes(), b"private-source-fixture")

    def test_checksum_mismatch_is_rejected(self):
        _, archive = self.backup()
        with archive.open("ab") as output:
            output.write(b"corrupt")
        self.run_script("restore.py", "--archive", archive, "--destination", self.root / "invalid", success=False)
        self.assertFalse((self.root / "invalid").exists())

    def test_malicious_archive_path_and_links_are_rejected(self):
        for name, link in (("../escape", False), ("data/link", True)):
            with self.subTest(name=name):
                archive = self.root / "malicious.tar.gz"
                with tarfile.open(archive, "w:gz") as output:
                    member = tarfile.TarInfo(name)
                    if link:
                        member.type = tarfile.SYMTYPE
                        member.linkname = "/etc/passwd"
                        output.addfile(member)
                    else:
                        member.size = 1
                        output.addfile(member, io.BytesIO(b"x"))
                archive.with_name(archive.name + ".sha256").write_text(hashlib.sha256(archive.read_bytes()).hexdigest())
                self.run_script("restore.py", "--archive", archive, "--destination", self.root / "invalid", success=False)
                self.assertFalse((self.root / "escape").exists())

    def test_backup_refuses_outside_symlinks(self):
        data, _ = self.backup()
        (data / "outside").symlink_to(self.root / "runtime.env")
        self.run_script("backup.py", "--data", data, "--config", self.root / "runtime.env",
                        "--image", "fixture", "--output", self.root / "unsafe.tar.gz", success=False)

    def test_nginx_only_renders_a_new_named_preview_vhost(self):
        output = self.root / "bookstore.conf"
        self.run_script("render-nginx.py", "--mode", "preview", "--output", output)
        original = output.read_bytes()
        text = original.decode()
        self.assertIn("server_name book.zjy7.top;", text)
        self.assertIn("location ^~ /admin/ { return 403; }", text)
        self.assertIn("if ($request_method !~ ^(GET|HEAD)$) { return 403; }", text)
        self.assertNotIn("listen 80 default_server", text)
        self.assertNotIn("alias /data", text)
        self.run_script("render-nginx.py", "--mode", "preview", "--output", output, success=False)
        self.assertEqual(output.read_bytes(), original)

    def test_https_requires_certificate_paths_and_docker_dns_is_explicit(self):
        output = self.root / "tls.conf"
        self.run_script("render-nginx.py", "--mode", "https", "--output", output, success=False)
        self.run_script("render-nginx.py", "--mode", "https", "--output", output,
                        "--tls-cert", "/certs/fullchain.pem", "--tls-key", "/certs/privkey.pem",
                        "--docker-dns", "--upstream", "epdiy-bookstore:8000")
        text = output.read_text()
        self.assertIn("resolver 127.0.0.11 valid=10s;", text)
        self.assertIn("ssl_certificate /certs/fullchain.pem;", text)
        self.assertIn("proxy_set_header X-Forwarded-Proto $scheme;", text)


if __name__ == "__main__":
    unittest.main()
