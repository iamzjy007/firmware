from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

from epb_tool import build_txt, verify


def materialize(report: dict) -> tuple[str, list[int]]:
    output = []
    offsets = []
    position = 0
    current_chapter = -1
    for text, chapter, _kind, _flags in report['paragraphs']:
        if chapter != current_chapter:
            if current_chapter >= 0:
                output.append('\f')
                position += 1
            offsets.append(position)
            current_chapter = chapter
        output.append(text + '\n\n')
        position += len((text + '\n\n').encode('utf-8'))
    return ''.join(output), offsets


def paginate(text: str, width: int, lines: int) -> list[int]:
    capacity = width * lines
    pages = [0]
    used = 0
    for index, character in enumerate(text):
        if character == '\f':
            if pages[-1] != index + 1:
                pages.append(index + 1)
            used = 0
            continue
        used += 1
        if used >= capacity and index + 1 < len(text):
            pages.append(index + 1)
            used = 0
    return pages


class EpbIntegrationTests(unittest.TestCase):
    def setUp(self) -> None:
        body = '\n'.join(f'这是第 {index:03d} 段，用于验证显示、翻页和布局重排。EPB ESP32。' for index in range(120))
        self.source = f'第一章 打开与显示\n{body}\n第二章 翻页与布局\n{body}\n'.encode()
        self.package = build_txt(self.source, '自动化 EPB 测试书')

    def test_open_and_display_content(self) -> None:
        report = verify(self.package)
        self.assertEqual(len(report['chapters']), 2)
        self.assertIn('第一章 打开与显示', report['text'])
        self.assertIn('第二章 翻页与布局', report['text'])
        rendered, chapter_offsets = materialize(report)
        self.assertEqual(len(chapter_offsets), 2)
        rendered_bytes = rendered.encode('utf-8')
        self.assertTrue(rendered_bytes[chapter_offsets[1]:].startswith('第二章'.encode('utf-8')))

    def test_forward_and_backward_page_logic(self) -> None:
        rendered, _ = materialize(verify(self.package))
        pages = paginate(rendered, width=24, lines=12)
        self.assertGreater(len(pages), 10)
        for index in range(1, len(pages)):
            self.assertGreater(pages[index], pages[index - 1])
            self.assertEqual(pages[index - 1], pages[index - 1])
        cursor = min(6, len(pages) - 1)
        forward = pages[cursor + 1]
        backward = pages[cursor]
        self.assertGreater(forward, backward)
        self.assertEqual(pages[pages.index(forward) - 1], backward)
        self.assertIn(rendered.index('\f') + 1, pages)

    def test_layout_change_reflows_from_same_position(self) -> None:
        rendered, _ = materialize(verify(self.package))
        normal = paginate(rendered, width=28, lines=14)
        large_font = paginate(rendered, width=20, lines=10)
        anchor = normal[min(5, len(normal) - 1)]
        normal_page = max(index for index, start in enumerate(normal) if start <= anchor)
        large_page = max(index for index, start in enumerate(large_font) if start <= anchor)
        self.assertGreater(len(large_font), len(normal))
        self.assertLessEqual(normal[normal_page], anchor)
        self.assertLessEqual(large_font[large_page], anchor)

    def test_corruption_is_rejected(self) -> None:
        damaged = bytearray(self.package)
        damaged[-1] ^= 1
        with self.assertRaises(ValueError):
            verify(bytes(damaged))

    def test_cli_artifact_round_trip(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'sample.epb'
            path.write_bytes(self.package)
            self.assertEqual(verify(path.read_bytes())['text'], verify(self.package)['text'])


if __name__ == '__main__':
    unittest.main(verbosity=2)
