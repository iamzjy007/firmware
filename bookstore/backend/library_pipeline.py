"""Bounded, offline content workers producing artifacts for the current reader.

Public functions launch a separate process, never parse books in the web process.
Only a fully validated artifact is promoted into output_dir. This process/rlimit
boundary is an additional guard; production deployments should keep converter
workers in their own unprivileged container with no cloud credentials.
"""
from __future__ import annotations

from dataclasses import asdict, dataclass
import ctypes
import ctypes.util
import hashlib
import html
from html.parser import HTMLParser
import importlib.util
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import resource
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time
from urllib.parse import unquote, urlsplit
from xml.etree import ElementTree as ET
import zipfile


class PipelineError(Exception):
    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


@dataclass(frozen=True)
class PipelineLimits:
    max_input_bytes: int = 20 * 1024 * 1024
    max_output_bytes: int = 20 * 1024 * 1024
    max_text_bytes: int = 8 * 1024 * 1024
    max_zip_members: int = 1000
    max_zip_expanded_bytes: int = 64 * 1024 * 1024
    max_zip_member_bytes: int = 16 * 1024 * 1024
    max_zip_ratio: int = 200
    max_pdf_pages: int = 500
    max_image_pixels: int = 16_000_000
    max_image_side: int = 4096
    memory_bytes: int = 256 * 1024 * 1024
    cpu_seconds: int = 90


SUPPORTED_FORMATS = {"txt", "epub", "epb", "pdf", "mobi", "azw3"}
FRAME_WIDTH, FRAME_HEIGHT = 1872, 1404
CARD_TEXT_FIELDS = ("title", "subtitle", "body", "time", "footer")
PROFILE = "EPB-TEXT/1.0-RAW"
FONT_CANDIDATES = (
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
)


def _font_path() -> str | None:
    return next((p for p in FONT_CANDIDATES if Path(p).is_file()), None)


def capabilities() -> dict:
    pdf = bool(shutil.which("pdftotext") and shutil.which("pdfinfo"))
    calibre = bool(shutil.which("ebook-convert"))
    network_filter = bool(sys.platform == "linux" and ctypes.util.find_library("seccomp"))
    return {
        "formats": {"txt": True, "epub": True, "epb": True, "pdf": pdf,
                    "mobi": calibre and network_filter, "azw3": calibre and network_filter},
        "pdf": {"available": pdf, "requires": "Poppler pdftotext and pdfinfo", "ocr": False},
        "calibre": {"available": calibre and network_filter, "optional": True,
                    "requires": "Calibre ebook-convert and Linux libseccomp (network denied)"},
        "frame": {"width": FRAME_WIDTH, "height": FRAME_HEIGHT, "format": "JPEG",
                  "grayscale": True, "chinese_font": bool(_font_path()),
                  "input_formats": ["jpeg", "png", "bmp"]},
        "profile": PROFILE,
        "limits": asdict(PipelineLimits()),
    }


def _validate_limits(limits: PipelineLimits) -> None:
    if any(type(n) is not int or n <= 0 for n in asdict(limits).values()):
        raise PipelineError("invalid_limits", "资源上限必须为正整数")


def _source(path: str | Path, limits: PipelineLimits) -> Path:
    raw = Path(path)
    if raw.is_symlink() or not raw.is_file():
        raise PipelineError("invalid_source", "源文件不存在或不是普通文件")
    path = raw.resolve()
    size = path.stat().st_size
    if size <= 0:
        raise PipelineError("empty_source", "源文件为空")
    if size > limits.max_input_bytes:
        raise PipelineError("input_limit", "源文件超过上传体积上限")
    return path


def _kill_group(process: subprocess.Popen) -> None:
    try:
        os.killpg(process.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    process.wait()


def _isolated(operation: str, payload: dict, output_dir: str | Path,
              limits: PipelineLimits, timeout: float, cancel_event=None) -> dict:
    _validate_limits(limits)
    if not isinstance(timeout, (float, int)) or not math.isfinite(timeout) or timeout <= 0:
        raise PipelineError("invalid_timeout", "任务执行期限必须为正数")
    if cancel_event is not None and cancel_event.is_set():
        raise PipelineError("cancelled", "任务已取消")
    output = Path(output_dir).resolve()
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".pipeline-", dir=output) as work_name:
        work = Path(work_name)
        request_path, response_path = work / "request.json", work / "response.json"
        request_path.write_text(json.dumps({"payload": payload, "limits": asdict(limits)}), encoding="utf-8")
        # Parsing untrusted books does not need Django, database or cloud secrets.
        worker_env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C.UTF-8",
                      "LC_ALL": "C.UTF-8", "TMPDIR": str(work),
                      "XDG_CACHE_HOME": str(work / "cache"), "XDG_CONFIG_HOME": str(work / "config"),
                      "CALIBRE_CONFIG_DIRECTORY": str(work / "calibre")}
        if os.environ.get("PIPELINE_EPB_TOOLS_DIR"):
            worker_env["PIPELINE_EPB_TOOLS_DIR"] = os.environ["PIPELINE_EPB_TOOLS_DIR"]
        with (work / "worker.log").open("wb") as log:
            process = subprocess.Popen(
                [sys.executable, "-I", str(Path(__file__).resolve()), "--worker", operation,
                 str(request_path), str(response_path)],
                cwd=work, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                start_new_session=True, close_fds=True, env=worker_env,
            )
            deadline = time.monotonic() + float(timeout)
            try:
                while process.poll() is None:
                    if cancel_event is not None and cancel_event.is_set():
                        raise PipelineError("cancelled", "任务已取消")
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise PipelineError("timeout", "转换或渲染超过执行期限")
                    try:
                        process.wait(timeout=min(0.1, remaining))
                    except subprocess.TimeoutExpired:
                        pass
            finally:
                # Also remove helper processes left by a converter after its main process exited.
                _kill_group(process)
        if not response_path.is_file() or response_path.stat().st_size > 128 * 1024:
            raise PipelineError("resource_limit", "隔离进程退出；可能超过内存、CPU或输出上限")
        try:
            reply = json.loads(response_path.read_text(encoding="utf-8"))
        except (ValueError, OSError) as error:
            raise PipelineError("worker_failed", "无法读取任务结果") from error
        if not reply.get("ok"):
            error = reply.get("error", {})
            raise PipelineError(error.get("code", "conversion_failed"), error.get("message", "处理失败"))
        if cancel_event is not None and cancel_event.is_set():
            raise PipelineError("cancelled", "任务已取消")
        result = reply["result"]
        field = "epb_path" if operation == "book" else "image_path"
        candidate = Path(result[field]).resolve()
        if candidate.parent != work or not candidate.is_file():
            raise PipelineError("worker_failed", "任务返回无效成品路径")
        suffix = ".epb" if operation == "book" else ".jpg"
        final = output / (result["file_sha256"] + suffix)
        os.replace(candidate, final)
        result[field] = str(final)
        return result


def convert_book(source: str | Path, format: str, output_dir: str | Path, *,
                 limits: PipelineLimits | None = None, timeout: float = 90,
                 cancel_event=None, title: str | None = None) -> dict:
    limits = limits or PipelineLimits()
    _validate_limits(limits)
    format = str(format).lower().lstrip(".")
    if format not in SUPPORTED_FORMATS:
        raise PipelineError("unsupported_format", "仅支持 TXT、EPUB、EPB、PDF、MOBI、AZW3")
    source = _source(source, limits)
    return _isolated("book", {"source": str(source), "format": format, "title": title},
                     output_dir, limits, timeout, cancel_event)


def render_frame(card: dict | None, output_dir: str | Path, *, image_path: str | Path | None = None,
                 limits: PipelineLimits | None = None, timeout: float = 30, cancel_event=None) -> dict:
    limits = limits or PipelineLimits()
    _validate_limits(limits)
    if card is not None and not isinstance(card, dict):
        raise PipelineError("invalid_card", "卡片内容必须为对象")
    cleaned = {}
    for name, maximum in (("title", 200), ("subtitle", 300), ("body", 1600), ("time", 120), ("footer", 120)):
        value = (card or {}).get(name, "")
        if not isinstance(value, str) or len(value) > maximum or "\x00" in value:
            raise PipelineError("invalid_card", f"卡片{name}超出长度限制或不是文本")
        cleaned[name] = value
    theme = (card or {}).get("theme", "light")
    if theme not in ("light", "dark"):
        raise PipelineError("invalid_card", "卡片theme仅支持light或dark")
    cleaned["theme"] = theme
    if not image_path and not any(cleaned[name] for name in CARD_TEXT_FIELDS):
        raise PipelineError("empty_card", "请提供图片或卡片文字")
    image = str(_source(image_path, limits)) if image_path else None
    return _isolated("frame", {"card": cleaned, "image": image}, output_dir, limits, timeout, cancel_event)


def _parent_death_signal() -> None:
    if sys.platform == "linux":
        parent = os.getppid()
        ctypes.CDLL(None).prctl(1, signal.SIGKILL, 0, 0, 0)
        if os.getppid() != parent:
            os.kill(os.getpid(), signal.SIGKILL)


def _resource_limits(limits: PipelineLimits) -> None:
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    resource.setrlimit(resource.RLIMIT_AS, (limits.memory_bytes, limits.memory_bytes))
    resource.setrlimit(resource.RLIMIT_CPU, (limits.cpu_seconds, limits.cpu_seconds))
    resource.setrlimit(resource.RLIMIT_NOFILE, (64, 64))
    maximum = max(limits.max_output_bytes, limits.max_text_bytes, limits.max_input_bytes) * 2
    resource.setrlimit(resource.RLIMIT_FSIZE, (maximum, maximum))


def _deny_network(required: bool = False) -> None:
    """Inherited by Poppler/Calibre. No external resource can be fetched."""
    library = ctypes.util.find_library("seccomp") if sys.platform == "linux" else None
    if not library:
        if required:
            raise PipelineError("capability_unavailable", "该格式需要Linux libseccomp禁网隔离")
        return
    seccomp = ctypes.CDLL(library)
    seccomp.seccomp_init.argtypes = [ctypes.c_uint32]
    seccomp.seccomp_init.restype = ctypes.c_void_p
    seccomp.seccomp_syscall_resolve_name.argtypes = [ctypes.c_char_p]
    seccomp.seccomp_rule_add.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int, ctypes.c_uint]
    seccomp.seccomp_load.argtypes = [ctypes.c_void_p]
    seccomp.seccomp_release.argtypes = [ctypes.c_void_p]
    context = seccomp.seccomp_init(0x7FFF0000)  # SCMP_ACT_ALLOW
    if not context:
        raise PipelineError("isolation_unavailable", "无法建立转换禁网规则")
    try:
        for name in (b"socket", b"connect", b"bind", b"listen", b"accept", b"accept4", b"ptrace"):
            number = seccomp.seccomp_syscall_resolve_name(name)
            if number >= 0 and seccomp.seccomp_rule_add(context, 0x00050001, number, 0) != 0:
                raise PipelineError("isolation_unavailable", "无法建立转换禁网规则")
        if seccomp.seccomp_load(context) != 0:
            raise PipelineError("isolation_unavailable", "转换禁网规则加载失败")
    finally:
        seccomp.seccomp_release(context)


def _tools():
    configured = os.environ.get("PIPELINE_EPB_TOOLS_DIR")
    directory = Path(configured).resolve() if configured else Path(__file__).resolve().parents[2] / "firmware" / "tools" / "epb"
    if not all((directory / name).is_file() for name in ("epb_tool.py", "batch_convert.py")):
        raise PipelineError("capability_unavailable", "EPB工具未部署；请检查PIPELINE_EPB_TOOLS_DIR")
    def load(name):
        spec = importlib.util.spec_from_file_location(name, directory / (name + ".py"))
        if spec is None or spec.loader is None:
            raise PipelineError("capability_unavailable", "EPB工具未部署")
        module = importlib.util.module_from_spec(spec)
        sys.modules[name] = module
        spec.loader.exec_module(module)
        return module
    return load("epb_tool"), load("batch_convert")


def _local_reference(base: str, value: str) -> str:
    value = html.unescape(unquote(value)).strip()
    parsed = urlsplit(value)
    if parsed.scheme or parsed.netloc or value.startswith(("/", "\\")) or "\\" in value:
        raise PipelineError("external_resource", "不支持外部资源、绝对路径或data URI")
    path = parsed.path
    parts = list(PurePosixPath(base).parent.parts) if base else []
    for part in path.split("/"):
        if part == "..":
            if not parts:
                raise PipelineError("unsafe_archive", "EPUB资源路径越界")
            parts.pop()
        elif part and part != ".":
            parts.append(part)
    return "/".join(parts)


class _ResourceScanner(HTMLParser):
    def __init__(self, base):
        super().__init__(convert_charrefs=True)
        self.base = base
        self.in_style = False

    def handle_starttag(self, tag, attributes):
        if tag.lower() == "style":
            self.in_style = True
        for key, value in attributes:
            if value and (key.lower().rsplit(":", 1)[-1] in {"href", "src", "poster", "data", "action"}):
                _local_reference(self.base, value)
            if value and key.lower() == "srcset":
                for candidate in value.split(","):
                    parts = candidate.strip().split()
                    if parts:
                        _local_reference(self.base, parts[0])
            if value and key.lower() == "style":
                _scan_css(value, self.base)

    handle_startendtag = handle_starttag

    def handle_endtag(self, tag):
        if tag.lower() == "style":
            self.in_style = False

    def handle_data(self, data):
        if self.in_style:
            _scan_css(data, self.base)


def _scan_css(value: str, base: str) -> None:
    # CSS is never rendered; reject escaped resource directives conservatively.
    if "\\" in value:
        raise PipelineError("external_resource", "不支持转义的CSS资源引用")
    if re.search(r"(?:https?|ftp|file|javascript|data)\s*:", value, re.I):
        raise PipelineError("external_resource", "CSS包含外部资源引用")
    for match in re.finditer(r"url\s*\(\s*['\"]?([^)'\"\s]+)|@import\s+['\"]([^'\"]+)", value, re.I):
        _local_reference(base, next(group for group in match.groups() if group))


def _safe_markup(data: bytes, name: str) -> None:
    # Null removal catches UTF-16/32 declarations before XML parsing.
    if re.search(br"<!\s*(?:DOCTYPE|ENTITY)\b", data.replace(b"\0", b""), re.I):
        raise PipelineError("xml_entity", "EPUB不接受DTD或XML实体声明")
    text = None
    for encoding in ("utf-8-sig", "utf-16"):
        try:
            text = data.decode(encoding)
            break
        except UnicodeError:
            continue
    if text is None:
        raise PipelineError("invalid_encoding", "EPUB文本必须可解码为UTF-8/UTF-16")
    if name.lower().endswith(".css"):
        _scan_css(text, name)
    else:
        scanner = _ResourceScanner(name)
        scanner.feed(text)
        scanner.close()


def _check_epub(source: Path, limits: PipelineLimits) -> None:
    try:
        with zipfile.ZipFile(source) as archive:
            entries = archive.infolist()
            if len(entries) > limits.max_zip_members:
                raise PipelineError("zip_limit", "EPUB条目数量超过上限")
            total, seen = 0, set()
            for entry in entries:
                name = entry.filename
                if len(name) > 512 or "\x00" in name or "\\" in name:
                    raise PipelineError("unsafe_archive", "非法EPUB路径")
                normalized = _local_reference("", name)
                if normalized in seen:
                    raise PipelineError("unsafe_archive", "EPUB包含重复路径")
                seen.add(normalized)
                if entry.flag_bits & 1 or normalized.lower() in {"meta-inf/encryption.xml", "meta-inf/rights.xml"}:
                    raise PipelineError("drm_unsupported", "不支持加密、DRM或字体混淆EPUB")
                mode = entry.external_attr >> 16
                if stat.S_ISLNK(mode):
                    raise PipelineError("unsafe_archive", "EPUB不接受符号链接")
                total += entry.file_size
                if (entry.file_size > limits.max_zip_member_bytes or total > limits.max_zip_expanded_bytes or
                    entry.file_size > max(1, entry.compress_size) * limits.max_zip_ratio):
                    raise PipelineError("zip_limit", "EPUB解压体积或压缩比超过上限")
                if entry.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                    raise PipelineError("unsafe_archive", "不支持该ZIP压缩算法")
                if entry.is_dir():
                    continue
                with archive.open(entry) as member:
                    data = member.read(limits.max_zip_member_bytes + 1)
                if len(data) != entry.file_size or len(data) > limits.max_zip_member_bytes:
                    raise PipelineError("zip_limit", "EPUB成员大小不一致")
                if name.lower().endswith((".xml", ".opf", ".ncx", ".xhtml", ".html", ".htm", ".svg", ".css")):
                    _safe_markup(data, name)
            container = ET.fromstring(archive.read("META-INF/container.xml"))
            rootfiles = [node.attrib.get("full-path", "") for node in container.iter()
                         if node.tag.rsplit("}", 1)[-1] == "rootfile"]
            if not rootfiles or not rootfiles[0]:
                raise PipelineError("invalid_epub", "EPUB缺少OPF")
            _local_reference("", rootfiles[0])
    except (zipfile.BadZipFile, KeyError, ET.ParseError, RuntimeError, NotImplementedError) as error:
        raise PipelineError("invalid_epub", "EPUB压缩包或结构损坏") from error


def _external(command: list[str], work: Path, output: Path | None = None) -> str:
    stdout = work / "external.stdout"
    stderr = work / "external.stderr"
    with stdout.open("wb") as out, stderr.open("wb") as err:
        try:
            result = subprocess.run(command, cwd=work, stdin=subprocess.DEVNULL, stdout=out, stderr=err,
                                    timeout=60, check=False, preexec_fn=_parent_death_signal,
                                    env={**os.environ, "LC_ALL": "C", "LANG": "C"})
        except subprocess.TimeoutExpired as error:
            raise PipelineError("timeout", "外部转换工具超过执行期限") from error
    if result.returncode:
        # Avoid returning arbitrary parser output/source content to the public API.
        raise PipelineError("converter_failed", "外部转换失败；文件可能损坏、受保护或不受支持")
    if output is not None:
        if not output.is_file():
            raise PipelineError("converter_failed", "转换未生成正文")
        return ""
    if stdout.stat().st_size > 1024 * 1024:
        raise PipelineError("resource_limit", "转换元数据超限")
    return stdout.read_text(encoding="utf-8", errors="replace")


def _extract_external(source: Path, format: str, work: Path, limits: PipelineLimits, converter) -> tuple[str, list[str]]:
    target = work / "extracted.txt"
    if format == "pdf":
        pdfinfo, pdftotext = shutil.which("pdfinfo"), shutil.which("pdftotext")
        if not pdfinfo or not pdftotext:
            raise PipelineError("capability_unavailable", "PDF转换需要安装Poppler pdfinfo/pdftotext；扫描PDF需要OCR")
        info = _external([pdfinfo, str(source)], work)
        encrypted = re.search(r"^Encrypted:\s*(\S+)", info, re.M)
        pages = re.search(r"^Pages:\s*(\d+)", info, re.M)
        if encrypted and encrypted.group(1).lower() != "no":
            raise PipelineError("drm_unsupported", "不转换加密或受保护的PDF")
        if not pages or int(pages.group(1)) > limits.max_pdf_pages:
            raise PipelineError("page_limit", "PDF页数超过上限或无法识别")
        urls = _external([pdfinfo, "-url", str(source)], work)
        if re.search(r"(?:https?|ftp|file|javascript|data):", urls, re.I):
            raise PipelineError("external_resource", "PDF包含外部资源/链接")
        if _external([pdfinfo, "-js", str(source)], work).strip():
            raise PipelineError("active_content", "不接受包含脚本的PDF")
        _external([pdftotext, "-enc", "UTF-8", "-layout", str(source), str(target)], work, target)
        warnings = ["PDF版式、图片、页眉页脚和多栏阅读顺序可能丢失；未经OCR"]
    else:
        program = shutil.which("ebook-convert")
        if not program:
            raise PipelineError("capability_unavailable", "MOBI/AZW3转换需要可选的Calibre ebook-convert")
        data = source.read_bytes()
        if len(data) < 86 or data[60:68] != b"BOOKMOBI":
            raise PipelineError("invalid_mobi", "文件不是支持的MOBI/AZW3容器")
        offset = int.from_bytes(data[78:82], "big")
        if offset + 16 > len(data):
            raise PipelineError("invalid_mobi", "MOBI首记录越界")
        if int.from_bytes(data[offset + 12:offset + 14], "big"):
            raise PipelineError("drm_unsupported", "不转换受DRM保护的MOBI/AZW3")
        _external([program, str(source), str(target)], work, target)
        warnings = ["MOBI/AZW3通过Calibre转换；图片、复杂排版未保留"]
    if target.stat().st_size > limits.max_text_bytes:
        raise PipelineError("text_limit", "提取正文超过上限")
    text = converter.decode_text(target.read_bytes())
    if not text.strip():
        raise PipelineError("ocr_required", "未提取到正文；扫描PDF需要另行OCR")
    return text, warnings


def _strict_epb(data: bytes, tools, limits: PipelineLimits) -> tuple[dict, dict]:
    if len(data) > limits.max_output_bytes or len(data) < tools.HEADER.size:
        raise PipelineError("output_limit", "EPB成品大小超限或头部截断")
    try:
        fields = tools.HEADER.unpack_from(data)
        if fields[5] != 0 or fields[9] != 5 * tools.DIRECTORY.size or fields[13] != 1 or fields[16] != b"\0" * 8:
            raise ValueError("unsupported RAW header")
        sections = {}
        expected = {b"META": 0, b"CHAP": 32, b"PARA": 32, b"BTBL": 48, b"TDAT": 0}
        for index in range(5):
            tag, flags, offset, length, count, size, checksum, reserved = tools.DIRECTORY.unpack_from(data, 128 + 40 * index)
            if tag in sections or tag not in expected or size != expected[tag] or not count:
                raise ValueError("invalid required section")
            sections[tag] = (data[offset:offset + length], count)
        if (sections[b"META"][1] != 1 or len(sections[b"META"][0]) > 16384 or
            sections[b"CHAP"][1] > 4096 or sections[b"PARA"][1] > 100000 or
            sections[b"TDAT"][1] != sections[b"BTBL"][1] or fields[14] > limits.max_text_bytes):
            raise ValueError("device resource limits")
        metadata = json.loads(sections[b"META"][0].decode("utf-8"))
        if not isinstance(metadata, dict):
            raise ValueError("invalid metadata")
        if metadata.get("encryption") or metadata.get("drm"):
            raise PipelineError("drm_unsupported", "EPB不能包含加密或DRM内容")
        total_raw = total_scalars = 0
        for row in tools.struct.iter_unpack(tools.BLOCK.format, sections[b"BTBL"][0]):
            if not 0 < row[4] <= 32768 or row[3] != row[4]:
                raise ValueError("RAW block limit")
            total_raw += row[4]
            total_scalars += row[5]
        if total_raw != len(sections[b"TDAT"][0]) or total_raw != fields[14] or total_scalars != fields[15]:
            raise ValueError("RAW/text coverage mismatch")
        for row in tools.struct.iter_unpack(tools.PARAGRAPH.format, sections[b"PARA"][0]):
            if not 0 < row[2] <= 1048576 or not row[3]:
                raise ValueError("paragraph limit")
        report = tools.verify(data)
        if len(report["text"].encode("utf-8")) > limits.max_text_bytes or any(c in report["text"] for c in ("\x00", "\ufeff")):
            raise ValueError("forbidden text")
        # The existing host verifier checks chapter coverage, but the device also
        # requires each paragraph's declared chapter to agree with CHAP ranges.
        for chapter_index, row in enumerate(report["chapters"]):
            first, count, title, flags, scalar_start, scalar_count = row
            if any(p[1] != chapter_index for p in report["paragraphs"][first:first + count]):
                raise ValueError("paragraph/chapter mismatch")
        return report, metadata
    except PipelineError:
        raise
    except (ValueError, KeyError, IndexError, OverflowError, tools.struct.error, UnicodeError) as error:
        raise PipelineError("invalid_epb", "EPB未通过RAW格式、完整性或设备资源限制校验") from error


def _book_worker(payload: dict, work: Path, limits: PipelineLimits) -> dict:
    source, format = _source(payload["source"], limits), payload["format"]
    tools, converter = _tools()
    original = source.read_bytes()
    source_hash = hashlib.sha256(original).hexdigest()
    warnings = []
    if format == "epb":
        package = original
    else:
        title = payload.get("title") or source.stem
        if not isinstance(title, str) or len(title) > 200:
            raise PipelineError("invalid_title", "书名最多200个字符")
        if format == "txt":
            text = converter.decode_text(original)
        elif format == "epub":
            _check_epub(source, limits)
            extracted = converter.extract_epub(source)
            title = payload.get("title") or extracted.title[:200]
            text, warnings = extracted.text, extracted.warnings + ["章节由文字标题推断；原目录/脚注链接可能丢失"]
        else:
            text, warnings = _extract_external(source, format, work, limits, converter)
        if not text.strip():
            raise PipelineError("empty_text", "未提取到可读正文")
        encoded = text.encode("utf-8")
        if len(encoded) > limits.max_text_bytes:
            raise PipelineError("text_limit", "正文超过转换上限")
        # Bound the existing compiler's in-memory and chapter-building work.
        paragraphs, chapters = tools.source_paragraphs(text)
        if len(paragraphs) > 100000 or len(chapters) > 4096:
            raise PipelineError("text_limit", "章节或段落数量超过设备能力")
        del paragraphs, chapters
        package = tools.build_txt(encoded, title, source_format=format, source_sha256=source_hash, warnings=warnings)
    report, metadata = _strict_epb(package, tools, limits)
    target = work / "prepared.epb"
    target.write_bytes(package)
    file_hash = hashlib.sha256(package).hexdigest()
    return {
        "epb_path": str(target), "title": str(metadata.get("title", source.stem))[:200],
        "chapters": len(report["chapters"]), "paragraphs": len(report["paragraphs"]),
        "preview": "\n\n".join(p[0] for p in report["paragraphs"])[:4000],
        "source_sha256": source_hash, "file_sha256": file_hash,
        "package_sha256": hashlib.sha256(package[tools.HEADER.size:]).hexdigest(),
        "size_bytes": len(package), "profile": PROFILE,
        "warnings": [str(w)[:300] for w in metadata.get("warnings", warnings)][:20],
    }


def _wrap(draw, text: str, font, width: int) -> list[str]:
    lines = []
    for paragraph in text.splitlines():
        current = ""
        for character in paragraph:
            if current and draw.textlength(current + character, font=font) > width:
                lines.append(current)
                current = character
            else:
                current += character
        lines.append(current)
    return lines


def _frame_worker(payload: dict, work: Path, limits: PipelineLimits) -> dict:
    import warnings
    from PIL import Image, ImageDraw, ImageFont, ImageOps, UnidentifiedImageError
    Image.MAX_IMAGE_PIXELS = limits.max_image_pixels
    warnings.simplefilter("error", Image.DecompressionBombWarning)
    card = payload["card"]
    dark = card["theme"] == "dark"
    background, foreground, secondary = (0, 255, 224) if dark else (255, 0, 32)
    canvas = Image.new("L", (FRAME_WIDTH, FRAME_HEIGHT), background)
    if payload.get("image"):
        try:
            with Image.open(payload["image"]) as source:
                if (source.format not in {"JPEG", "PNG", "BMP"} or getattr(source, "n_frames", 1) != 1 or
                    source.width > limits.max_image_side or source.height > limits.max_image_side or
                    source.width * source.height > limits.max_image_pixels):
                    raise PipelineError("image_limit", "图片格式、尺寸、像素数或动画超过支持范围")
                if source.format == "JPEG":
                    # Decode a subsampled JPEG instead of allocating its full RGB surface.
                    source.draft("RGB", (FRAME_WIDTH, FRAME_HEIGHT))
                source.load()
                ImageOps.exif_transpose(source, in_place=True)
                # Resize before the RGBA conversion: 12MP photos must not create
                # multiple full-resolution surfaces in the 256MiB child budget.
                fitted = ImageOps.contain(source, (FRAME_WIDTH, FRAME_HEIGHT)).convert("RGBA")
                backdrop = Image.new("RGBA", fitted.size, (background, background, background, 255))
                fitted = Image.alpha_composite(backdrop, fitted).convert("L")
                canvas.paste(fitted, ((FRAME_WIDTH - fitted.width) // 2, (FRAME_HEIGHT - fitted.height) // 2))
        except PipelineError:
            raise
        except (UnidentifiedImageError, OSError, ValueError, Image.DecompressionBombError, Image.DecompressionBombWarning) as error:
            raise PipelineError("invalid_image", "图片损坏或触发解压尺寸保护") from error
    if any(card[name] for name in CARD_TEXT_FIELDS):
        font_path = _font_path()
        if not font_path:
            raise PipelineError("capability_unavailable", "卡片渲染需要安装Noto Sans CJK中文字体")
        draw = ImageDraw.Draw(canvas)
        title_font = ImageFont.truetype(font_path, 74) if card["title"] else None
        subtitle_font = ImageFont.truetype(font_path, 42) if card["subtitle"] else None
        body_font = ImageFont.truetype(font_path, 48) if card["body"] else None
        title_lines = _wrap(draw, card["title"], title_font, FRAME_WIDTH - 160)
        subtitle_lines = _wrap(draw, card["subtitle"], subtitle_font, FRAME_WIDTH - 160)
        body_lines = _wrap(draw, card["body"], body_font, FRAME_WIDTH - 160)
        footer = "  ·  ".join(value for value in (card["time"], card["footer"]) if value)
        foot_font = ImageFont.truetype(font_path, 34) if footer else None
        footer_lines = _wrap(draw, footer, foot_font, FRAME_WIDTH - 160)
        required = (len(title_lines) * 108 + len(subtitle_lines) * 64 +
                    len(body_lines) * 76 + len(footer_lines) * 54)
        if required > FRAME_HEIGHT - 160:
            raise PipelineError("text_overflow", "卡片文字超出可读版面，请缩短正文")
        if payload.get("image"):
            text_height = len(title_lines) * 108 + len(subtitle_lines) * 64 + len(body_lines) * 76
            if text_height:
                draw.rectangle((48, 48, FRAME_WIDTH - 48, 96 + text_height), fill=background)
            if footer_lines:
                draw.rectangle((48, FRAME_HEIGHT - 96 - len(footer_lines) * 54,
                                FRAME_WIDTH - 48, FRAME_HEIGHT - 48), fill=background)
        y = 80
        for lines, font, spacing in ((title_lines, title_font, 108),
                                     (subtitle_lines, subtitle_font, 64), (body_lines, body_font, 76)):
            for line in lines:
                draw.text((80, y), line, fill=foreground, font=font)
                y += spacing
        y = FRAME_HEIGHT - 80 - len(footer_lines) * 54
        for line in footer_lines:
            draw.text((80, y), line, fill=secondary, font=foot_font)
            y += 54
    # Quantize to the display's 16 gray values before encoding a baseline JPEG.
    canvas = canvas.point(lambda p: round(p / 17) * 17)
    target = work / "prepared.jpg"
    canvas.save(target, "JPEG", quality=88, optimize=False, progressive=False)
    data = target.read_bytes()
    if len(data) > limits.max_output_bytes:
        raise PipelineError("output_limit", "图片成品超过输出上限")
    return {"image_path": str(target), "file_sha256": hashlib.sha256(data).hexdigest(),
            "size_bytes": len(data), "width": FRAME_WIDTH, "height": FRAME_HEIGHT,
            "format": "JPEG", "profile": "ED103TC2-JPEG-GRAY-1872x1404", "warnings": []}


def _worker_main() -> None:
    operation, request_file, response_file = sys.argv[2:5]
    reply = {}
    try:
        _parent_death_signal()
        request = json.loads(Path(request_file).read_text(encoding="utf-8"))
        limits = PipelineLimits(**request["limits"])
        _validate_limits(limits)
        _resource_limits(limits)
        _deny_network(required=request["payload"].get("format") in {"mobi", "azw3"})
        work = Path(response_file).resolve().parent
        result = (_book_worker if operation == "book" else _frame_worker)(request["payload"], work, limits)
        reply = {"ok": True, "result": result}
    except PipelineError as error:
        reply = {"ok": False, "error": {"code": error.code, "message": error.message}}
    except MemoryError:
        reply = {"ok": False, "error": {"code": "resource_limit", "message": "任务超过内存限制"}}
    except Exception:
        reply = {"ok": False, "error": {"code": "conversion_failed", "message": "文件无法处理；请检查格式或查看管理员任务记录"}}
    Path(response_file).write_text(json.dumps(reply, ensure_ascii=False), encoding="utf-8")


if __name__ == "__main__" and len(sys.argv) == 5 and sys.argv[1] == "--worker":
    _worker_main()
