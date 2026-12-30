# WinDroid8.1 — Project Guide

WinDroid8.1 is a GPLv3 fork of `WindySha/WinDroid` adding:
1. **True Windows Phone 8.1 (NT 6.3, ARM32 Thumb-2) user-mode kernel bring-up** (`kernel/src/wp81/`).
2. **Pure-Rust zero-dependency FFU/GPT/NTFS MainOS unpacker** (`crates/wp81-ffu/` → `libwp81ffu.so`).
3. **Classic WP8.1 Metro shell, PCM sounds, virtual GamepadOverlay, and Kernel Bring-Up Console** (`app/src/main/kotlin/tech/rtmhd/windroid81/metro/`).
4. **Preinstalled Modern Chromium Mobile browser + guest URL bridge** (`app/src/main/kotlin/tech/rtmhd/windroid81/browser/` + `Link.kt`/`Session.kt`/`MainActivity.kt`).
5. **Clean-room ImMobile-inspired power tools** (`app/src/main/kotlin/tech/rtmhd/windroid81/tools/` — zero code copied from closed-source `basharast/ImMobile`): ArchiveHelper, HexEditorActivity, TextEditorActivity, RegfParser/RegistryViewerActivity, TerminalActivity, TaskMonitor/SystemMonitorActivity, BingWallpaperHelper, GitHubBrowserActivity, TrackpadOverlay.
6. **8 preinstalled playable native games** (`app/src/main/kotlin/tech/rtmhd/windroid81/games/`).
7. **Offline XAP/APPX App & Game Store Hub** (`app/src/main/kotlin/tech/rtmhd/windroid81/store/`).
8. **Enhanced companion apps** (`app/src/main/kotlin/tech/rtmhd/windroid81/companion/`).

## Conventions
- Android `namespace` remains `run.w10m.app` so upstream Rust JNI symbols (`Java_run_w10m_app_*`) remain intact.
- Android `applicationId` is `tech.rtmhd.windroid81`; new Kotlin code lives under `tech.rtmhd.windroid81.*`.
- Pure Android SDK 36 UI only (no `androidx` dependencies, no `@JavascriptInterface` for R8 safety).
- `kernel/src/wp81/` must compile cleanly with `-std=c++20 -ffixed-x18 -fno-rtti -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -static`.
- Never commit `.ffu`, `.cab`, `.w10p`, `.wp81p`, or copyrighted Microsoft binaries.
- All `.sh` and `.yml` files must use Unix LF line endings.

## Build & Tests
- Local Python tools test: `python -m unittest discover -s tools -v`
- APK & kernel CI: `.github/workflows/apk.yml` (uploads `WinDroid8.1-*.apk` + `.sha256` artifacts).
