"""Conversion/rendering regression fixtures, executed through the public process API.

Run from the repository root:
    python3 -m unittest discover -s bookstore/pipeline_tests -v
"""
from __future__ import annotations

from dataclasses import replace
import hashlib
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
import warnings
import zipfile
import zlib

from PIL import Image

REPOSITORY = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPOSITORY / 'bookstore' / 'backend'))
sys.path.insert(0, str(REPOSITORY / 'firmware' / 'tools' / 'epb'))

import library_pipeline as pipeline
from epb_tool import DIRECTORY, HEADER, build_txt, verify


CONTAINER = '''<?xml version="1.0"?>
<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
<rootfiles><rootfile full-path="OEBPS/content.opf"/></rootfiles></container>'''
PACKAGE = '''<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>管线测试书</dc:title></metadata>
<manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/></manifest>
<spine><itemref idref="one"/></spine></package>'''
CHAPTER = '<html><body><h1>第一章 开始</h1><p>中文与 English 内容。</p></body></html>'


def make_epub(
    path: Path, *, container: str = CONTAINER, package: str = PACKAGE,
    chapter: str = CHAPTER, extra: dict[str, bytes] | None = None,
    compression: int = zipfile.ZIP_DEFLATED,
) -> None:
    with zipfile.ZipFile(path, 'w', compression=compression) as archive:
        archive.writestr('mimetype', 'application/epub+zip', compress_type=zipfile.ZIP_STORED)
        archive.writestr('META-INF/container.xml', container)
        archive.writestr('OEBPS/content.opf', package)
        archive.writestr('OEBPS/one.xhtml', chapter)
        for name, data in (extra or {}).items():
            archive.writestr(name, data)


def make_pdf(path: Path, text: bytes = b'PDF chapter content') -> None:
    """A real one-page text PDF, with a consistent xref table."""
    stream = b'BT /F1 18 Tf 72 720 Td (' + text + b') Tj ET'
    objects = [
        b'<< /Type /Catalog /Pages 2 0 R >>',
        b'<< /Type /Pages /Kids [3 0 R] /Count 1 >>',
        b'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] '
        b'/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>',
        b'<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>',
        b'<< /Length ' + str(len(stream)).encode() + b' >>\nstream\n' + stream + b'\nendstream',
    ]
    data = bytearray(b'%PDF-1.4\n')
    offsets = [0]
    for index, obj in enumerate(objects, 1):
        offsets.append(len(data))
        data.extend(f'{index} 0 obj\n'.encode() + obj + b'\nendobj\n')
    xref = len(data)
    data.extend(f'xref\n0 {len(objects) + 1}\n'.encode())
    data.extend(b'0000000000 65535 f \n')
    for offset in offsets[1:]:
        data.extend(f'{offset:010d} 00000 n \n'.encode())
    data.extend(f'trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n'.encode())
    path.write_bytes(data)


def epb_with_unused_tdat_byte() -> bytes:
    """All CRCs/hashes are valid; firmware still requires block coverage."""
    data = bytearray(build_txt('第一章\n正文。'.encode()))
    record_offset = HEADER.size + 4 * DIRECTORY.size
    row = list(DIRECTORY.unpack_from(data, record_offset))
    assert row[0] == b'TDAT' and row[2] + row[3] == len(data)
    data.extend(b'X')
    row[3] += 1
    row[6] = zlib.crc32(data[row[2]:row[2] + row[3]]) & 0xFFFFFFFF
    DIRECTORY.pack_into(data, record_offset, *row)
    header = list(HEADER.unpack_from(data))
    header[7] = len(data)
    header[11] = hashlib.sha256(data[HEADER.size:]).digest()
    header[12] = 0
    HEADER.pack_into(data, 0, *header)
    struct.pack_into('<I', data, 96, zlib.crc32(data[:HEADER.size]) & 0xFFFFFFFF)
    return bytes(data)


class PipelineTestCase(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix='bookstore-pipeline-test-')
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.output = self.base / 'output'

    def assert_no_artifact(self) -> None:
        if self.output.exists():
            self.assertEqual(list(self.output.rglob('*.epb')), [])
            self.assertEqual(list(self.output.rglob('*.jpg')), [])

    def failed_book(self, path: Path, fmt: str, **kwargs) -> pipeline.PipelineError:
        with self.assertRaises(pipeline.PipelineError) as caught:
            pipeline.convert_book(path, fmt, self.output, **kwargs)
        self.assertIsInstance(caught.exception.code, str)
        self.assertTrue(str(caught.exception))
        self.assert_no_artifact()
        return caught.exception

    def assert_book(self, result: dict, expected_text: str) -> bytes:
        path = Path(result['epb_path'])
        self.assertTrue(path.is_absolute())
        self.assertTrue(path.resolve().is_relative_to(self.output.resolve()))
        data = path.read_bytes()
        report = verify(data)
        self.assertIn(expected_text, report['text'])
        self.assertEqual(result['size_bytes'], len(data))
        self.assertEqual(result['file_sha256'], hashlib.sha256(data).hexdigest())
        self.assertEqual(result['package_sha256'], hashlib.sha256(data[HEADER.size:]).hexdigest())
        self.assertNotEqual(result['package_sha256'], result['file_sha256'])
        self.assertEqual(result['chapters'], len(report['chapters']))
        self.assertEqual(result['paragraphs'], len(report['paragraphs']))
        self.assertIn('EPB-TEXT/1.0', result['profile'])
        self.assertTrue(result['preview'])
        return data

    def test_txt_utf8_gb18030_and_utf16_produce_real_epb(self) -> None:
        for encoding in ('utf-8', 'gb18030', 'utf-16'):
            with self.subTest(encoding=encoding):
                source = self.base / f'书-{encoding}.txt'
                source.write_bytes('第一章 开始\n中文正文与 English。'.encode(encoding))
                result = pipeline.convert_book(source, 'txt', self.output)
                self.assert_book(result, '中文正文与 English。')
                self.assertEqual(result['source_sha256'], hashlib.sha256(source.read_bytes()).hexdigest())

    def test_epub_spine_title_and_chinese_text(self) -> None:
        source = self.base / 'source.epub'
        make_epub(source)
        result = pipeline.convert_book(source, '.epub', self.output)
        self.assertEqual(result['title'], '管线测试书')
        self.assert_book(result, '中文与 English 内容。')
        self.assertTrue(result['warnings'])

    def test_existing_epb_is_validated_and_preserved(self) -> None:
        source = self.base / 'source.epb'
        original = build_txt('第一章 测试\n可信原文。'.encode(), 'EPB安全样书')
        source.write_bytes(original)
        result = pipeline.convert_book(source, 'epb', self.output)
        self.assertEqual(self.assert_book(result, '可信原文。'), original)

    def test_corrupt_epb_rejected_without_publishing(self) -> None:
        source = self.base / 'corrupt.epb'
        data = bytearray(build_txt('第一章\n正文'.encode()))
        data[-1] ^= 1
        source.write_bytes(data)
        self.failed_book(source, 'epb')

    def test_valid_hash_but_unsupported_epb_features_rejected(self) -> None:
        source = self.base / 'compressed.epb'
        data = bytearray(build_txt('第一章\n正文'.encode()))
        struct.pack_into('<I', data, 16, 1)
        struct.pack_into('<I', data, 96, 0)
        struct.pack_into('<I', data, 96, zlib.crc32(data[:HEADER.size]) & 0xFFFFFFFF)
        source.write_bytes(data)
        self.failed_book(source, 'epb')

    def test_epb_metadata_must_fit_device_limit(self) -> None:
        source = self.base / 'huge-meta.epb'
        source.write_bytes(build_txt('正文'.encode(), '字' * 6000))
        self.failed_book(source, 'epb')

    def test_epb_paragraph_must_fit_device_limit(self) -> None:
        source = self.base / 'huge-paragraph.epb'
        source.write_bytes(build_txt(b'x' * (1024 * 1024 + 1)))
        self.failed_book(source, 'epb')

    def test_epb_valid_hashes_but_unused_text_bytes_rejected(self) -> None:
        source = self.base / 'unused-text.epb'
        data = epb_with_unused_tdat_byte()
        verify(data)  # Legacy host verifier lacks this device coverage rule.
        source.write_bytes(data)
        self.failed_book(source, 'epb')

    def test_input_and_text_limits_rejected(self) -> None:
        source = self.base / 'large.txt'
        source.write_text('正文' * 100, encoding='utf-8')
        self.failed_book(source, 'txt', limits=replace(pipeline.PipelineLimits(), max_input_bytes=50))
        self.failed_book(source, 'txt', limits=replace(pipeline.PipelineLimits(), max_text_bytes=50))

    def test_output_limit_rejected(self) -> None:
        source = self.base / 'source.txt'
        source.write_text('第一章\n正文。', encoding='utf-8')
        self.failed_book(source, 'txt', limits=replace(pipeline.PipelineLimits(), max_output_bytes=100))

    def test_deployed_tools_directory_override(self) -> None:
        source = self.base / 'source.txt'
        source.write_text('第一章\n部署工具目录。', encoding='utf-8')
        tools = self.base / 'deployed-tools'
        tools.mkdir()
        for name in ('epb_tool.py', 'batch_convert.py'):
            shutil.copy2(REPOSITORY / 'firmware' / 'tools' / 'epb' / name, tools / name)
        with patch.dict(os.environ, {'PIPELINE_EPB_TOOLS_DIR': str(tools)}):
            result = pipeline.convert_book(source, 'txt', self.output)
            self.assert_book(result, '部署工具目录。')

    def test_invalid_tools_directory_reports_capability_error(self) -> None:
        source = self.base / 'source.txt'
        source.write_text('第一章\n正文。', encoding='utf-8')
        with patch.dict(os.environ, {'PIPELINE_EPB_TOOLS_DIR': str(self.base / 'missing-tools')}):
            error = self.failed_book(source, 'txt')
        self.assertEqual(error.code, 'capability_unavailable')

    def test_epub_zip_limits_rejected(self) -> None:
        source = self.base / 'source.epub'
        for name, limits in [
            ('members', replace(pipeline.PipelineLimits(), max_zip_members=3)),
            ('expanded', replace(pipeline.PipelineLimits(), max_zip_expanded_bytes=50)),
            ('member', replace(pipeline.PipelineLimits(), max_zip_member_bytes=50)),
        ]:
            with self.subTest(limit=name):
                make_epub(source)
                self.failed_book(source, 'epub', limits=limits)

    def test_epub_high_compression_ratio_rejected(self) -> None:
        source = self.base / 'bomb.epub'
        make_epub(source, extra={'padding.txt': b'A' * 200000})
        self.failed_book(source, 'epub')

    def test_epub_traversal_and_duplicate_names_rejected(self) -> None:
        source = self.base / 'unsafe.epub'
        make_epub(source, extra={'../escaped.txt': b'bad'})
        self.failed_book(source, 'epub')
        self.assertFalse((self.base / 'escaped.txt').exists())
        make_epub(source)
        with warnings.catch_warnings():
            warnings.simplefilter('ignore', UserWarning)
            with zipfile.ZipFile(source, 'a') as archive:
                archive.writestr('OEBPS/one.xhtml', CHAPTER)
        self.failed_book(source, 'epub')

    def test_epub_drm_entity_and_external_resource_rejected(self) -> None:
        source = self.base / 'unsafe.epub'
        cases = [
            {'extra': {'META-INF/encryption.xml': b'<encryption/>'}},
            {'container': CONTAINER.replace(
                '<?xml version="1.0"?>',
                '<?xml version="1.0"?><!DOCTYPE container [<!ENTITY x SYSTEM "file:///etc/passwd">]>',
            )},
            {'chapter': '<html><body><img src="https://example.com/track.png"/><p>正文</p></body></html>'},
        ]
        for params in cases:
            with self.subTest(params=params):
                make_epub(source, **params)
                self.failed_book(source, 'epub')

    def test_epub_style_element_external_resource_rejected(self) -> None:
        source = self.base / 'external-style.epub'
        make_epub(source, chapter='<html><head><style>@import "https://example.com/style.css";</style></head>'
                  '<body><h1>第一章</h1><p>正文。</p></body></html>')
        self.failed_book(source, 'epub')

    def test_epub_utf16_entity_and_symlink_rejected(self) -> None:
        source = self.base / 'unsafe.epub'
        entity = CONTAINER.replace('<?xml version="1.0"?>',
            '<?xml version="1.0" encoding="UTF-16"?><!DOCTYPE container [<!ENTITY x "value">]>')
        make_epub(source)
        with warnings.catch_warnings():
            warnings.simplefilter('ignore', UserWarning)
            with zipfile.ZipFile(source, 'a') as archive:
                archive.writestr('META-INF/entity.xml', entity.encode('utf-16'))
        self.failed_book(source, 'epub')
        make_epub(source)
        entry = zipfile.ZipInfo('OEBPS/link.xhtml')
        entry.create_system = 3
        entry.external_attr = (0o120777 << 16)
        with zipfile.ZipFile(source, 'a') as archive:
            archive.writestr(entry, '../../outside')
        self.failed_book(source, 'epub')

    def test_broken_zip_and_failure_then_retry_same_directory(self) -> None:
        source = self.base / 'source.epub'
        source.write_bytes(b'PK\x03\x04broken archive')
        self.failed_book(source, 'epub')
        make_epub(source)
        self.assert_book(pipeline.convert_book(source, 'epub', self.output), '中文与 English 内容。')

    def test_cancelled_job_leaves_no_artifact(self) -> None:
        source = self.base / 'source.txt'
        source.write_text('第一章\n正文。', encoding='utf-8')
        cancelled = threading.Event()
        cancelled.set()
        error = self.failed_book(source, 'txt', cancel_event=cancelled)
        self.assertIn('cancel', error.code.lower())

    def test_running_job_can_be_cancelled(self) -> None:
        source = self.base / 'source.txt'
        source.write_text('第一章\n' + ('正文与长文本。\n' * 20000), encoding='utf-8')
        cancelled = threading.Event()
        timer = threading.Timer(0.01, cancelled.set)
        timer.start()
        self.addCleanup(timer.cancel)
        started = time.monotonic()
        error = self.failed_book(source, 'txt', cancel_event=cancelled)
        self.assertIn('cancel', error.code.lower())
        self.assertLess(time.monotonic() - started, 5)

    def test_hard_timeout_leaves_no_artifact(self) -> None:
        source = self.base / 'source.txt'
        source.write_text('第一章\n' + ('正文与长文本。\n' * 20000), encoding='utf-8')
        started = time.monotonic()
        error = self.failed_book(source, 'txt', timeout=0.001)
        self.assertIn('timeout', error.code.lower())
        self.assertLess(time.monotonic() - started, 5)

    @unittest.skipUnless(shutil.which('pdftotext') and shutil.which('pdfinfo'), 'Poppler is optional')
    def test_real_text_pdf_conversion(self) -> None:
        source = self.base / 'source.pdf'
        make_pdf(source)
        result = pipeline.convert_book(source, 'pdf', self.output)
        self.assert_book(result, 'PDF chapter content')
        self.assertTrue(result['warnings'])

    def test_optional_converter_absence_is_explicit_capability_error(self) -> None:
        for format in ('pdf', 'mobi', 'azw3'):
            with self.subTest(format=format), patch.dict(os.environ, {'PATH': ''}):
                source = self.base / ('source.' + format)
                if format == 'pdf':
                    make_pdf(source)
                else:
                    source.write_bytes(b'optional format fixture')
                error = self.failed_book(source, format)
                self.assertEqual(error.code, 'capability_unavailable')

    def assert_frame(self, result: dict) -> None:
        path = Path(result['image_path'])
        self.assertTrue(path.is_absolute())
        self.assertTrue(path.resolve().is_relative_to(self.output.resolve()))
        data = path.read_bytes()
        self.assertEqual(result['file_sha256'], hashlib.sha256(data).hexdigest())
        self.assertEqual(result['size_bytes'], len(data))
        self.assertEqual((result['width'], result['height']), (1872, 1404))
        with Image.open(path) as image:
            image.load()
            self.assertEqual(image.format, 'JPEG')
            self.assertEqual(image.mode, 'L')
            self.assertEqual(image.size, (1872, 1404))
            self.assertFalse(image.info.get('progressive', False))
            self.assertLess(image.getextrema()[0], image.getextrema()[1])

    def test_card_chinese_text_renders_gray_baseline_jpeg(self) -> None:
        result = pipeline.render_frame(
            {'title': '每日金句', 'body': '愿你今日平安。\n这是支持中文的电子纸卡片。', 'time': '2026-11-02'},
            self.output,
        )
        self.assert_frame(result)

    def test_light_dark_background_and_theme_only_photo_preserve_pixels(self) -> None:
        source = self.base / 'gray-photo.png'
        Image.new('L', (100, 100), 136).save(source)
        photo_centers = []
        for theme, background in (('light', 255), ('dark', 0)):
            with self.subTest(theme=theme):
                card = pipeline.render_frame({'title': '主题测试', 'theme': theme}, self.output)
                with Image.open(card['image_path']) as image:
                    image.load()
                    self.assertEqual(image.getpixel((0, 0)), background)
                photo = pipeline.render_frame({'theme': theme}, self.output, image_path=source)
                with Image.open(photo['image_path']) as image:
                    image.load()
                    self.assertEqual(image.getpixel((0, 0)), background)
                    center = image.getpixel((1872 // 2, 1404 // 2))
                    photo_centers.append(center)
                    self.assertLessEqual(abs(center - 136), 2)
        self.assertLessEqual(abs(photo_centers[0] - photo_centers[1]), 1)

    def test_subtitle_changes_hash_and_draws_actual_subtitle_strokes(self) -> None:
        control = pipeline.render_frame({'title': '主日预告', 'theme': 'light'}, self.output)
        subtitle = pipeline.render_frame(
            {'title': '主日预告', 'subtitle': '欢迎来到本周聚会', 'theme': 'light'}, self.output,
        )
        self.assertNotEqual(control['file_sha256'], subtitle['file_sha256'])
        # One title line starts at y=80 with 108px spacing. A subtitle begins
        # around y=188; the control card has no body or other text in this band.
        region = (80, 188, 1700, 285)
        with Image.open(control['image_path']) as plain, Image.open(subtitle['image_path']) as marked:
            plain.load(); marked.load()
            self.assertGreaterEqual(plain.crop(region).getextrema()[0], 245)
            self.assertLessEqual(marked.crop(region).getextrema()[0], 64)

    def test_invalid_theme_empty_theme_only_and_long_subtitle_rejected(self) -> None:
        for theme in ('sepia', 123, ['dark'], {'name': 'dark'}):
            with self.subTest(theme=theme), self.assertRaises(pipeline.PipelineError):
                pipeline.render_frame({'title': '主题测试', 'theme': theme}, self.output)
        for theme in ('light', 'dark'):
            with self.subTest(empty_theme=theme), self.assertRaises(pipeline.PipelineError) as caught:
                pipeline.render_frame({'theme': theme}, self.output)
            self.assertEqual(caught.exception.code, 'empty_card')
        with self.assertRaises(pipeline.PipelineError):
            pipeline.render_frame({'title': '副标题测试', 'subtitle': '字' * 301}, self.output)
        self.assert_no_artifact()

    def test_png_and_jpeg_uploads_adapt_to_frame(self) -> None:
        for fmt in ('PNG', 'JPEG'):
            with self.subTest(format=fmt):
                source = self.base / ('photo.' + fmt.lower())
                image = Image.new('RGB', (640, 480), '#2680a0')
                image.paste('#e0e0e0', (0, 0, 320, 480))
                image.save(source, format=fmt)
                result = pipeline.render_frame({}, self.output, image_path=source)
                self.assert_frame(result)

    def test_real_bmp_upload_adapts_to_baseline_jpeg(self) -> None:
        source = self.base / 'photo.bmp'
        image = Image.new('RGB', (640, 480), '#204060')
        image.paste('#f0f0f0', (0, 0, 320, 480))
        image.save(source, format='BMP')
        with Image.open(source) as uploaded:
            self.assertEqual(uploaded.format, 'BMP')
        result = pipeline.render_frame({}, self.output, image_path=source)
        self.assert_frame(result)
        self.assertIn('bmp', pipeline.capabilities()['frame']['input_formats'])

    def test_oversized_image_rejected_before_full_decode(self) -> None:
        source = self.base / 'wide.png'
        Image.new('RGB', (4097, 2), 'white').save(source)
        with self.assertRaises(pipeline.PipelineError):
            pipeline.render_frame({}, self.output, image_path=source)
        self.assert_no_artifact()

    def test_image_pixel_count_and_text_overflow_rejected(self) -> None:
        source = self.base / 'pixels.png'
        Image.new('RGB', (400, 400), 'white').save(source)
        with self.assertRaises(pipeline.PipelineError):
            pipeline.render_frame({}, self.output, image_path=source,
                                  limits=replace(pipeline.PipelineLimits(), max_image_pixels=100000))
        self.assert_no_artifact()
        with self.assertRaises(pipeline.PipelineError) as caught:
            pipeline.render_frame({'body': '非常长的正文。' * 180}, self.output)
        self.assertEqual(caught.exception.code, 'text_overflow')
        self.assert_no_artifact()

    def test_corrupt_image_rejected(self) -> None:
        source = self.base / 'bad.png'
        source.write_bytes(b'not a PNG')
        with self.assertRaises(pipeline.PipelineError):
            pipeline.render_frame({}, self.output, image_path=source)
        self.assert_no_artifact()


if __name__ == '__main__':
    unittest.main()
