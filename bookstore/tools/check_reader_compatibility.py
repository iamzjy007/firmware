"""Check server-produced EPB with the production C verifier/materializer.

Run from any directory with a Python interpreter containing the backend deps:
    python bookstore/tools/check_reader_compatibility.py

Requires gcc and OpenSSL development headers. This host check exercises firmware
source through its existing host shims; it does not replace an ESP32 board test.
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile


REPOSITORY = Path(__file__).resolve().parents[2]
FIRMWARE = REPOSITORY / "firmware"
sys.path.insert(0, str(REPOSITORY / "bookstore" / "backend"))
from library_pipeline import convert_book  # noqa: E402


def main() -> None:
    spec = importlib.util.spec_from_file_location(
        "reader_host_shims", FIRMWARE / "tools" / "tests" / "reader_host_test.py"
    )
    assert spec and spec.loader
    shims = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(shims)
    with tempfile.TemporaryDirectory(prefix="bookstore-reader-compatibility-") as directory:
        root = Path(directory)
        for name, content in shims.SHIMS.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content)
        source = FIRMWARE / "components" / "epb_reader" / "epb_reader.c"
        binary = root / "epb-reader-host"
        command = [
            "gcc", "-std=gnu11", "-O1", "-g", "-ffunction-sections", "-fdata-sections",
            "-Werror=implicit-function-declaration", "-Wno-deprecated-declarations",
            "-I" + str(root),
            "-I" + str(FIRMWARE / "components" / "epb_reader" / "include"),
            "-I" + str(FIRMWARE / "components" / "storage_txn" / "include"),
            '-DREADER_SOURCE="' + str(source) + '"',
            str(FIRMWARE / "tools" / "tests" / "reader_epb_host.c"),
            "-Wl,--gc-sections", "-lcrypto", "-o", str(binary),
        ]
        if os.environ.get("READER_SANITIZE") == "1":
            command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        subprocess.run(command, check=True, timeout=60)
        text = "第一章 中文\n" + "内容。\n" * 200 + "第二章 结束\n正文。"
        fixtures = []
        for encoding in ("utf-8", "gb18030", "utf-16"):
            path = root / (encoding + ".txt")
            path.write_bytes(text.encode(encoding))
            fixtures.append((path, "txt", encoding))
        epub = root / "source.epub"
        with zipfile.ZipFile(epub, "w", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
            archive.writestr("META-INF/container.xml", '<container><rootfiles><rootfile full-path="book.opf"/></rootfiles></container>')
            archive.writestr("book.opf", '<package><manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="one"/></spine></package>')
            archive.writestr("one.xhtml", "<html><body><h1>第一章 中文</h1>" + "<p>内容。</p>" * 200 + "<h1>第二章 结束</h1><p>正文。</p></body></html>")
        fixtures.append((epub, "epub", "epub"))
        results = []
        for path, format_name, label in fixtures:
            result = convert_book(path, format_name, root / label, title="服务端与固件兼容性验证")
            package = Path(result["epb_path"])
            subprocess.run([str(binary), str(package), str(root / (label + ".cache")), "success"], check=True, timeout=15)
            # The device verifier must reject a single-byte corruption of the
            # exact package returned by the server, without publishing a cache.
            data = bytearray(package.read_bytes())
            data[-1] ^= 1
            broken = root / (label + "-broken.epb")
            broken.write_bytes(data)
            subprocess.run([str(binary), str(broken), str(root / (label + "-bad.cache")), "corrupt"], check=True, timeout=15)
            results.append({"source": label, "checks": ["C verifier", "C materializer", "corruption rejected"], "file_sha256": hashlib.sha256(package.read_bytes()).hexdigest()})
        print(json.dumps({"status": "passed", "fixtures": len(results), "results": results, "physical_device_test": False}, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
