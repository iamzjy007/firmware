#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import html
import os
import posixpath
import shutil
import subprocess
import tempfile
import zipfile
from dataclasses import dataclass
from html.parser import HTMLParser
from pathlib import Path, PurePosixPath
from urllib.parse import unquote
from xml.etree import ElementTree

from epb_tool import build_txt, verify

# 只需修改以下两个目录，然后运行：python tools/epb/batch_convert.py
INPUT_DIR = Path(r'D:\books\input')
OUTPUT_DIR = Path(r'D:\books\output')

# 留空时自动查找。MOBI/AZW3 需要 Calibre，PDF 需要 pdftotext。
EBOOK_CONVERT = ''
PDFTOTEXT = ''
OVERWRITE = True

SUPPORTED_SUFFIXES = {'.txt', '.epub', '.mobi', '.azw3', '.pdf', '.html', '.htm'}
BLOCK_TAGS = {
    'address', 'article', 'aside', 'blockquote', 'br', 'caption', 'dd', 'div', 'dl', 'dt',
    'figcaption', 'figure', 'footer', 'form', 'h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'header',
    'hr', 'li', 'main', 'nav', 'ol', 'p', 'pre', 'section', 'table', 'tbody', 'td', 'tfoot',
    'th', 'thead', 'tr', 'ul',
}


class ConversionError(RuntimeError):
    pass


class TextHTMLParser(HTMLParser):
    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self.parts: list[str] = []
        self.skip_depth = 0

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        tag = tag.lower()
        if tag in {'script', 'style', 'svg'}:
            self.skip_depth += 1
        elif not self.skip_depth and tag in BLOCK_TAGS:
            self.parts.append('\n')

    def handle_startendtag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        if not self.skip_depth and tag.lower() in BLOCK_TAGS:
            self.parts.append('\n')

    def handle_endtag(self, tag: str) -> None:
        tag = tag.lower()
        if tag in {'script', 'style', 'svg'}:
            self.skip_depth = max(0, self.skip_depth - 1)
        elif not self.skip_depth and tag in BLOCK_TAGS:
            self.parts.append('\n')

    def handle_data(self, data: str) -> None:
        if not self.skip_depth:
            self.parts.append(data)

    def text(self) -> str:
        return normalize_text(''.join(self.parts))


@dataclass
class ExtractedBook:
    text: str
    title: str
    source_format: str
    warnings: list[str]


def normalize_text(value: str) -> str:
    value = value.replace('\r\n', '\n').replace('\r', '\n').replace('\u00a0', ' ')
    lines = []
    blank = False
    for raw_line in value.split('\n'):
        line = ' '.join(raw_line.split())
        if line:
            lines.append(line)
            blank = False
        elif lines and not blank:
            lines.append('')
            blank = True
    return '\n'.join(lines).strip()


def decode_text(data: bytes) -> str:
    for encoding in ('utf-8-sig', 'gb18030', 'utf-16'):
        try:
            text = data.decode(encoding)
            if '\x00' not in text:
                return normalize_text(text)
        except UnicodeDecodeError:
            pass
    raise ConversionError('无法识别文本编码（支持 UTF-8、GB18030、UTF-16）')


def html_to_text(data: bytes) -> str:
    parser = TextHTMLParser()
    parser.feed(decode_text(data))
    parser.close()
    return parser.text()


def xml_local_name(tag: str) -> str:
    return tag.rsplit('}', 1)[-1]


def safe_zip_name(base: str, href: str) -> str:
    name = posixpath.normpath(posixpath.join(posixpath.dirname(base), unquote(href).split('#', 1)[0]))
    if name.startswith('../') or name.startswith('/'):
        raise ConversionError(f'EPUB 内含非法路径：{href}')
    return str(PurePosixPath(name))


def extract_epub(path: Path) -> ExtractedBook:
    try:
        with zipfile.ZipFile(path) as archive:
            container = ElementTree.fromstring(archive.read('META-INF/container.xml'))
            rootfile = next(
                (node.attrib.get('full-path') for node in container.iter() if xml_local_name(node.tag) == 'rootfile'),
                None,
            )
            if not rootfile:
                raise ConversionError('EPUB 缺少 OPF 路径')
            package = ElementTree.fromstring(archive.read(rootfile))
            title = next(
                (''.join(node.itertext()).strip() for node in package.iter() if xml_local_name(node.tag) == 'title'),
                '',
            ) or path.stem
            manifest = {
                node.attrib['id']: node.attrib.get('href', '')
                for node in package.iter()
                if xml_local_name(node.tag) == 'item' and node.attrib.get('id')
            }
            spine = [
                node.attrib.get('idref', '')
                for node in package.iter()
                if xml_local_name(node.tag) == 'itemref' and node.attrib.get('linear', 'yes') != 'no'
            ]
            chapters = []
            for item_id in spine:
                href = manifest.get(item_id)
                if not href:
                    continue
                content = archive.read(safe_zip_name(rootfile, href))
                chapter = html_to_text(content)
                if chapter:
                    chapters.append(chapter)
    except (KeyError, zipfile.BadZipFile, ElementTree.ParseError) as error:
        raise ConversionError(f'EPUB 结构无效：{error}') from error
    if not chapters:
        raise ConversionError('EPUB 没有可提取的正文')
    return ExtractedBook('\n\n'.join(chapters), title, 'epub', ['图片及复杂版式未写入 EPB-TEXT'])


def find_program(configured: str, names: list[str], common_paths: list[Path]) -> str | None:
    if configured:
        candidate = Path(configured)
        return str(candidate) if candidate.is_file() else shutil.which(configured)
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    for candidate in common_paths:
        if candidate.is_file():
            return str(candidate)
    return None


def run_text_converter(command: list[str], output: Path, format_name: str) -> str:
    result = subprocess.run(command, capture_output=True, text=True, encoding='utf-8', errors='replace')
    if result.returncode != 0:
        message = (result.stderr or result.stdout).strip()
        raise ConversionError(f'{format_name} 转换失败：{message or "外部程序退出异常"}')
    if not output.is_file():
        raise ConversionError(f'{format_name} 转换未生成文本')
    text = decode_text(output.read_bytes())
    if not text:
        raise ConversionError(f'{format_name} 未提取到文字，可能是扫描版或受 DRM 保护')
    return text


def extract_external(path: Path, suffix: str) -> ExtractedBook:
    with tempfile.TemporaryDirectory(prefix='epb-convert-') as temp_dir:
        output = Path(temp_dir) / 'book.txt'
        if suffix == '.pdf':
            program = find_program(PDFTOTEXT, ['pdftotext'], [Path(r'D:\Program\Git\mingw64\bin\pdftotext.exe')])
            if not program:
                raise ConversionError('未找到 pdftotext，请安装 Poppler 或配置 PDFTOTEXT')
            text = run_text_converter([program, '-enc', 'UTF-8', '-layout', str(path), str(output)], output, 'PDF')
            warning = 'PDF 图片、页眉页脚及复杂版式可能无法保留'
        else:
            program = find_program(
                EBOOK_CONVERT,
                ['ebook-convert'],
                [Path(os.environ.get('ProgramFiles', r'C:\Program Files')) / 'Calibre2' / 'ebook-convert.exe'],
            )
            if not program:
                raise ConversionError('未找到 Calibre ebook-convert，MOBI/AZW3 需要安装 Calibre 或配置 EBOOK_CONVERT')
            text = run_text_converter([program, str(path), str(output)], output, suffix[1:].upper())
            warning = '图片及复杂版式未写入 EPB-TEXT'
    return ExtractedBook(text, path.stem, suffix[1:], [warning])


def extract_book(path: Path) -> ExtractedBook:
    suffix = path.suffix.lower()
    if suffix == '.txt':
        return ExtractedBook(decode_text(path.read_bytes()), path.stem, 'txt', [])
    if suffix in {'.html', '.htm'}:
        return ExtractedBook(html_to_text(path.read_bytes()), path.stem, 'html', ['图片及复杂版式未写入 EPB-TEXT'])
    if suffix == '.epub':
        return extract_epub(path)
    if suffix in {'.pdf', '.mobi', '.azw3'}:
        return extract_external(path, suffix)
    raise ConversionError(f'不支持的格式：{suffix}')


def convert_one(source: Path, output: Path) -> None:
    original = source.read_bytes()
    book = extract_book(source)
    if not book.text:
        raise ConversionError('未提取到正文')
    package = build_txt(
        book.text.encode('utf-8'),
        book.title,
        source_format=book.source_format,
        source_sha256=hashlib.sha256(original).hexdigest(),
        warnings=book.warnings,
    )
    verify(package)
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_suffix(output.suffix + '.tmp')
    temporary.write_bytes(package)
    temporary.replace(output)


def convert_directory(input_dir: Path, output_dir: Path) -> tuple[int, int, int]:
    input_dir = input_dir.expanduser().resolve()
    output_dir = output_dir.expanduser().resolve()
    if not input_dir.is_dir():
        raise ConversionError(f'输入目录不存在：{input_dir}')
    sources = []
    for path in sorted(input_dir.rglob('*')):
        if not path.is_file() or path.suffix.lower() not in SUPPORTED_SUFFIXES:
            continue
        try:
            path.resolve().relative_to(output_dir)
        except ValueError:
            sources.append(path)
    converted = skipped = failed = 0
    for source in sources:
        output = output_dir / source.relative_to(input_dir).with_suffix('.epb')
        if output.exists() and not OVERWRITE:
            print(f'[跳过] {source} -> {output}')
            skipped += 1
            continue
        try:
            convert_one(source, output)
            print(f'[成功] {source} -> {output}')
            converted += 1
        except Exception as error:
            print(f'[失败] {source}: {error}')
            failed += 1
    return converted, skipped, failed


def main() -> int:
    try:
        converted, skipped, failed = convert_directory(INPUT_DIR, OUTPUT_DIR)
    except ConversionError as error:
        print(f'[错误] {error}')
        return 2
    print(f'完成：成功 {converted}，跳过 {skipped}，失败 {failed}')
    return 1 if failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
