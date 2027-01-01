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

Tested live on **Google Pixel 7 Pro** (`cheetah`, Android 17 / API 37, 4096-byte pages) through commit `9208b9a`:

- **Image (stored outside git)**: Nokia Lumia 930 (`RM-1045`, `059W0H8`, WP8.1 Denim `02540.00019.15236.45005`)
  - Archive: `RM1045_059W0H8_02540.00019.15236.45005_078.zip` (`1,010,369,076` bytes, SHA-1 `38b26a385c2f4ee463297d259f216aa2b0df2bb5` verified)
  - FFU: `RM1045_02540.00019.15236.45005_RETAIL_prod_signed_1013_02684C_000-IT.ffu` (`1,873,805,312` bytes, `Nokia.MSM8974.P6180`, 128 KB blocks, `MainOS` = `2.40 GB`)
  - On device: `/sdcard/Download/Lumia930_WP81.ffu` (ready to import via `MainActivity` → *Import local image file*)
- **Extraction (`libwp81ffu.so`)**:
  - `inspect --json`: `"ntdll":{"machine":"0x01c4","os_major":6,"os_minor":3,"is_wp81":true}`
  - `extract --partition MainOS`: **14,337 files** extracted cleanly in 38 s with **0** `$*` NTFS metadata files (`INDX` USA fixup bug fixed in `bd83870`).
- **Real Lumia 930 WP8.1 (`NT 6.3.9651`) System Binaries Verified on Hardware**:
  1. **`--wp81-selftest`**: **PASS** (`exit=0`, `arch=ARMNT-Thumb2`, `nt_version=6.3.14219`, `syscalls=3`, `faults=0`).
  2. **`SMSS.EXE` (`--wp81-boot`)**: **100% `LdrInitializeThunk` + 100% `SmpInit` complete (`304` syscalls, `53` distinct NT 6.3 services, `0` missing, `0` faults!)**:
     - Loaded `NTDLL.DLL` (`0x6A200000`, 433 Thumb-2 syscall stubs scanned, 307 mapped) + `ApiSetMap` (64 KB) + real Lumia 930 `SYSTEM` registry hive.
     - Completed `LdrInitializeThunk` → `NtContinue` → `RtlUserThreadStart` → `SMSS.EXE` (`0x000185E1`).
     - Created both threadpools (IOCP + timers + wait completion packets), created **`\SmApiPort`** and bound it via `NtAlpcSetInformation(class=2)`.
     - Enumerated 58 real `SYSTEM` registry values, created 9 DOS Device symbolic links + `\Device\NamedPipe\ProtectedPrefix` + `\Device\Mailslot\ProtectedPrefix`, ran `NtInitializeRegistry`, invoked `NtCreateUserProcess` for `BootPrep.exe`, and mapped all **9 Windows Phone 8.1 KnownDLLs** (`kernelbase.dll`, `combase.dll`, `rpcrt4.dll`, `sechost.dll`, `coml2.dll`, `msvcrt.dll`, `kernel32legacy.dll`, `ntdll.dll`, `mincoredload.dll`) before entering its live idle loop.
  3. **`BootPrep.exe` (`--wp81-probe`)**: **358 syscalls, `0` missing, `0` faults** — ran end-to-end through `LdrInitializeThunk`, directory enumeration (`NtQueryDirectoryFile`), file create/write/flush/delete/FSCTL/IOCTL, registry key creation/updates, token privilege adjustments, and clean `NtTerminateProcess`.
  4. **`CSRSS.EXE` (`--wp81-probe`)**: **86 syscalls, `0` faults** — dynamically loaded `CSRSRV.DLL`, created its object directories, `\ApiPort` (ALPC) and `\SbApiPort` (LPC), and spawned **2 concurrent ARM32 Dynarmic threads** (`tid=0x1004`, `tid=0x1008`) via `NtCreateThreadEx` before reaching `NtAlpcConnectPort` (added in Phase 18).
  5. **`WININIT.EXE` (`--wp81-probe`)**: **48 syscalls, `0` missing, `0` faults** — dynamically loaded `kernelbase.dll` at `0x10000000` via `NtOpenFile` → `NtCreateSection` → `NtMapViewOfSection` and entered `kernelbase.dll!DllMain`.
- **Key NT 6.3 / ARM32 Bring-Up Fixes Landed (Phases 5–20)**:
  - `1244ab4`: Wired `Dynarmic::ExclusiveMonitor` in `engine32.cpp` (fixed `LDREX`/`STREX` `SIGSEGV`).
  - `842fc15`–`95b96a6`: Added 32-bit `ProcessCookie` (`0x24`), `SystemNumaProcessorMap` (`0x37`), `SystemLogicalProcessorInformation` (`0x49`), `NtRaiseException`, 32-bit NLS loading, and complete `PEB32`/`TEB32`/`KUSD`.
  - `d3078d2`–`7a8142e`: Fixed `ProcessParameters` contiguous string layout + independent region, mapped ARMNT PE32 via `MEM_IMAGE` + `Section`, and fixed NT 6.3 `MEMORY_REGION_INFORMATION.RegionType` to return raw `MEM_IMAGE` (`0x01000000`).
  - `c35f983`–`ce0cba0`: Updated `OptionalHeader.ImageBase` after relocation (fixed `SMSS.EXE` double-relocation), added `NtApphelpCacheControl`, `NtCreateWaitCompletionPacket`, `NtQuerySystemInformationEx` (`0x6B`), and IOCP/timer thunks.
  - `4007d5f`–`289e9e9`: Widened 32-bit absolute `SECURITY_DESCRIPTOR`s in `widen_oa`/`NtSetSecurityObject`, added `\Device\Mailslot` in `file.cpp`, enabled `IMAGE_FILE_MACHINE_ARMNT` `SEC_IMAGE` sections when `wp81::active()`, and added 32-bit `NtQuerySection`.
  - `ad7d86f`–`9208b9a`: Added 32→64 `NtAlpcSetInformation`, multi-threaded Dynarmic A32 `NtCreateThreadEx` (per-thread `processor_id`), 32-bit `NtRemoveIoCompletion*`, and full `LdrInitializeThunk` support in `--wp81-probe`.
  - `9586e2d`–`6f60576`: Removed W10M `windows.w10p` 404 screen, wired live `BootDisplay` milestones, added zero-copy zero-tap Lumia `.ffu` auto-discovery in `Android/data/tech.rtmhd.windroid81/files/`, and live-verified `SMSS.EXE` + `LiveStore` auto-preinstall on Pixel 7 Pro (`14.8 s` extract, `0.09 s` cold boot).
  - **Phase 19 (CSR + Full 32-bit LPC/ALPC)**: Fixed `BootDisplay` logo color to WP8.1 cyan `#1BA1E2` (`0xFF1BA1E2u`), added 32-bit `BASE_STATIC_SERVER_DATA32` / `\Windows\SharedSection` (`init_wp81_csr`), fixed `NtReplyWaitReceivePort*` OUT-buffer handling, implemented the complete 32→64 LPC/ALPC syscall suite (`NtConnectPort`, `NtSecureConnectPort`, `NtListenPort`, `NtAcceptConnectPort`, `NtCompleteConnectPort`, `NtReplyPort`, `NtRequestPort`, `NtRequestWaitReplyPort`, `NtAlpcSendWaitReceivePort`, `NtAlpcAcceptConnectPort`, `NtAlpcDisconnectPort`, `NtAlpcCancelMessage`, etc.), added `NtSetDefaultHardErrorPort`/`NtRegisterThreadTerminatePort`, and added `Probe WININIT` / `Probe CSRSS` actions in `KernelConsoleActivity`.
  - **Phase 20 (Multi-Process WP8.1)**: Enabled shared-session zygote in `session_init_local(true)` + `watch_deaths()`, added `--wp81` child routing (`boot_wp81_child`) in `main.cpp`/`boot81.cpp`, implemented full 32-bit `NtCreateUserProcess` (`spawn_wp81_child` with `PS_ATTRIBUTE_LIST32`, `PS_CREATE_INFO32`, handle inheritance, `ke::adopt_process`, reaper thread, and live `BootDisplay` notifications), preserved `p.peb32`/`p.params32` in `ke::start()`, and added remote child process queries in `NtQueryInformationProcess`.
- **Remaining Roadmap to Full Graphical WP8.1 Start Screen**:
  1. Hardware-verify Phase 19/20 multi-process boot (`SMSS.EXE` → `BootPrep.exe`, `CSRSS.EXE`, `WININIT.EXE` → `SERVICES.EXE` → `WINLOGON.EXE` → `SVCHOST.EXE`) over live cross-process `\SmApiPort` / `\ApiPort` ALPC on Pixel 7 Pro.
  2. Complete any remaining NT 6.3.9651 syscalls or `kernelbase.dll!DllMain` / `CSRSRV.DLL` / `BASESRV.DLL` server APIs surfaced during live multi-process boot.
  3. WP8.1 `DWMMOBILE.DLL` / `DWMCORE.DLL` / `PhoneShellUI.dll` / `Windows.UI.StartScreen.dll` surface composition onto WinDroid's `BootDisplay` / `Link.kt` framebuffer.

## Legal Note

This repository contains **no Microsoft binaries, `.ffu` images, `.xap` packages, or copyrighted assets**. Users supply their own legitimately obtained FFU/XAP files on device.
