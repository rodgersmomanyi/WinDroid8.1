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

## Lumia 930 Real-Image Status (Pixel 7 Pro Hardware)

Tested on **Google Pixel 7 Pro** (`cheetah`, Android 17 / API 37, 4096-byte pages) with commit `619b528` (`WinDroid8.1-619b528.apk`, `5,037,119` bytes, SHA-256 `B3DDD53DF1EB666F388790395CF15083846E48D9599AE530399298CC18B3754F`):

- **Image (stored outside git)**: Nokia Lumia 930 (`RM-1045`, `059W0H8`, WP8.1 Denim `02540.00019.15236.45005`)
  - Archive: `RM1045_059W0H8_02540.00019.15236.45005_078.zip` (`1,010,369,076` bytes, SHA-1 `38b26a385c2f4ee463297d259f216aa2b0df2bb5` verified)
  - FFU: `RM1045_02540.00019.15236.45005_RETAIL_prod_signed_1013_02684C_000-IT.ffu` (`1,873,805,312` bytes, `Nokia.MSM8974.P6180`, 128 KB blocks, `MainOS` = `2.40 GB`)
  - On device: `/sdcard/Download/Lumia930_WP81.ffu` (ready to import via `MainActivity` → *Import local image file*)
- **Extraction (`libwp81ffu.so`)**:
  - `inspect --json`: `"ntdll":{"machine":"0x01c4","os_major":6,"os_minor":3,"is_wp81":true}`
  - `extract --partition MainOS`: **14,337 files** extracted cleanly in 38 s with **0** `$*` NTFS metadata files (`INDX` USA fixup bug fixed in `bd83870`; verified `ProvisionDataCriticalSettings.cab`, `PROGRAMS/APPCORNER`, `PROGRAMS/INTERNETEXPLORER`, and `Windows/system32/InnerCircleRes.dll`).
- **Kernel self-test & real boot milestones (`libpocketnt.so`)**:
  - `--wp81-selftest`: **PASS** (`exit=0`, `arch=ARMNT-Thumb2`, `nt_version=6.3.14219`, `teb32=0x00011000`, `syscalls=3`, `faults=0`).
  - `--root /data/local/tmp/wp81_mainos -v --wp81-boot` (zero manual symlinks):
    - `SYSTEM` hive loaded (`[registry] this process looks after the index`)
    - Timezone matched (`[time] Europe/Helsinki is "FLE Standard Time"`)
    - `NTDLL.DLL` mapped at preferred base `0x6A200000` (`delta=+0`, `size=0x14b000`)
    - **433 ARM32 Thumb-2 syscall stubs scanned** (**307 mapped to PocketNT handlers**)
    - `SMSS.EXE` mapped at `0x00010000` (`entry=0x000185e1`, `size=0x1b000`)
    - `ApiSetMap` (`65,536` bytes) mapped at `0x00140000`
    - Entered real `ntdll!LdrInitializeThunk` (`0x6A2397E9`, `RtlUserThreadStart=0x6A256411`)
- **Current blocker**:
  - Immediately after entering `ntdll!LdrInitializeThunk` — **before any NT syscall is dispatched** (`last_ssn=0xffffffff`) — a host-side NULL dereference occurs:
    ```text
    [wp81-CRASH] sig=11 si_addr=0x0 host_pc=0x7b85add00c host_lr=0x642b88 host_sp=0x7fe12a7870 guest_pc=0x6a2397e8 last_ssn=0xffffffff (none)
    ```
  - Verified `NTDLL.DLL` bytes at `0x397E8` are valid Thumb-2 (`push.w {r3,r4,r11,lr}; add.w r11,sp,#8; mov r4,r0; bl LdrpInitialize; ...`).
- **Next steps**:
  1. Symbolize `host_pc`/`host_lr` (and log `/proc/self/maps` + `dladdr` in `wp81_crash_handler`, or inspect `engine32.cpp`'s Dynarmic A32 config vs `wow/engine.cpp`'s `fastmem_pointer = 0` / `inline_windows_cp15 = true` / `SetTpidrurw`).
  2. Get past `LdrInitializeThunk` into the first `SMSS.EXE` syscalls (`[wp81-sys]` / `[wp81-missing]`).
  3. Iteratively implement missing NT 6.3 syscalls and process spawning (`csrss.exe` → `wininit.exe` → `services.exe` → `lsass.exe` → `Compositor.exe` / Start Screen).

## Legal Note

This repository contains **no Microsoft binaries, `.ffu` images, `.xap` packages, or copyrighted assets**. Users supply their own legitimately obtained FFU/XAP files on device.
