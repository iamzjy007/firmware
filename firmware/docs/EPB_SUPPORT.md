# EPB-TEXT/1.0 support

## Implemented firmware path

- `.epb` is accepted by SD scanning, upload, remote download, deletion, and the book list.
- `epb_reader` validates the 128-byte header, package SHA-256, header and section CRC32 values,
  section ranges, required tables, RAW block continuity, UTF-8 scalar counts, paragraph records,
  and chapter coverage before exposing text to the UI.
- Valid packages are materialized to `/fs/.epdiy/epb/<package_sha256>.txt`. Paragraphs are separated
  without modifying the immutable EPB package, and chapter boundaries use an internal form-feed marker
  so every chapter starts on a new page.
- First open validates section CRCs and the package SHA-256 in one sequential pass, then writes a small
  validation marker beside the text cache. Later opens reuse the cache when the source path, size,
  modification time, package hash, and expected cache size still match. Replacing or modifying the EPB
  invalidates the marker and automatically performs full validation again.
- Rendering, forward/backward pagination, font measurement, page refresh, layout settings, and page
  table generation reuse the existing demand-paged TXT engine.
- Reading settings and position use the complete `package_sha256` as their key. Replacing an EPB with a
  different package under the same filename therefore cannot restore an offset from the old package.

The current device capability is `EPB-TEXT/1.0` with RAW blocks (`required_features == 0`). LZ4 packages
are rejected with an explicit error. This follows the protocol recommendation to stabilize RAW first.
Paragraph kinds are preserved structurally by validation; V1 renders them through the common text style.
Chapter page breaks are enforced, while richer heading/quote typography can be added later without
changing the package format.

## Converter and host tests

For local batch conversion, edit only `INPUT_DIR` and `OUTPUT_DIR` near the top of
`tools/epb/batch_convert.py`, then run:

```powershell
python tools/epb/batch_convert.py
```

The script recursively scans the input directory, preserves relative subdirectories, converts each
supported source to `.epb`, verifies the finished package, and writes it atomically into the output
directory. TXT (UTF-8/GB18030/UTF-16), EPUB, HTML, and HTM use built-in Python code. PDF conversion
automatically finds Poppler `pdftotext`; MOBI and AZW3 conversion automatically finds Calibre
`ebook-convert`. If either command is outside `PATH`, set `PDFTOTEXT` or `EBOOK_CONVERT` in the same
configuration block. A failed or DRM-protected book is reported without stopping other conversions.

Run all converter and reader host tests:

```powershell
cd tools/epb
python -m unittest -v test_epb_integration.py test_batch_convert.py
```

Build and verify a RAW EPB:

```powershell
python tools/epb/epb_tool.py build input.txt output.epb --title "Book title"
python tools/epb/epb_tool.py verify output.epb
```

Run host integration tests:

```powershell
cd tools/epb
python -m unittest -v test_epb_integration.py
```

The tests cover deterministic package opening, content reconstruction, corruption rejection, chapter
page boundaries, forward/backward page boundaries, and reflow after a layout change.

Run the unattended device test after flashing:

```powershell
python tools/epb/test_epb_hardware.py --port COM3 --ip 192.168.1.99 --token <device-token>
```

It creates a unique three-chapter package, enters provisioning, uploads it, resets the reader, locates
the generated book in the list, opens it, turns forward twice and backward once, increases the font,
and jumps to chapter two. Serial page offsets, layout IDs, and font sizes are asserted automatically.

## Mini-store architecture

The mini program should eventually consume a catalog API rather than attempt source-format parsing on
the phone or reader. A dedicated conversion service owns these stages:

1. Accept TXT, EPUB, MOBI, AZW3, and text-based PDF uploads under resource and security limits.
2. Extract reading order, normalize text according to a versioned policy, and emit warnings for omitted
   images, flattened tables, OCR requirements, DRM, or unsupported content.
3. Compile and verify one immutable EPB-TEXT/1.0 RAW package; calculate both package and transfer hashes.
4. Publish catalog metadata, cover thumbnails, package size, hash, and a time-limited EPB download URL.
5. Let the mini program send that URL and `.epb` filename to the existing `/api/fetch_url` endpoint.
6. Let the reader verify the package before it becomes readable; conversion failures must never be
   disguised by renaming the original source file to `.epb`.

Scanned PDFs require an explicit OCR pipeline and quality warning. DRM-protected MOBI/AZW3/EPUB files
must be rejected rather than bypassed. Images and fixed-layout PDF pages need a future EPB version or a
separate image-page profile; they are not silently treated as EPB-TEXT text.
