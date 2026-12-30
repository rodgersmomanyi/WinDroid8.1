# WinDroid8.1

**Windows Phone 8.1 experience & ARM32 (NT 6.3) user-mode kernel bring-up for Android** — built as a GPLv3 fork of [WindySha/WinDroid](https://github.com/WindySha/WinDroid).

## What's Included

- **Authentic WP8.1 Metro Shell (`MetroHomeActivity`)**: 6-column Live Tile grid with flip & press-tilt animations, 20 classic WP8.1 accent colors, Dark/Light themes, alphabetical All Apps with letter-grid jump, pull-down Action Center, PCM-synthesized Metro UI & game sounds, and classic Back / Start / Search navigation bar.
- **True WP8.1 ARM32 NT 6.3 Kernel Bring-Up (`kernel/src/wp81/`)**: Standalone pure-ARM32 Dynarmic A32 execution engine, Thumb-2 syscall stub scanner (`MOV.W`/`MOVW` + `SVC #1` / `UDF #0xF8`), NT 6.3 `PEB32`/`TEB32`/`KUSER_SHARED_DATA` layouts, ARMNT PE32 loader with `HIGHLOW` + `THUMB_MOV32` relocations, `--wp81-selftest`, `--wp81-probe`, and `--wp81-boot`.
- **Pure-Rust FFU/GPT/NTFS Unpacker (`crates/wp81-ffu/`)**: Zero-dependency Rust crate packaged into the APK as `libwp81ffu.so` to inspect, list, and extract Microsoft Lumia `.ffu` `MainOS` partitions on device.
- **Chromium Mobile (Preinstalled Modern Browser + Guest URL Bridge)**: Full Android-Chromium WebView engine with Incognito/Private tabs, HTML5 fullscreen video, web file uploads, Force Dark Mode, persistent Bookmarks/History/Downloads (`C:\Data\Users\Public\Downloads`), Search Engine selector, User-Agent switcher (`Chromium Mobile 132` / `Desktop` / `WP8.1 IE11`), View Page Source, interactive DevTools JS Console, Opera Mini-style Extreme Lite / Data-Saver mode, and floating quick-launch inside the live Windows framebuffer (`Link.kt` / `Session.kt` bridge).
- **Clean-Room ImMobile-Inspired Power Tools** (fresh GPLv3 Kotlin re-implementations — zero code copied from closed-source `basharast/ImMobile`):
  - **Command Prompt (`TerminalActivity`)**: Interactive `C:\>` shell with filesystem commands, `unzip`, `sysinfo`, `selftest`, `ffu`, and `js <expr>` (via Chromium WebView).
  - **Hex Editor (`HexEditorActivity`)**: Binary Hex+ASCII viewer/patcher with automatic PE32/PE32+ header decoder (`0x01C4` ARMNT / `0xAA64` ARM64).
  - **Code & Text Editor (`TextEditorActivity`)**: Monospaced editor with Find & Replace, font sizing, and direct save to `C:\`.
  - **Registry Viewer (`RegistryViewerActivity` + `RegfParser`)**: Pure Kotlin read-only Windows `regf` hive parser + virtual WP8.1 NT 6.3 preview.
  - **System Monitor (`SystemMonitorActivity` + `TaskMonitor`)**: Live OS page-size check (`4096 B` pass vs `16 KB` warning), RAM/CPU/storage/display stats, JVM heap & async task queue.
  - **GitHub & WUT Hub (`GitHubBrowserActivity`)**: Public GitHub REST API v3 repo, README, and Releases downloader into `C:\WinDroid81\AutoInstall\`.
  - **Archive Manager (`ArchiveHelper`)**: Pure Kotlin ZIP/XAP/APPX/GZIP extractor & ZIP compressor with Zip-Slip protection (integrated into File Manager+).
  - **Bing Daily Wallpaper (`BingWallpaperHelper`)** & **Virtual Trackpad Overlay (`TrackpadOverlay`)** for desktop-like control in Windows.
- **Games Hub — 8 Preinstalled Playable Native Games**:
  - Snake Classic · 2048 Metro · Block Drop (Tetris) · Minesweeper · Solitaire (Klondike) · Chess (Legal moves + AI & 2-Player) · Brick Breaker (5 levels + power-ups) · Flappy Tile Arcade
  - Touch/swipe controls + toggleable WP8.1 virtual **GamepadOverlay** (8-way D-pad, A/B/X/Y, L/R, Start/Select).
- **Offline App & XAP Hub (`AppHubActivity`)**: Pure Kotlin `.xap` (`WMAppManifest.xml`) and `.appx`/`.msix` (`AppxManifest.xml`) manifest inspector, auto-install queue staging (`C:\WinDroid81\AutoInstall\queue.json`), and bridge to WinDroid's Developer Mode installer & LAN Web Device Portal.
- **Enhanced Companion Apps**:
  - **File Manager+** (full `C:\` & Public folders browser, search, mkdir, rename, delete, text viewer, manifest inspector)
  - **Media Player+** (Music+Videos playback from Windows folders or Android SAF picker)
  - **Clipboard Sync** (two-way Android ↔ Windows clipboard + history)
  - **Notes+** (stored directly in `C:\Data\Users\Public\Documents\Notes\`)
  - **Calculator+** (Standard / Scientific / Programmer HEX-DEC-OCT-BIN + tape history)
  - **Settings** (20 accents, Dark/Light, backdrop, sounds, Lite Mode, gamepad, Kernel Console)

## Building APKs via GitHub Actions

Push this repo to GitHub — `.github/workflows/apk.yml` builds the ARM64 kernel (`libpocketnt.so` + `libpntgpu.so`), compiles all Rust crates (including `wp81-ffu` → `libwp81ffu.so`), and uploads the signed `WinDroid8.1-*.apk` + `.sha256` as a workflow artifact automatically.

```bash
git remote add origin https://github.com/rodgersmomanyi/WinDroid8.1.git
git push -u origin main
```

## Local Tests (Python tools)

```bash
python -m unittest discover -s tools -v
```

## Legal & License

Licensed under **GNU GPLv3** (matching upstream [WindySha/WinDroid](https://github.com/WindySha/WinDroid)). Contains **zero Microsoft files or copyrighted images** (`.ffu`, `.cab`, `.w10p`, `.xap`). See [docs/wp81-bringup.md](docs/wp81-bringup.md) for architecture and bring-up instructions.
