# WinDroid8.1 — Windows Phone 8.1 ARM32 (NT 6.3) Bring-Up Guide

WinDroid8.1 extends [WindySha/WinDroid](https://github.com/WindySha/WinDroid) (GPLv3) with a **true pure-ARM32 (Thumb-2) Windows Phone 8.1 (NT 6.3) user-mode kernel bring-up subsystem** and a **pure-Rust Microsoft FFU/GPT/NTFS MainOS unpacker**.

## Why WP8.1 Differs from W10M

| | Windows 10 Mobile 15254 (Upstream WinDroid) | Windows Phone 8.1 (WinDroid8.1 `wp81/`) |
| --- | --- | --- |
| NT Version | 10.0.15254 | **6.3.14219** (and 8.10.x Lumia builds) |
| CPU Architecture | ARM64 core + WOW64 ARM32 | **100% ARM32 Thumb-2 (`IMAGE_FILE_MACHINE_ARMNT = 0x01C4`)** |
| Host Execution | Native ARM64 (`seccomp` trap) + Dynarmic for WOW64 | **Pure Dynarmic A32 engine for every process** |
| Image Format | 347 `.cab` files (`windows.w10p`) | **Microsoft Lumia `.ffu` (v1/v2) → GPT → NTFS `MainOS`** |

## Kernel Subsystem (`kernel/src/wp81/`)

- `wp81.hpp` — `pn::wp81` API and verified NT 6.3 32-bit layouts (`UnicodeString32`, `ObjectAttributes32`, `IoStatusBlock32`, `ClientId32`, `Peb32`, `Teb32`, `RtlUserProcessParameters32`).
- `syscall32.cpp` — Thumb-2 stub scanner (`MOV.W R12, #imm` / `MOVW R12, #imm16` + `SVC #1` or `UDF #0xF8`), Phase 1–2 direct handlers (`NtQueryPerformanceCounter`, `NtAllocateVirtualMemory`, `NtFreeVirtualMemory`, `NtProtectVirtualMemory`, `NtQueryVirtualMemory`, `NtQuerySystemInformation`, `NtQueryInformationProcess`, `NtDelayExecution`, `NtFlushInstructionCache`, `NtClose`, `NtTerminateProcess`, `NtTerminateThread`), call frequency tracker, and `[wp81-missing]` logging.
- `engine32.cpp` — Standalone `Dynarmic::A32::Jit` loop with safe bounds-checked `Memory32` callbacks, CP15 (`TPIDRURW` = TEB32, `TPIDRURO`, barriers, `PMCCNTR`), `SVC #1`/`#0xFE`/`#0xFF`, and `UDF #0xF8`/`#0xFA`/`#0xFD`.
- `process32.cpp` — NT 6.3 `KUSER_SHARED_DATA` setup (`0x7FFE0000`, `6.3`, `PhoneNT` suite flag), ARMNT PE32 loader with `HIGHLOW` (type 3) and `THUMB_MOV32` (type 7) relocations, and `PEB32`/`TEB32` construction.
- `boot81.cpp` — Entry points for:
  - `libpocketnt.so --wp81-selftest` (Phase 1 Thumb-2 self-test emitting structured JSON)
  - `libpocketnt.so --root <dir> --wp81-probe <exe>` (probe any ARM32 PE32 binary)
  - `libpocketnt.so --root <dir> --wp81-boot` (auto-detects WP8.1 `ntdll.dll` and boots `smss.exe`)

## Pure-Rust FFU Unpacker (`crates/wp81-ffu/`)

Zero external dependencies (`std` only). Packaged into the APK as `libwp81ffu.so`.

```bash
wp81-ffu inspect path/to/RM974_WP81.ffu --json
wp81-ffu list path/to/RM974_WP81.ffu MainOS
wp81-ffu extract path/to/RM974_WP81.ffu ./drive_c --partition MainOS
```

## Phase Roadmap

1. **Phase 1 (Implemented & Self-Testable)**: Pure-ARM32 Dynarmic execution, `TPIDRURW` TEB32, NT 6.3 `KUSER_SHARED_DATA`, `SVC #1` syscall dispatch, JSON self-test (`--wp81-selftest`), FFU/GPT/NTFS extractor (`wp81-ffu`).
2. **Phase 2 (Active Bring-Up)**: Supply your own Lumia WP8.1 `.ffu`, extract `MainOS` via the in-app **Kernel Console**, run `--wp81-boot` to map `ntdll.dll` + `smss.exe`, and inspect `[wp81-missing]` logs to expand NT 6.3 kernel thunks (`NtCreateFile`, `NtOpenKey`, `NtAlpc*`, `NtCreateSection`, etc.).
3. **Phase 3**: Bring up `csrss.exe`, `wininit.exe`, `services.exe`, `lsass.exe`, and registry journal integration.
4. **Phase 4**: WP8.1 `Compositor.exe` / Chambers / StartHost presentation to the WinDroid surface framebuffer.

## Legal Note

This repository contains **no Microsoft binaries, `.ffu` images, `.xap` packages, or copyrighted assets**. Users supply their own legitimately obtained FFU/XAP files on device.
