#!/usr/bin/env python3
from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import zlib
from pathlib import Path

HEADER = struct.Struct('<8sHHHHIIQQQ16s32sIIQQ8s')
DIRECTORY = struct.Struct('<4sIQQIIII')
CHAPTER = struct.Struct('<IIIIQQ')
PARAGRAPH = struct.Struct('<QQIIIHH')
BLOCK = struct.Struct('<QQQIIIIHHI')
MAGIC = b'EPBTXT1\0'
HEADING = re.compile(r'^(?:第.{1,20}[章节卷部篇]|chapter\s+\d+|#{1,6}\s*)', re.I)


def crc(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def align8(value: int) -> int:
    return (value + 7) & ~7


def split_blocks(text: str, limit: int = 32768) -> list[bytes]:
    blocks: list[bytes] = []
    current = bytearray()
    for character in text:
        encoded = character.encode('utf-8')
        if current and len(current) + len(encoded) > limit:
            blocks.append(bytes(current))
            current.clear()
        current.extend(encoded)
    if current:
        blocks.append(bytes(current))
    return blocks


def source_paragraphs(text: str) -> tuple[list[dict], list[dict]]:
    paragraphs: list[dict] = []
    chapters: list[dict] = []
    for line in text.replace('\r\n', '\n').replace('\r', '\n').split('\n'):
        value = line.strip()
        if not value:
            continue
        heading = bool(HEADING.match(value))
        if heading or not chapters:
            chapters.append({'first': len(paragraphs), 'title': len(paragraphs)})
        paragraphs.append({'text': value, 'chapter': len(chapters) - 1, 'kind': 1 if heading else 0})
    if not paragraphs:
        raise ValueError('source contains no text')
    for index, chapter in enumerate(chapters):
        end = chapters[index + 1]['first'] if index + 1 < len(chapters) else len(paragraphs)
        chapter['count'] = end - chapter['first']
    return paragraphs, chapters


def build_txt(
    source: bytes,
    title: str = 'EPB 测试书',
    *,
    source_format: str = 'txt',
    source_sha256: str | None = None,
    warnings: list[str] | None = None,
) -> bytes:
    text = source.decode('utf-8-sig')
    if '\x00' in text or '\ufeff' in text:
        raise ValueError('forbidden text character')
    paragraphs, chapters = source_paragraphs(text)
    logical = ''.join(item['text'] for item in paragraphs)
    logical_bytes = logical.encode('utf-8')

    para_rows = []
    byte_start = 0
    scalar_start = 0
    for item in paragraphs:
        encoded = item['text'].encode('utf-8')
        scalars = len(item['text'])
        para_rows.append(PARAGRAPH.pack(
            byte_start, scalar_start, len(encoded), scalars, item['chapter'], item['kind'],
            1 if item['kind'] == 1 else 0,
        ))
        byte_start += len(encoded)
        scalar_start += scalars

    chapter_rows = []
    for chapter in chapters:
        first = chapter['first']
        count = chapter['count']
        first_scalar = sum(len(item['text']) for item in paragraphs[:first])
        scalar_count = sum(len(item['text']) for item in paragraphs[first:first + count])
        chapter_rows.append(CHAPTER.pack(first, count, chapter['title'], 0, first_scalar, scalar_count))

    block_rows = []
    payload = bytearray()
    logical_byte = 0
    logical_scalar = 0
    for block in split_blocks(logical):
        decoded = block.decode('utf-8')
        block_rows.append(BLOCK.pack(
            logical_byte, logical_scalar, len(payload), len(block), len(block), len(decoded),
            crc(block), 0, 0, 0,
        ))
        payload.extend(block)
        logical_byte += len(block)
        logical_scalar += len(decoded)

    metadata_record = {
        'title': title,
        'source_format': source_format,
        'text_profile': 'UTF8-PRESERVE-1',
        'compiler': 'firmware/tools/epb_tool.py',
    }
    if source_sha256:
        metadata_record['source_sha256'] = source_sha256
    if warnings:
        metadata_record['warnings'] = warnings
    metadata = json.dumps(metadata_record, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
    sections = [
        (b'META', metadata, 1, 0),
        (b'CHAP', b''.join(chapter_rows), len(chapter_rows), CHAPTER.size),
        (b'PARA', b''.join(para_rows), len(para_rows), PARAGRAPH.size),
        (b'BTBL', b''.join(block_rows), len(block_rows), BLOCK.size),
        (b'TDAT', bytes(payload), len(block_rows), 0),
    ]

    directory_size = len(sections) * DIRECTORY.size
    cursor = align8(HEADER.size + directory_size)
    entries = []
    body = bytearray(cursor - HEADER.size)
    for tag, content, count, entry_size in sections:
        padding = align8(HEADER.size + len(body)) - (HEADER.size + len(body))
        body.extend(b'\0' * padding)
        offset = HEADER.size + len(body)
        body.extend(content)
        entries.append((tag, 1, offset, len(content), count, entry_size, crc(content), 0))
    directory = b''.join(DIRECTORY.pack(*entry) for entry in entries)
    body[:len(directory)] = directory

    package_sha = hashlib.sha256(body).digest()
    book_id = hashlib.sha256(b'EPB-SOURCE-ID-v1\0' + source).digest()[:16]
    header = bytearray(HEADER.pack(
        MAGIC, 1, 0, HEADER.size, DIRECTORY.size, 0, len(sections), HEADER.size + len(body),
        HEADER.size, directory_size, book_id, package_sha, 0, 1, len(logical_bytes),
        len(logical), b'\0' * 8,
    ))
    struct.pack_into('<I', header, 96, crc(header))
    return bytes(header) + bytes(body)


def verify(data: bytes) -> dict:
    if len(data) < HEADER.size:
        raise ValueError('truncated header')
    fields = HEADER.unpack_from(data)
    if fields[0] != MAGIC or fields[1:5] != (1, 0, HEADER.size, DIRECTORY.size):
        raise ValueError('bad header')
    if fields[6] != 5 or fields[7] != len(data) or fields[8] != HEADER.size:
        raise ValueError('bad sizes')
    header = bytearray(data[:HEADER.size])
    expected_header_crc = struct.unpack_from('<I', header, 96)[0]
    header[96:100] = b'\0' * 4
    if crc(header) != expected_header_crc:
        raise ValueError('header CRC')
    if hashlib.sha256(data[HEADER.size:]).digest() != fields[11]:
        raise ValueError('package SHA')
    sections = {}
    previous_end = HEADER.size + fields[9]
    for index in range(fields[6]):
        row = DIRECTORY.unpack_from(data, HEADER.size + index * DIRECTORY.size)
        tag, flags, offset, length, count, item_size, checksum, reserved = row
        if flags != 1 or reserved or offset % 8 or offset < previous_end or offset + length > len(data):
            raise ValueError('section range')
        content = data[offset:offset + length]
        if crc(content) != checksum or (item_size and length != count * item_size):
            raise ValueError('section CRC/size')
        sections[tag] = (content, count, item_size)
        previous_end = offset + length
    if previous_end != len(data) or set(sections) != {b'META', b'CHAP', b'PARA', b'BTBL', b'TDAT'}:
        raise ValueError('section coverage')
    logical = bytearray()
    tdat = sections[b'TDAT'][0]
    expected_byte = expected_scalar = expected_data = 0
    for row in struct.iter_unpack(BLOCK.format, sections[b'BTBL'][0]):
        byte_start, scalar_start, data_offset, packed, raw, scalars, checksum, codec, flags, reserved = row
        if (byte_start, scalar_start, data_offset) != (expected_byte, expected_scalar, expected_data):
            raise ValueError('block continuity')
        block = tdat[data_offset:data_offset + packed]
        decoded = block.decode('utf-8')
        if codec or flags or reserved or packed != raw or crc(block) != checksum or len(decoded) != scalars:
            raise ValueError('block content')
        logical.extend(block)
        expected_byte += raw
        expected_scalar += scalars
        expected_data += packed
    paragraphs = []
    expected_byte = expected_scalar = 0
    for row in struct.iter_unpack(PARAGRAPH.format, sections[b'PARA'][0]):
        byte_start, scalar_start, byte_length, scalar_length, chapter, kind, flags = row
        piece = bytes(logical[byte_start:byte_start + byte_length]).decode('utf-8')
        if byte_start != expected_byte or scalar_start != expected_scalar or len(piece) != scalar_length:
            raise ValueError('paragraph continuity')
        if chapter >= sections[b'CHAP'][1] or kind > 4 or flags & ~7:
            raise ValueError('paragraph fields')
        paragraphs.append((piece, chapter, kind, flags))
        expected_byte += byte_length
        expected_scalar += scalar_length
    if expected_byte != fields[14] or expected_scalar != fields[15]:
        raise ValueError('text totals')
    chapters = list(struct.iter_unpack(CHAPTER.format, sections[b'CHAP'][0]))
    next_paragraph = next_scalar = 0
    for first, count, title, flags, first_scalar, scalar_count in chapters:
        if first != next_paragraph or first_scalar != next_scalar or not count or flags:
            raise ValueError('chapter continuity')
        if title != 0xFFFFFFFF and not (first <= title < first + count):
            raise ValueError('chapter title')
        next_paragraph += count
        next_scalar += scalar_count
    if next_paragraph != len(paragraphs) or next_scalar != fields[15]:
        raise ValueError('chapter coverage')
    return {'chapters': chapters, 'paragraphs': paragraphs, 'text': bytes(logical).decode('utf-8')}


def main() -> None:
    parser = argparse.ArgumentParser(description='EPB-TEXT/1.0 RAW compiler and verifier')
    sub = parser.add_subparsers(dest='command', required=True)
    build = sub.add_parser('build')
    build.add_argument('source', type=Path)
    build.add_argument('output', type=Path)
    build.add_argument('--title', default='EPB 电子书')
    check = sub.add_parser('verify')
    check.add_argument('input', type=Path)
    args = parser.parse_args()
    if args.command == 'build':
        result = build_txt(args.source.read_bytes(), args.title)
        args.output.write_bytes(result)
        print(f'OK: {args.output} {len(result)} bytes')
    else:
        report = verify(args.input.read_bytes())
        print(f"OK: chapters={len(report['chapters'])} paragraphs={len(report['paragraphs'])}")


if __name__ == '__main__':
    main()
