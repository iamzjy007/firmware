# Refactor progress

## 2026-10-17 — baseline and first safe slices

Baseline:

- Git baseline commit: `483c7c6`
- Git tag: `refactor-baseline-20261017`
- ESP-IDF: 5.3.5
- Target: ESP32-S3 N16R8
- Baseline application image: `0x3e9690` bytes
- Baseline app partition: `0x600000` bytes, approximately 35% free

Implemented:

1. Fixed the reproducible-build Wi-Fi constraint by pinning
   `CONFIG_ESP_WIFI_RX_BA_WIN=6` with six static and dynamic RX buffers.
2. Added the bounded `reader_runtime` semantic command queue.
3. Kept the long-lived reader task as the sole UI owner.
4. Routed physical buttons and serial key injection through the command queue.
5. Added owner checks to mutable public `book_ui` entry points.
6. Added queue counters for accepted, dropped, dispatched, and peak depth.
7. Added `storage_txn` for same-directory temporary write, sync, backup,
   publication, rollback, and interrupted-publication recovery.
8. Migrated reader configuration, HTTP upload, and URL download away from
   direct final-path overwrite.
9. Rejected truncated multipart uploads instead of publishing partial files.
10. Changed the normal build script to reuse `sdkconfig`; the explicit rebuild
    script remains responsible for full clean and target regeneration.
11. Added a reusable single-slot job controller with `id + generation`,
    queued/running/cancelling/terminal states, deadlines, progress, and errors.
12. Migrated TXT TOC/page indexing to the common job lifecycle. Closing a
    document now cancels and confirms terminal state before releasing buffers.

Verification:

- Full ESP-IDF build passed after the configuration correction.
- UI-owner slice build passed; image size: `0x3e9c40` bytes.
- Storage-transaction slice build passed; final image size: `0x3ea4c0` bytes.
- TXT job-lifecycle slice build passed; image size: `0x3eab30` bytes.
- `git diff --check` passed before the storage slice build.

Still requires hardware verification:

- Physical and serial key behavior on the device.
- TXT and EPUB open/page/settings regression.
- Upload interruption and SD-card removal at each commit phase.
- Boot-time `.tmp/.bak` recovery on FAT.
- Heap, stack, and command-queue peak measurements.

Next slices:

1. Run the UI-owner, TXT cancellation, and storage-interruption checks on real
   hardware before applying the lifecycle to the EPUB page-count worker.
2. Migrate EPUB page counting to the common job lifecycle after that gate.
3. Add storage recovery scanning and cache quota enforcement.

## 2026-10-17 - six migration slices completed

Implemented:

1. Migrated EPUB background page counting to the shared cancellable job
   lifecycle, including generation checks, terminal-state waits, and pending
   request restart.
2. Added boot recovery for interrupted `.tmp`/`.bak` publications and a
   delayed 32 MiB cache quota for `/fs/.epdiy`, so maintenance does not block
   the initial book list.
3. Replaced the prebuilt FreeType archive with a source build from the local
   FreeType 2.14.1 tree. The normal reading font remains FreeType/Microsoft
   YaHei, with the bitmap font retained only as the low-memory fallback.
4. Added dual 6 MiB OTA slots, rollback-enabled bootloader configuration, an
   authenticated streaming OTA endpoint, and post-UI health confirmation.
5. Added a persistent random device token. Upload, delete, remote fetch, and
   OTA writes require `X-Device-Token`; the token is disclosed only while the
   physical BluFi pairing screen is active. The mini program stores and reuses
   this token.
6. Added dynamic frequency scaling and radio suspension while the screen saver
   is active. Deep sleep with ADC-ladder wake remains deferred because it needs
   board-specific wake validation and cannot be safely simulated unattended.

Automated and hardware verification:

- ESP-IDF build passed; application size is `0x3fc5c0`, leaving 34% in each
  OTA slot.
- Full serial flash passed on the ESP32-S3 N16R8 target.
- Cold boot mounted the SD card, completed transaction recovery, and loaded
  the source-built FreeType font without a panic.
- Authentication checks returned 403 for closed pairing and 401 for protected
  writes without a token; the generated token persisted in NVS.
- A 4,179,824-byte firmware image streamed over HTTP into `ota_1`, returned
  HTTP 200, booted from offset `0x620000`, restored Wi-Fi, and stayed on
  `ota_1` after another hardware reset (health confirmation verified).
- HBuilderX exported the WeChat mini program successfully to
  `unpackage/dist/build/mp-weixin`.
- The mini program clears stale IP state on every BLE device connection,
  limits the scan overlay to one second, consumes BluFi scan-list callbacks,
  and sends the stored device token for remote book requests.

## 2026-10-17 - display and mini-program regression correction

- Restored a fixed 240 MHz CPU frequency. Dynamic scaling to 40 MHz was not
  safe for this board's EPD timing because the display driver does not hold a
  power-management frequency lock during waveform output.
- Restored the EPD-safe fixed 240 MHz clock and retained optimized FreeType
  rendering. Menu arrow movement remains a small DU area update.
- Prevented the Wi-Fi startup task from purging the FreeType glyph cache while
  the UI owner may still be drawing the initial list.
- Built the source FreeType target with optimization enabled.
- Removed the mini-program index-page shortcut that probed a cached IP and
  redirected to the book list before a current BLE connection.
- Hardware timing after the correction: initial list ready at approximately
  8.1 seconds after reset; eight alternating list movements completed without
  dropped commands or reset, averaging approximately 0.44 seconds each.

## 2026-10-17 - startup waveform and radio policy

- Replaced the default three-cycle `epd_clear()` with one black-to-white clear
  cycle, followed by the monochrome DU book-list update. This removes the
  additional GC16 stripe phase requested during visual hardware review.
- Removed automatic Wi-Fi startup from cold boot. Saved credentials remain in
  NVS, but Wi-Fi is initialized and connection is attempted only after the
  user enters the BluFi provisioning screen (or explicitly enables Wi-Fi).
- Hardware verification: the list became ready at 4.36 seconds, HTTP was not
  reachable before provisioning, entering provisioning connected saved SSID
  `Zjy`, obtained an IP, and started HTTP at 19.21 seconds uptime.

## 2026-10-17 - remote book download throughput

- Raised the deliberately constrained Wi-Fi receive buffers to a balanced
  configuration: 8 static RX buffers, 12 dynamic RX buffers, and an 8-frame
  block-ack window. TCP send/receive windows increased from 5,760 to 11,520
  bytes.
- Increased the remote HTTP receive buffer from 4 KiB to 16 KiB and aggregate
  SD writes into 32 KiB PSRAM blocks. Wi-Fi modem sleep is disabled only while
  a remote book transfer is active and restored afterward.
- Prevented delayed storage maintenance from deleting the `.tmp` file of an
  active transaction. This was reproducible when a download crossed the
  30-second post-boot maintenance point.
- The fetch response now reports device-side elapsed time and throughput; the
  mini program includes both values in its download log.
- Hardware benchmark for the same 960,859-byte EPUB improved from 15.42
  seconds to 10.53 and 10.33 seconds in two consecutive runs (about 32% to
  33% faster), with both files committed successfully.

## 2026-10-17 - EPB-TEXT/1.0 RAW reader

- Added strict EPB RAW validation and package-hash-isolated text caches without
  changing the existing TXT or EPUB readers.
- Added `.epb` to SD, HTTP upload/download, deletion, and book-list dispatch.
- Reused the demand-paged TXT renderer for display, forward/backward paging,
  layout reflow, chapter navigation, and background page counting. Chapter
  boundaries always begin on a new page.
- Bound EPB reading state to the complete package SHA-256 so a replaced package
  with the same filename cannot inherit an invalid old offset.
- Added a TXT-to-EPB RAW compiler/verifier, five host integration tests, and an
  unattended serial/HTTP hardware test.
- Final hardware test passed package validation, opening, display, two forward
  turns, one backward turn to the exact prior boundary, font reflow from the
  same anchor, and chapter-two navigation. Application size is `0x3fead0`,
  leaving 33% in each OTA slot.
