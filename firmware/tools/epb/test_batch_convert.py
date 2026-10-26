from __future__ import annotations

import json
import struct
import tempfile
import unittest
import zipfile
from pathlib import Path

import batch_convert
from epb_tool import DIRECTORY, HEADER, verify


def metadata(package: bytes) -> dict:
    for index in range(HEADER.unpack_from(package)[6]):
        tag, _, offset, length, *_ = DIRECTORY.unpack_from(package, HEADER.size + index * DIRECTORY.size)
        if tag == b'META':
            return json.loads(package[offset:offset + length])
    raise AssertionError('missing metadata')


def make_epub(path: Path) -> None:
    with zipfile.ZipFile(path, 'w') as archive:
        archive.writestr('mimetype', 'application/epub+zip')
        archive.writestr('META-INF/container.xml', '''<?xml version="1.0"?>
<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles><rootfile full-path="OEBPS/content.opf"/></rootfiles>
</container>''')
        archive.writestr('OEBPS/content.opf', '''<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>测试 EPUB</dc:title></metadata>
  <manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/></manifest>
  <spine><itemref idref="one"/></spine>
</package>''')
        archive.writestr('OEBPS/one.xhtml', '''<html><head><style>bad</style></head><body>
<h1>第一章 开始</h1><p>第一段 &amp; 内容。</p><script>bad</script><p>第二段。</p></body></html>''')


def make_pdf(path: Path) -> None:
    stream = b'BT /F1 18 Tf 72 720 Td (PDF chapter text) Tj ET'
    objects = [
        b'<< /Type /Catalog /Pages 2 0 R >>',
        b'<< /Type /Pages /Kids [3 0 R] /Count 1 >>',
        b'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] '
        b'/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>',
        b'<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>',
        b'<< /Length ' + str(len(stream)).encode() + b' >>\nstream\n' + stream + b'\nendstream',
    ]
    document = bytearray(b'%PDF-1.4\n')
    offsets = [0]
    for index, body in enumerate(objects, 1):
        offsets.append(len(document))
        document.extend(f'{index} 0 obj\n'.encode() + body + b'\nendobj\n')
    xref = len(document)
    document.extend(f'xref\n0 {len(objects) + 1}\n'.encode())
    document.extend(b'0000000000 65535 f \n')
    for offset in offsets[1:]:
        document.extend(f'{offset:010d} 00000 n \n'.encode())
    document.extend(
        f'trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n'.encode()
    )
    path.write_bytes(document)


class BatchConvertTests(unittest.TestCase):
    def test_txt_encodings_and_recursive_output(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / 'input' / '子目录' / '书.txt'
            source.parent.mkdir(parents=True)
            source.write_bytes('第一章\r\n中文正文'.encode('gb18030'))
            converted, skipped, failed = batch_convert.convert_directory(root / 'input', root / 'output')
            self.assertEqual((converted, skipped, failed), (1, 0, 0))
            package = (root / 'output' / '子目录' / '书.epb').read_bytes()
            self.assertEqual(verify(package)['text'], '第一章中文正文')
            self.assertEqual(metadata(package)['source_format'], 'txt')

    def test_epub_spine_title_and_markup(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'book.epub'
            output = Path(directory) / 'book.epb'
            make_epub(source)
            batch_convert.convert_one(source, output)
            package = output.read_bytes()
            report = verify(package)
            self.assertEqual(report['text'], '第一章 开始第一段 & 内容。第二段。')
            meta = metadata(package)
            self.assertEqual(meta['title'], '测试 EPUB')
            self.assertEqual(meta['source_format'], 'epub')
            self.assertEqual(len(meta['source_sha256']), 64)

    def test_output_inside_input_is_not_reconverted(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'a.txt').write_text('正文', encoding='utf-8')
            output = root / 'converted'
            first = batch_convert.convert_directory(root, output)
            second = batch_convert.convert_directory(root, output)
            self.assertEqual(first, (1, 0, 0))
            self.assertEqual(second, (1, 0, 0))
            self.assertFalse((output / 'converted' / 'a.epb').exists())

    @unittest.skipUnless(
        batch_convert.find_program('', ['pdftotext'], [Path(r'D:\Program\Git\mingw64\bin\pdftotext.exe')]),
        'pdftotext is not installed',
    )
    def test_pdf_uses_pdftotext(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'book.pdf'
            output = Path(directory) / 'book.epb'
            make_pdf(source)
            batch_convert.convert_one(source, output)
            package = output.read_bytes()
            self.assertEqual(verify(package)['text'], 'PDF chapter text')
            self.assertEqual(metadata(package)['source_format'], 'pdf')


if __name__ == '__main__':
    unittest.main()
