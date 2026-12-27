# LiwareElectron Gen1 Standard · Firmware Documentation

[**中文**](README.md) | [English](README.en.md)

> A 2.9-inch sheet of e-paper and a pocket-sized firmware that reads, plays music, and tells you the weather.

[Project page](https://electron.liware.top/) · [Feature demo](https://www.bilibili.com/video/BV1DMypz3ENe/) · [Project teaser](https://www.bilibili.com/video/BV1TxtW6DE29/) · [GPL-3.0 License](LICENSE)

![LiwareElectron Gen1 Standard — front view](https://image.lceda.cn/pullimage/w9omiQVF8vONLFmc6mK9wuYA755nXR4f5H2XKHXO.jpeg)

## Before We Begin

As a busy high-school sophomore, the last thing I need is a so-called “free period.” During art class the teacher speaks so softly that half the room cannot hear a word, while sleeping or reading a paper novel is an easy way to get caught and lose class points. So I built a very discreet e-ink reader for slacking off in peace. It doubles as a tiny desk clock, and I kept adding features whenever an idea struck. What started as a simple page-turner picked up music, weather, an image gallery, vocabulary cards, and more. Half a year of tinkering and debugging later, **LiwareElectron Gen1 Standard** was born.

There are two PCB revisions in the project. **V1.3**, called **Lite**, is the lower-cost main model shown here, with a BOM cost of roughly RMB 40–50. **V2.1**, called **Standard**, is a **pre-research** revision that integrates the card reader directly into the device so I stop losing card readers. V2.1 is basically working in testing, but it still needs continuous validation.

> [!IMPORTANT]
> **The open-source firmware currently targets V1.3 (Lite) as its primary, fully supported hardware. V2.1 (Standard) is a pre-research direction without complete firmware support yet; please do not treat it as a ready-to-use target for this release.**
>
> The software project and firmware environment retain the `Gen1 Standard` name. **V1.3 / V2.1 are hardware revision numbers.** The firmware version is defined separately by `FW_VERSION` in [`src/main.cpp`](src/main.cpp); the two numbering schemes are independent.

Hardware prototyping also received supplies and support from the JLC Spark Program (嘉立创星火计划). If you are building your own hardware, keep an eye out for the next round of the program.

Everything outside software—schematics, PCBs, BOM, enclosure, recommended parts, and soldering notes—belongs to the hardware documentation. This repository keeps things focused: **the buildable main firmware, its bundled libraries, and the software documentation you are reading.**

## Overview

**LiwareElectron** is a handheld-terminal firmware built around an ESP32 and a 2.9-inch monochrome e-paper display. It is more than a page-turning e-book reader: it is a complete little system designed around slow refreshing displays and low power.

- When you want to read quietly, it offers a library with a table of contents, bookmarks, switchable fonts, and careful typography.
- When you want music, it reads lossless audio from microSD, streams it to Bluetooth headphones, and shows lyrics and album art.
- When you want a change of pace, it displays pictures, becomes a desk weather clock, or helps you study vocabulary cards.
- When you want to tinker, it runs Lua scripts, accepts files over the local network, supports OTA updates, and works with Bluetooth page-turners.

The home screen combines a clock-and-weather card with shortcuts to Library, Gallery, Weather, Apps, Words, Music, and Settings—all on a 296×128 canvas. The screen is tiny; the firmware’s ambitions are not.

## Features

### 📚 Library and Reading

- Reads `.txt`, `.md`, and `.csv` books from `/Novels`; automatically detects UTF-8 or GBK (ANSI) text.
- Two library layouts—list and card—and recent-reading ordering.
- Table of contents, chapters, bookmarks, page-number jump, quick page jumps, and automatic reading-progress restoration after exit or sleep.
- Built-in pagination indexes and a page cache keep long books from being re-parsed on every turn.
- Three font sizes (12 / 14 / 16 px) and selectable fonts, plus per-book reading timeout, display power-off, and refresh-frequency settings.
- A smart fallback font stack and text renderer for mixed **Chinese, Japanese, Korean, Latin, and Emoji** content.
- Lightweight Markdown-aware typesetting: headings, bold text, superscripts and subscripts (`^{}`, `_{}`, `<sup>`, `<sub>`), chemical-formula notation including `⇌`, and improved English word wrapping and line breaking.

### 🖼️ Gallery and E-Paper Rendering

- Scans and displays JPEG, PNG, and BMP images in `/Picture`.
- Several e-paper rendering modes: black-and-white dithering, 4-level, 8-level, and 16-level grayscale (temporal grayscale), selectable in Gallery settings.
- Image viewing supports rotation and a clean full refresh; render contrast, forced-white refresh, and “set as sleep cover” are available in Gallery settings.
- The UI distinguishes partial refreshes from full refreshes and schedules full refreshes after a number of consecutive partial updates to balance speed against ghosting.

| Now Playing | Lyrics |
| --- | --- |
| ![Now Playing screen](https://image.lceda.cn/pullimage/23N4LpaumsAGs2Ly0VGovKCaCNgSrNcuAH1H5I0O.jpeg) | ![Lyrics screen](https://image.lceda.cn/pullimage/kTZ9rUh8nn10iFu51QC62bBA89kKLj1KRDGWqhkp.jpeg) |

### 🎧 Bluetooth Audio and Lyrics

- Reads MP3, WAV, and FLAC from `/Music`, including nested folders and metadata such as album, artist, and embedded artwork.
- Streams audio to Bluetooth headphones over **Classic Bluetooth A2DP** and handles headset controls via **AVRCP**.
- Supports 16-bit and 24-bit sources at sample rates up to 96 kHz; higher sample rates are downsampled by integer factors before output, while files exceeding 24-bit or 96 kHz are flagged and skipped.
- Automatically matches a same-name `.lrc` lyric file, with paged lyrics synchronized to playback. Embedded album art is extracted and shown on the Now Playing screen.
- Playback settings include volume (21 steps), repeat/shuffle mode, Now Playing theme, cover-art grayscale mode, **left/right channel merging**, and lyric display.
- On hardware-tested **MOONDROP MIRAGE / ENDLESS SUMMER / PUDDINGS** models, the firmware also speaks **GAIA over SPP** for left/right earbud battery levels, noise-cancellation modes, gain, and indicator LEDs. Support for other models depends on each vendor’s private protocol and is not guaranteed without hardware validation.

### ⏰ Time, Weather, and Sleep

- A DS1302 real-time clock keeps time while offline. After joining Wi‑Fi, NTP synchronizes the clock and writes it back to the RTC; clock-drift calibration is also supported.
- The home screen includes a weather-and-clock widget with current conditions and multi-day forecasts. It supports QWeather (和风天气) and Seniverse (心知天气); you supply your own API key, which is stored in the device’s NVS and is never bundled with the source.
- QWeather also provides an hourly forecast view.
- Configurable auto-sleep and deep sleep, with clock, calendar, or image screensavers. A night power-saving window defaults to 23:00–06:00.
- Low-battery protection puts the device into a protective sleep and allows it to wake again when charging is detected.

### 📖 Vocabulary Cards

- Reads `.liwarewords` v3 wordbooks placed in `/Words`.
- Study, reveal-the-meaning, dictation, and “weak word” modes save learning progress automatically.
- Sort by file order, alphabetical order, or shuffle; under alphabetical sorting, jump quickly by first letter.

### 🧰 Apps and Extensibility

- **MoonDrop Link**: connect to MOONDROP earbuds from Apps, check battery levels, and adjust noise cancellation, gain, and indicator LEDs.
- **Lua scripts**: an embedded Lua 5.4.6 interpreter runs `.lua` scripts from `/scripts`. Scripts can draw directly on the e-paper display and respond to user input.
- **Firmware Update (OTA)**: checks for a newer release while online, shows release notes, downloads the image, and optionally verifies it with SHA-256 alongside the ESP32 image validation.
- **AirTransfer**: long-press `Reload` on the Settings screen, open the device’s IP address from a phone or computer on the same LAN, and upload or manage files in a browser. Files go to SD when present; otherwise, SPIFFS provides temporary storage and is synchronized to SD when a card is inserted.
- **Bluetooth page-turners**: supports BLE HID page-turners/remotes for page turns, volume, track selection, and sleep, with automatic reconnection.
- **Wi‑Fi provisioning**: long-press the Wi‑Fi icon on the home screen to enter provisioning mode, join the device’s hotspot, then scan for networks and enter credentials from the web page. Multiple saved networks are supported and tried automatically. The hotspot SSID is `LiwareElectron Gen1`; its default password is defined by `AP_PASS` in [`src/main.cpp`](src/main.cpp).

## Design Notes

E-paper is not a high-frame-rate display, and an ESP32’s RAM and radio resources are tight. The firmware is therefore built around a few simple rules: **offline first, refresh only what changed, and keep large buffers in PSRAM.**

- **Offline first.** Books, music, images, wordbooks, and scripts live on microSD. Most features work without an account or cloud service. Settings, volume, Wi‑Fi credentials, and calibration values are persisted in NVS so they survive a reboot or deep-sleep wake-up.
- **Typesetting for e-paper.** The UI chooses between partial, full, and grayscale refreshes for the task at hand. Grayscale rendering uses dedicated 4-, 8-, and 16-level pipelines rather than reducing color images to a simple one-bit threshold.
- **Careful memory budgeting.** Large page caches, audio ring buffers, and image or cover decoding buffers go to external PSRAM first. Bluetooth stacks and the small staging buffer used for flash writes remain in internal RAM.
- **Slow work runs alongside the UI.** Reading indexes, audio decoding, SD prefetch, touch sampling, background update checks, and network work are split into tasks or state machines so one expensive operation does not stall the whole interface.
- **Room to play.** The same building blocks power the built-in apps and remain accessible through Lua, the scripts folder, and browser uploads.

For the big picture, take a look at the [function block diagram](https://electron.liware.top/software/frame/index.html).

## Specifications

| Item | Details |
| --- | --- |
| MCU | ESP32-D0WDQ6-V3, dual-core, 240 MHz |
| Flash | 16 MB (W25Q128JVPIQ) |
| PSRAM | 8 MB ESP-PSRAM64H, Quad SPI (about 4 MB is addressable) |
| Baseline display | 2.9-inch monochrome e-paper, 296×128; V1.3 Lite uses the short-flex WFS0290CF19 (UC8151D / T5D timing) |
| Pre-research display support | The source includes a GDEY029T94 (SSD1680) driver and a 4-level grayscale extension. This is pre-research code: 8/16-level modes are not implemented, and stability must be validated on real hardware. |
| Real-time clock | DS1302 three-wire RTC on V1.3; the PCF8563TS platform used by V2.1 is not fully supported yet |
| External storage | microSD over 1-bit SDIO; some features fall back to SPIFFS when no card is present |
| Input | Three capacitive touch keys: UP / DN / MID; optional BLE page-turner |
| Radios | Wi‑Fi, Bluetooth Classic (A2DP / AVRCP / SPP), BLE HID |
| Audio | MP3, WAV (16/24-bit PCM), FLAC, LRC lyrics; up to 24-bit / 96 kHz, over-spec files are skipped |
| Toolchain | PlatformIO with `espressif32` 7.0.1 and Arduino-ESP32 2.0.17 (verified combination), C/C++, `-O2` |
| Serial console | UART0 at 115200 bps |

## Repository Layout

```text
.
├── boards/                 Board definition
├── lib/                    Vendored libraries and adaptation patches
├── src/                    Main firmware sources
│   ├── main.cpp            Main loop, UI, reader, and page state machines
│   ├── AudioCore.*         Audio decoding, buffering, and A2DP output
│   ├── BtCore.h / BtGui.h  Classic Bluetooth, BLE, reconnection, and Bluetooth UI
│   ├── GaiaSpp.h           MOONDROP GAIA over SPP
│   ├── BookLib.h / BookRead.h / LiwareSmartPrint.*
│   ├── AirTransfer.h       Browser-based file transfer
│   ├── OtaUpdate.h / Weather.h / Gallery.h / WordCard*.h
│   └── other modules       Further UI and feature modules split by function in src/
├── platformio.ini          Build settings and display macros
├── partitions.csv          Flash partition table
├── README.md               Chinese documentation
├── README.en.md            English documentation
└── LICENSE                 GPL-3.0
```

## Building and Flashing

### Prerequisites

1. Install [PlatformIO Core](https://platformio.org/install/cli) or the PlatformIO IDE extension for VS Code.
2. The first build needs network access to fetch the Espressif 32 platform and toolchain. All application libraries are vendored in `lib/`, so no extra libraries are downloaded through `lib_deps`.
3. The main branch defines one firmware environment: `liwareelectron_gen1_standard`.

```bash
git clone https://github.com/LiwareTech/LiwareElectron.git
cd LiwareElectron

# Build
pio run -e liwareelectron_gen1_standard

# Flash over USB to a connected ESP32
pio run -e liwareelectron_gen1_standard -t upload

# Watch the serial log at 115200 bps
pio device monitor -b 115200
```

The image is written to `.pio/build/liwareelectron_gen1_standard/firmware.bin`. [`platformio.ini`](platformio.ini) intentionally uses `-O2` instead of Espressif’s default `-Os` to preserve real-time FLAC decoding performance. It also raises the loop-task stack to 16 KB for batch reading and parsing work.

### Display Build Flags

All display options live in `build_flags` in [`platformio.ini`](platformio.ini):

| Macro | Purpose |
| --- | --- |
| `EPD_SUPPORT_T5D=1` / `EPD_SUPPORT_T94=1` | Compile the corresponding panel driver; both are enabled by default |
| `EPD_PANEL_AUTODETECT=1` | On boot, validate the NVS panel record against the BUSY idle level; if needed, probe T5D first and then T94 |
| `EPD_PANEL_DEFAULT=0` | Panel used when autodetection is off: `0` = T5D, `1` = T94 |
| `EPD_T5D_PANEL_VARIANT=0` | T5D timing variant: `0` is the default, `1` selects the newer-panel timing from GD’s demo |
| `ENABLE_GxEPD2_GFX=1` | Gives both drivers a shared base class so the panel object can be selected at runtime |

To compile only one panel type, set the unused `EPD_SUPPORT_*` macro to `0`. T94 support remains pre-research; see “Caveats and Known Limitations” below.

## Data Layout on microSD

Insert a microSD card and arrange files as follows. Most folders are also created or populated automatically by AirTransfer.

| Content | Location | Notes |
| --- | --- | --- |
| Books | `/Novels` | `.txt`, `.md`, `.csv`; progress, bookmarks, and indexes are generated in subfolders |
| Music | `/Music` | `.mp3`, `.wav`, `.flac`; nested folders are supported |
| Lyrics | `same-name.lrc` beside the track | Also falls back to `/lyrics/same-name.lrc`; matching is by base name |
| Images | `/Picture` | `.jpg`, `.jpeg`, `.png`, `.bmp`; `/picture` and `/Pictures` are also accepted |
| Wordbooks | `/Words` | `.liwarewords` v3 files |
| Scripts | `/scripts` | `.lua` scripts executed by Lua 5.4.6 |
| System state | `/SystemFiles`, `/bookinfo`, `/wordinfo` | Settings, reading order, and study state maintained by the firmware—best left untouched |

## Using the Device

The main controls are three capacitive touch areas: **UP**, **DN** (down), and **MID** (middle / confirm). E-paper gives no immediate tactile feedback, so a long press is recognized after about **1.2 seconds**. Long-press actions depend on the current page; the on-screen hint usually explains them.

| Action | Typical behavior |
| --- | --- |
| Short-press UP / DN | Move the cursor, switch options, turn pages, or adjust a value |
| Long-press UP / DN | Repeat movement quickly; open reading overview/quick navigation or another contextual view when available |
| Short-press MID | Confirm, open, play/pause, or perform the page’s primary action |
| Long-press MID | Go back, open or leave page settings, or trigger the page’s special action |

### Home Screen and Main Pages

- **Home**: the left side is a combined clock/weather card; the rest of the screen offers Library, Gallery, Weather, Apps, Words, Music, and Settings. Move focus with UP / DN and open with MID.
- **Library**: opens books from `/Novels`. Long-press MID for library settings. While reading, UP / DN turns pages; the reading overview leads to the table of contents, bookmarks, page-number jump, font size, font selection, and reading settings. Progress is saved automatically so the next session picks up where you left off.
- **Gallery**: select an image with UP / DN and open it with MID. In the viewer, images can be rotated or fully refreshed; long-press MID to go back. Long-press MID in the gallery list for settings such as grayscale mode, contrast, forced-white refresh, and setting a sleep cover.
- **Music**: enable Classic Bluetooth, connect/select headphones, then choose a track from `/Music`. On the Now Playing page, long-press UP / DN for playback settings—volume, track-change mode, theme, cover grayscale, channel merging, and lyrics. Long-press MID to go back. Pair new headphones on the Bluetooth page first.
- **Words**: choose a wordbook from `/Words`. MID reveals the definition or confirms an action, and learning state is persisted. Long-press MID to switch wordbooks or study modes; progress is tracked per wordbook.
- **Apps**: contains MoonDrop Link, Firmware Update, and Lua Scripts. Scripts are loaded from `/scripts`: MID runs one, and a long-press MID requests that the running script stop.
- **Settings**: controls Wi‑Fi, Classic Bluetooth, BLE, DarkMode, volume, sleep, and screensavers. Long-press `Reload` to enter AirTransfer, or long-press `LP Mode` for sleep settings.

### Provisioning, Transfer, and Updates

1. **Wi‑Fi provisioning**: long-press the Wi‑Fi icon on the home screen to enter provisioning mode, join the `LiwareElectron Gen1` hotspot from a phone, and open `http://192.168.4.1/`. Scan for networks, select one, and enter its password. Credentials are saved and the device tries to reconnect automatically.
2. **AirTransfer**: make sure the phone or computer is on the same network as the device, focus `Reload` on the Settings screen and long-press MID, then open the address shown on the e-paper in a browser. Upload files or manage/delete them from the page. Without an SD card, about 3.5 MB of SPIFFS space is available; files are synchronized to the card once it is inserted.
3. **OTA updates**: open “Apps → Firmware Update” and follow the prompts. Update endpoints are configured in [`src/OtaUpdate.h`](src/OtaUpdate.h); if your fork uses a different release server, update both the URLs and the certificate configuration.

## Caveats and Known Limitations

- **Hardware revisions.** V1.3 (Lite) is the current primary, fully supported target. V2.1 (Standard) is pre-research, and hardware differences such as its PCF8563TS RTC are not completely supported by the firmware yet. Check the hardware documentation and evaluate it for your own build.
- **Displays.** V1.3 is validated with the short-flex WFS0290CF19 (UC8151D / T5D timing). The source also contains a T94 (SSD1680) driver and a 4-level grayscale extension, but these are pre-research: 4-level output still needs more hardware validation, and 8/16-level modes on T94 currently fall back to 4-level output. Some T5D panel batches may need `EPD_T5D_PANEL_VARIANT` adjusted.
- **Bluetooth coexistence.** Classic Bluetooth audio (A2DP) and a BLE page-turner cannot be active at the same time. Enabling one makes the firmware disable the other and explain the change on screen. Running Wi‑Fi and Classic Bluetooth together is also memory-hungry; the UI may ask whether to turn Bluetooth off to free RAM.
- **Storage.** A microSD card is strongly recommended. Onboard SPIFFS is only a small fallback and is unsuitable for lossless music or a large gallery; some features are limited without a card.
- **Audio limits.** Use sources up to 24-bit / 96 kHz. Files beyond those limits are treated as over-spec and skipped. The actual Bluetooth link format depends on what the connected headphones negotiate.
- **Third-party services.** Weather requires your own QWeather or Seniverse API key and is subject to the provider’s terms; no usable key is included. OTA points to the author’s `electron.liware.top` service by default—change it for independent distributions. The default provisioning password is public and intended only for local setup; change it in your own builds.
- **Version numbering.** `FW_VERSION` at the top of `src/main.cpp` is still `v1.1`, while the hardware has advanced to V1.3 / V2.1. For firmware updates, rely on `FW_VERSION` and the OTA release metadata, not the hardware revision number.

## Recent Milestones

These are the recent development milestones up to 2026-12-21; earlier iterative history was intentionally pruned from this open-source release:

- **2026-12-21** — Restored and refined T5D/T94 panel autodetection; extended T94 to 4-level grayscale; added full-charge ADC calibration for the battery; fixed sleep/screensaver restoration across modes.
- **2026-11-17** — Moved weather decoding to ArduinoJson + ArduinoUZlib (gzip/JSON), and added QWeather hourly forecasts.
- **2026-11-05** — Added AirTransfer for browser-based uploads, deletion, and file management, with automatic SPIFFS-to-SD synchronization.
- **2026-10-28** — Added OTA updates with PSRAM-backed chunked buffering and SHA-256 verification.

## Contributing

Issues and pull requests are welcome. When reporting a problem, please include:

- Hardware revision (for example, V1.3 Lite), panel model, and firmware version;
- Steps that reliably reproduce the issue, expected behavior, and actual behavior;
- Relevant serial logs at 115200 bps or the source location involved.

Please follow the existing coding style and make sure no personal API keys, Wi‑Fi passwords, device backups, or build artifacts sneak into a commit. This project is licensed under GPL-3.0; by contributing, you agree to publish your changes under the same license.

## License and Credits

Unless stated otherwise, this project is licensed under the **GNU General Public License v3.0 (GPL-3.0)**. See [LICENSE](LICENSE) for the full text. Third-party libraries, fonts, and decoders in `lib/` remain the property of their respective authors and are covered by the license files or source headers in their folders. In particular, GxEPD2 is GPL-3.0, ESP32-A2DP is Apache-2.0, Lua and ArduinoJson are MIT, and the uzlib decompression core in ArduinoUZlib is zlib-licensed; check the files in each library for the rest.

Thanks to the authors of all the open-source libraries, and to the JLC Spark Program for supporting the hardware. May this firmware let you quietly read a chapter or finish a favorite song on an afternoon when you would rather not be listening in class.

📮 Project home: [github.com/LiwareTech/LiwareElectron](https://github.com/LiwareTech/LiwareElectron)  
📧 Contact: ycy2130631146@163.com
