# Qiye (栖页) — Build a 10.3-inch e-paper reader

Qiye turns an ESP32-S3, an ED103TC2 panel and a microSD card into a stand-alone reading terminal. Three physical buttons let you choose a book, turn pages and adjust the type. The interface is primarily in Simplified Chinese. You can read offline, even if you never configure Wi-Fi.

The original use case is a large-print Chinese Bible reader for home study and small groups. The same hardware can hold public-domain books, lecture notes or a local reference collection. A chapter can stay visible on a desk between readings. E-paper retains the last image without continuous refresh, although the controller and radios still consume power while active.

**First milestone:** display a known test pattern, then open a two-page UTF-8 text file and turn a page in both directions. This separates panel and wiring problems from storage, font and book-format problems.

## Choose a build path

| Goal | Start here | What to prove |
| --- | --- | --- |
| Build a working reader | Vendor epdiy V7-style board with the pin map below | Display, microSD and three buttons work together |
| Adapt the firmware | [Board driver](firmware/components/board_seller_v7/) and [panel definition](firmware/components/display_ed103tc2/) | Power sequencing, bus timing and orientation match your hardware |
| Design a compact terminal | [Hardware status](pcb/CURRENT_HARDWARE.md) and [V4 design notes](pcb/ed103tc2_touch_v4/README.md) | Cable routing, electrical continuity, fit and power margins pass on a physical sample |

The **vendor V7** name identifies the development board. **V4** identifies a separate custom PCB revision. The V4 design has passed the documented CAD checks. The panel adapter and enclosure assembly still need physical validation. Start on the development board before ordering a custom board or enclosure.

## 1. Gather the parts

- **Display:** ED103TC2, 10.3 inches, 1872 × 1404 pixels, 16-bit parallel bus. A small SPI e-paper module uses a different interface.
- **Controller:** vendor V7-style ESP32-S3 board with 16 MB flash, 8 MB octal PSRAM, compatible e-paper power circuitry and a matching panel connector or adapter.
- **Input and storage:** three resistor-ladder buttons on one ADC input, a microSD socket and a FAT32 card. Use the board's built-in controls and socket if fitted.
- **Bench equipment:** a suitable supply for your board, a USB data cable, serial access, a multimeter and a flat support for the glass. A battery and case can wait until the bench tests pass.

### Check the wiring before applying power

Disconnect power before moving the panel cable. Confirm pin 1, connector contact faces and the adapter routing from the actual parts. The ESP32 GPIOs carry logic signals. The panel also needs its dedicated power rails. Check VCOM against the label on **your** panel. The vendor driver records the configured VCOM value but cannot adjust the physical voltage in software.

| Vendor board signal | ESP32-S3 GPIOs in signal order |
| --- | --- |
| D0–D7 | 5, 6, 7, 15, 16, 17, 18, 8 |
| D8–D15 | 9, 10, 11, 12, 13, 14, 21, 47 |
| CKH, CKV, STH, LEH, STV | 4, 48, 41, 42, 45 |
| Display power enable | 46 |
| UP, DOWN, SELECT | 19, shared ADC input |
| microSD MISO, MOSI, CLK, CS | 1, 38, 2, 0 |

GPIO0 doubles as a boot strap. The SD chip-select line must be high during normal boot. If you build your own keypad, measure each button and the released state before setting thresholds in [buttons_adc](firmware/components/buttons_adc/Kconfig).

## 2. Prepare the build environment

Install Git and [ESP-IDF](https://dl.espressif.com/dl/esp-idf/) with ESP32-S3 support. The [dependency lock](firmware/dependencies.lock) records **ESP-IDF 5.3.5**. Use its activated terminal for the commands below.

There are two directory levels named *firmware*. The outer directory is the repository. The inner [firmware/](firmware/) directory is the ESP-IDF project. Two external source trees must sit **beside** the inner directory. The build references them by relative path.

| Path from repository root | Required contents | Build reference |
| --- | --- | --- |
| `epdiy/` | epdiy 2.1.3 component source | [Project CMake](firmware/CMakeLists.txt) |
| `diy-esp32s3-epub-reader/externals/freetype-2.14.1/` | FreeType 2.14.1 source including CMakeLists.txt | [Font CMake](firmware/components/font_render/CMakeLists.txt) |

For a fresh checkout in PowerShell, use the following layout. Skip the first two commands if you are already at the repository root. Keep any existing dependency trees intact.

```powershell
git clone https://github.com/iamzjy007/firmware.git
cd firmware
git clone https://github.com/vroland/epdiy.git epdiy
git -C epdiy checkout 42c16127dc5d4bca15e830624f22666ad914575f
git clone --branch VER-2-14-1 --depth 1 https://gitlab.freedesktop.org/freetype/freetype.git diy-esp32s3-epub-reader/externals/freetype-2.14.1

Test-Path ./epdiy/CMakeLists.txt
Test-Path ./diy-esp32s3-epub-reader/externals/freetype-2.14.1/CMakeLists.txt
```

Both checks should print `True`. If you keep dependencies elsewhere, adjust the two CMake paths above. The Windows batch helpers contain machine-specific paths. The commands below use the active ESP-IDF environment.

**Reproducibility note.** The development copy of epdiy has two local changes outside this repository. It permits reselecting the same board after BluFi temporarily releases the display, and it powers down the panel and restarts after a three-second LCD completion timeout. The upstream commit above supplies the baseline. Test display recovery and repeated provisioning separately if you use that checkout.

## 3. Test the panel, then build the reader

Run these commands from the repository root in a fresh checkout. Run `set-target` once. It regenerates configuration, so save any existing custom settings first.

```powershell
cd firmware
idf.py set-target esp32s3
idf.py menuconfig
```

Under **Firmware application mode → What to run after boot**, select the appropriate entry. The two modes produce separate builds.

| Menu entry | Entry point | Use |
| --- | --- | --- |
| ED103TC2 e-paper bring-up stages | [main.c](firmware/main/main.c) | Inspect the panel before debugging books |
| IO19 ADC 3-button scan + serial log | [main_buttons.c](firmware/main/main_buttons.c) | Default full reader, despite the older menu label |

For the first run, choose the bring-up stages. Keep the [project defaults](firmware/sdkconfig.defaults) for flash, octal PSRAM and the [custom partition table](firmware/partitions.csv) on matching hardware. Save and exit. Replace `COM5` with your serial port.

```powershell
idf.py build
idf.py -p COM5 flash monitor
```

Watch for a clear screen, grayscale steps, geometry markers, text, a partial-update progress bar, a checkerboard and a final white screen. The partial test can be disabled. Check that the corners are in the right places, text reads correctly and the checkerboard clears. Exit the monitor with **Ctrl+]**.

Once the panel passes, prepare the card below. Then run `idf.py menuconfig` again, select **IO19 ADC 3-button scan + serial log**, save, rebuild and flash with the same commands. There is no need to change the target again.

## 4. Read your first book

1. Create `books` at the root of the card. Save several pages of UTF-8 text as `books/first.txt`. Include a few Chinese characters if you want to check glyph coverage.
2. Optionally place a licensed TTF or OTF font in `fonts/`. The built-in Chinese font subset is enough to start.
3. With the reader powered off, insert the card. Boot the reader and look for **书籍列表** (book list). The firmware mounts the card at `/fs` internally. Do not create an extra `fs` folder on the card.
4. Select the book, move forward and back, change the type size, return to the list and reopen the book. Check that the text remains legible and the reading position makes sense after reflow.

The scanner looks directly inside `books/` or `Books/` and skips nested directories. Use one folder. Leave free space for indexes and cached text.

| Screen | Tap UP / DOWN | Tap SELECT | Hold SELECT |
| --- | --- | --- | --- |
| Book list | Move the selection | Open book | Open system settings |
| Reading | Previous / next page | Open reading settings | Return to book list |
| Reading settings | Select an option | Decrease the selected value | Return to text |
| System settings | Move the selection | Choose an item | Return to book list |

While reading, hold **UP** to enlarge text or **DOWN** to reduce it. In reading settings, hold **UP** to increase a value. From the book list, hold **UP** to enter the screensaver. The default long-press threshold is 700 ms.

### Choose a format

| Format | Good fit | What to expect |
| --- | --- | --- |
| TXT | First tests, notes and plain chapters | Demand-paged text with adjustable layout |
| EPUB | Reflowable, DRM-free books | Test complex layouts against the original before relying on them |
| EPB | A repeatable text edition with chapter breaks | Validated EPB-TEXT/1.0 RAW blocks, cached text and progress keyed to the package hash |

For a chapter-based collection, convert one book on the computer first. From the **inner** project directory, use Python with an existing `input.txt` file.

```powershell
python tools/epb/epb_tool.py build input.txt output.epb --title "Study notes"
python tools/epb/epb_tool.py verify output.epb
```

Copy the verified file into `books/`. First open can take longer while the reader verifies the package and creates a cache. LZ4 blocks are unsupported. PDF, MOBI and AZW3 require host-side conversion. Scanned pages need OCR. See the [EPB guide](firmware/docs/EPB_SUPPORT.md) for batch processing and tests.

## 5. Transfer books over Wi-Fi (optional)

1. Hold SELECT on the book list. Choose **蓝牙配网** (Bluetooth provisioning) in system settings and start it.
2. Use EspBlufi or the [companion WeChat mini program](epdiy-blufi-uniapp/README.md) on a phone. Match the full `BLUFI_` device name on the screen and provide the Wi-Fi credentials.
3. Once the reader has an IP address, open `http://<reader-ip>/` on the same trusted network. Keep provisioning active during first browser pairing. If the browser reports *pairing closed*, reopen provisioning and reload the page.
4. Upload a small book, exit provisioning and check the book list. The display can pause during provisioning while the radio uses memory normally reserved for display work.

The web interface uses plain HTTP and includes book deletion and firmware update operations. Keep it on a trusted local network. Avoid port forwarding. Use serial flashing for initial bring-up and recovery.

## 6. Move from a bench prototype to an enclosure

Start with the [V4 KiCad board](pcb/ed103tc2_touch_v4/mainboard/ed103tc2-main-v1.kicad_pcb). The filename still contains *v1*. Check the directory and V4.0 silkscreen before matching fabrication files.

1. **Make a full-size mock-up.** Place the glass, board and battery outline on a 1:1 print. Check USB plug clearance, card removal, switch travel and antenna clearance from the actual mounting face.
2. **Check the flex path.** Leave a smooth return path and a pressure-free cavity. Keep the glass bonds, driver area and stiffener clear of screw posts and cover pressure.
3. **Verify the adapter unpowered.** Follow the [V4 extension contract](pcb/ed103tc2_touch_v4/PANEL_EXTENSION_CONTRACT.json). Check all 40 paths from physical panel pin *n* to U6 pin *n* and check adjacent pins for shorts. Connector markings alone cannot establish continuity.
4. **Test the first unit before closing it.** Repeat the panel tests, read from SD and transfer a book. Check voltage drop, temperature and refresh quality under representative loads. Keep serial recovery accessible until the assembled unit passes.

## Troubleshooting

| Symptom | First check |
| --- | --- |
| CMake cannot find epdiy or FreeType | Run both path checks at the repository root. Look for an extra directory introduced during extraction. |
| Serial log shows test stages instead of a book list | Select the IO19 application mode, rebuild and flash. |
| Blank, mirrored or striped image | Power down and verify the adapter and enable pin. Check mirroring for reversed text. For line queue errors, try a lower display bus clock in menuconfig. |
| Won't boot with the card installed | Check GPIO0 at reset and the SD chip-select pull-up. |
| Card mounts but the library is empty | Check the folder depth and extension. Try one UTF-8 TXT file directly under `books/`. |
| Wrong button fires | Compare raw ADC logs with the configured thresholds. Measure one key at a time. |
| Missing characters | Try a font that covers the passage. Compare the same passage in a UTF-8 TXT file. |

## Where to contribute

Follow a page turn through [button sampling](firmware/components/buttons_adc/), [event dispatch](firmware/components/reader_runtime/) and [the reading UI](firmware/components/book_ui/). Format-specific work lives in [TXT](firmware/components/txt_reader/), [EPUB](firmware/components/epub_reader/) and [EPB](firmware/components/epb_reader/). For display experiments, see the [waveform notes](firmware/components/display_ed103tc2/waveforms/README.md).

When reporting an issue, include the board revision, panel label, ESP-IDF and epdiy revisions, application mode, smallest reproducible example and relevant serial output. Remove credentials and pairing tokens. For layout bugs, include the font, size, reading direction and a page photo.

Check individual component and hardware licenses before redistribution. This checkout has no repository-wide license file. Fonts, books and third-party components may have separate terms.

