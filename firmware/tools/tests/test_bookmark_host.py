"""Compile the production bookmark/config implementation against local file stubs."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class BookmarkHostTest(unittest.TestCase):
    def test_persistence_and_migration(self):
        firmware = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="bookmark-host-") as temporary:
            root = Path(temporary)
            (root / "esp_log.h").write_text(
                '#define ESP_LOGI(tag, ...) ((void)(tag))\n'
                '#define ESP_LOGW(tag, ...) ((void)(tag))\n'
            )
            binary = root / "bookmarks"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(root),
                "-I", str(firmware / "components/txt_reader/include"),
                "-I", str(firmware / "components/sdcard_fs/include"),
                "-I", str(firmware / "components/storage_txn/include"),
                str(firmware / "components/txt_reader/reader_cfg.c"),
                str(firmware / "tools/tests/bookmark_host_test.c"),
                "-o", str(binary),
            ], check=True)
            mount = root / "sd"
            mount.mkdir()
            result = subprocess.run([str(binary), str(mount)], check=True, text=True, capture_output=True)
            self.assertEqual(result.stdout.count("PASS:"), 6, result.stdout)
            print(result.stdout, end="")


if __name__ == "__main__":
    unittest.main()
