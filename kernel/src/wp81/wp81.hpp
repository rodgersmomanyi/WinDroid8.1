// Windows Phone 8.1 (NT 6.3, ARM32 Thumb-2 / IMAGE_FILE_MACHINE_ARMNT) user-mode kernel bring-up.
//
// Unlike Windows 10 Mobile 15254 (ARM64 + WOW64 ARM32), Windows Phone 8.1 is 100% 32-bit ARMNT (Thumb-2).
// Because modern ARM64 Android CPUs have dropped hardware AArch32 EL0, every WP8.1 process executes
// inside our standalone Dynarmic A32 engine while this subsystem provides NT 6.3 32-bit PEB/TEB/KUSD
// layouts, ARMNT PE32 loading + relocations, dynamic Thumb-2 syscall stub scanning, and 32->64
// system call thunking into PocketNT/WinDroid.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../image.hpp"
#include "../nt.hpp"
#include "../spawn.hpp"

namespace pn::wp81 {

constexpr u32 kWp81MaxUserAddress = 0x7FFF0000u;
constexpr u32 kKusdAddress = 0x7FFE0000u;
constexpr u32 kDefaultBuild = 14219u;  // WP8.1 Update 1/2 (8.10.14219.341)
constexpr u16 kNtMajorWp81 = 6u;
constexpr u16 kNtMinorWp81 = 3u;

// ---- Exact NT 6.3 32-bit structures -----------------------------------------------------------

struct UnicodeString32 {
    u16 Length;
    u16 MaximumLength;
    u32 Buffer;
};
static_assert(sizeof(UnicodeString32) == 8);

struct ObjectAttributes32 {
    u32 Length;
    u32 RootDirectory;
    u32 ObjectName;
    u32 Attributes;
    u32 SecurityDescriptor;
    u32 SecurityQualityOfService;
};
static_assert(sizeof(ObjectAttributes32) == 24);

struct IoStatusBlock32 {
    u32 Status;
    u32 Information;
};
static_assert(sizeof(IoStatusBlock32) == 8);

struct ClientId32 {
    u32 UniqueProcess;
    u32 UniqueThread;
};
static_assert(sizeof(ClientId32) == 8);

struct RtlUserProcessParameters32 {
    u32 MaximumLength;          // 0x00
    u32 Length;                 // 0x04
    u32 Flags;                  // 0x08
    u32 DebugFlags;             // 0x0C
    u32 ConsoleHandle;          // 0x10
    u32 ConsoleFlags;           // 0x14
    u32 StandardInput;          // 0x18
    u32 StandardOutput;         // 0x1C
    u32 StandardError;          // 0x20
    UnicodeString32 CurrentDirectoryDosPath;  // 0x24
    u32 CurrentDirectoryHandle; // 0x2C
    UnicodeString32 DllPath;    // 0x30
    UnicodeString32 ImagePathName;            // 0x38
    UnicodeString32 CommandLine;              // 0x40
    u32 Environment;            // 0x48
    u32 StartingX;              // 0x4C
    u32 StartingY;              // 0x50
    u32 CountX;                 // 0x54
    u32 CountY;                 // 0x58
    u32 CountCharsX;            // 0x5C
    u32 CountCharsY;            // 0x60
    u32 FillAttribute;          // 0x64
    u32 WindowFlags;            // 0x68
    u32 ShowWindowFlags;        // 0x6C
    UnicodeString32 WindowTitle;              // 0x70
    UnicodeString32 DesktopInfo;              // 0x78
    UnicodeString32 ShellInfo;                // 0x80
    UnicodeString32 RuntimeData;              // 0x88
};
static_assert(offsetof(RtlUserProcessParameters32, ImagePathName) == 0x38);
static_assert(offsetof(RtlUserProcessParameters32, CommandLine) == 0x40);
static_assert(offsetof(RtlUserProcessParameters32, Environment) == 0x48);

struct Peb32 {
    u8 InheritedAddressSpace;   // 0x00
    u8 ReadImageFileExecOptions;// 0x01
    u8 BeingDebugged;           // 0x02
    u8 BitField;                // 0x03
    u32 Mutant;                 // 0x04
    u32 ImageBaseAddress;       // 0x08
    u32 Ldr;                    // 0x0C
    u32 ProcessParameters;      // 0x10
    u32 SubSystemData;          // 0x14
    u32 ProcessHeap;            // 0x18
    u32 FastPebLock;            // 0x1C
    u32 AtlThunkSListPtr;       // 0x20
    u32 IFEOKey;                // 0x24
    u32 CrossProcessFlags;      // 0x28
    u32 KernelCallbackTable;    // 0x2C
    u32 SystemReserved[1];      // 0x30
    u32 AtlThunkSListPtr32;     // 0x34
    u32 ApiSetMap;              // 0x38
    u32 TlsExpansionCounter;    // 0x3C
    u32 TlsBitmap;              // 0x40
    u32 TlsBitmapBits[2];       // 0x44
    u32 ReadOnlySharedMemoryBase; // 0x4C
    u32 SharedData;             // 0x50
    u32 ReadOnlyStaticServerData; // 0x54
    u32 AnsiCodePageData;       // 0x58
    u32 OemCodePageData;        // 0x5C
    u32 UnicodeCaseTableData;   // 0x60
    u32 NumberOfProcessors;     // 0x64
    u32 NtGlobalFlag;           // 0x68
    u32 Pad6C;                  // 0x6C
    i64 CriticalSectionTimeout; // 0x70
    u32 HeapSegmentReserve;     // 0x78
    u32 HeapSegmentCommit;      // 0x7C
    u32 HeapDeCommitTotalFreeThreshold; // 0x80
    u32 HeapDeCommitFreeBlockThreshold; // 0x84
    u32 NumberOfHeaps;          // 0x88
    u32 MaximumNumberOfHeaps;   // 0x8C
    u32 ProcessHeaps;           // 0x90
    u32 GdiSharedHandleTable;   // 0x94
    u32 ProcessStarterHelper;   // 0x98
    u32 GdiDCAttributeList;     // 0x9C
    u32 LoaderLock;             // 0xA0
    u32 OSMajorVersion;         // 0xA4
    u32 OSMinorVersion;         // 0xA8
    u16 OSBuildNumber;          // 0xAC
    u16 OSCSDVersion;           // 0xAE
    u32 OSPlatformId;           // 0xB0
    u32 ImageSubsystem;         // 0xB4
    u32 ImageSubsystemMajorVersion; // 0xB8
    u32 ImageSubsystemMinorVersion; // 0xBC
};
static_assert(offsetof(Peb32, ImageBaseAddress) == 0x08);
static_assert(offsetof(Peb32, ProcessParameters) == 0x10);
static_assert(offsetof(Peb32, OSMajorVersion) == 0xA4);
static_assert(offsetof(Peb32, OSMinorVersion) == 0xA8);
static_assert(offsetof(Peb32, OSBuildNumber) == 0xAC);

struct Teb32 {
    u32 ExceptionList;          // 0x00
    u32 StackBase;              // 0x04
    u32 StackLimit;             // 0x08
    u32 SubSystemTib;           // 0x0C
    u32 FiberData;              // 0x10
    u32 ArbitraryUserPointer;   // 0x14
    u32 Self;                   // 0x18
    u32 EnvironmentPointer;     // 0x1C
    ClientId32 ClientId;        // 0x20
    u32 ActiveRpcHandle;        // 0x28
    u32 ThreadLocalStoragePointer; // 0x2C
    u32 ProcessEnvironmentBlock;// 0x30
    u32 LastErrorValue;         // 0x34
    u8 Pad38[0xC4 - 0x38];
    u32 CurrentLocale;          // 0xC4
};
static_assert(offsetof(Teb32, Self) == 0x18);
static_assert(offsetof(Teb32, ClientId) == 0x20);
static_assert(offsetof(Teb32, ProcessEnvironmentBlock) == 0x30);
static_assert(offsetof(Teb32, LastErrorValue) == 0x34);
static_assert(offsetof(Teb32, CurrentLocale) == 0xC4);

// ---- Runtime state & detection ----------------------------------------------------------------

bool active();
void set_active(bool on);

struct RootInfo {
    bool is_wp81 = false;
    u16 machine = 0;
    u16 os_major = 0;
    u16 os_minor = 0;
    u32 build = 0;
    std::string ntdll_path;
};

RootInfo detect_root(const std::string& root_dir);
std::string find_sys32_file_icase(const std::string& root_dir, const char* filename);

// ---- Thumb-2 ARMNT syscall scanner & dispatcher (syscall32.cpp) -------------------------------

int bind_syscalls_arm32(u64 image_base, const char* image_name);
void bind_manual_syscall32(u32 ssn, const char* name);
const char* syscall32_name(u32 ssn);
u64 syscall32_count();
u32 missing_syscall32_count();
void dump_syscall32_summary();

struct Arm32State {
    u32 r[16] = {};
    u32 cpsr = 0x30;  // USR mode (0x10) | Thumb (0x20)
    u32 fpscr = 0;
    u32 tpidrurw = 0; // TEB32
    u32 tpidruro = 0;
    u32 peb32 = 0;
    u32 teb32 = 0;
    u32 lr_at_syscall = 0;
    bool context_replaced = false;
    bool terminated = false;
    bool process_terminated = false;
    u32 exit_status = 0;
    u64 syscalls = 0;
    u64 faults = 0;
    std::string fault_reason;
    u32 fault_addr = 0;
    u32 fault_pc = 0;
};

u32 dispatch_syscall32(u32 ssn, u32* r, u32 sp, Arm32State& st);

// WP8.1 NT 6.3 32-bit win32k syscall handler (SSNs 0x1000..0x1FFF).
// Sets handled = true when the SSN is implemented.
NTSTATUS dispatch_win32k32(u32 ssn, const char* name, u32* r, u32 sp, Arm32State& st, bool& handled);

u32 last_guest_pc();
u32 last_ssn();
void set_last_guest_pc(u32 pc);
void set_last_ssn(u32 ssn);

using StatusHook = void (*)(const char* headline, const char* line);
void set_status_hook(StatusHook fn);
void notify_boot_status(const char* headline, const char* line);

// ---- Pure-ARM32 Dynarmic engine (engine32.cpp) ------------------------------------------------

// Executes Thumb-2/ARM32 code starting at st.r[15] until termination or unrecoverable fault.
// Returns 0 on clean termination, non-zero on fault.
int run_arm32_loop(Arm32State& st, u64 max_syscalls = 0);
// Re-entrantly invokes a 32-bit ARMNT callback on the current guest thread's JIT engine.
u32 call_arm32_callback(Arm32State& st, u32 fn_addr, u32 a0, u32 a1, u32 a2, u32 a3);
void invalidate_jit_cache();
u64 jit_cache_generation();
void request_stop();
void clear_stop();
bool stop_requested();

// ---- Process & PE32 ARMNT loader (process32.cpp) ----------------------------------------------

NTSTATUS setup_wp81_kusd(u32 build);
void init_wp81_csr(u32 build, bool with_api_port_standin);
bool wp81_has_api_port_standin();
u32 wp81_csr_server_base();
u32 wp81_csr_static_data();
NTSTATUS map_pe32_armnt(const std::string& host_path, u32& base_out, ImageInfo& info_out);
NTSTATUS alloc_guest32(u32& base, u32 size, u32 prot);
u32 load_file_guest32_ro(const std::string& path, u32* size_out = nullptr);
const std::string& wp81_root_dir();
void set_wp81_root_dir(const std::string& root_dir);
NTSTATUS setup_peb_teb_32(u32 image_base, const ImageInfo& img, u32 build,
                          const std::u16string& image_path, const std::u16string& cmdline,
                          u32& peb_out, u32& teb_out, u32& stack_top_out,
                          const std::string& root_dir = {},
                          const std::u16string& cwd_override = {},
                          const std::u16string& env_override = {},
                          u32 std_in = 0, u32 std_out = 0, u32 std_err = 0, u32 console_h = 0);

// ---- Entry points, threading & multi-process (boot81.cpp) -------------------------------------

void set_runtime_entry_info(u32 ntdll_base, u32 ldr_init_thunk, u32 rtl_user_thread_start, u32 peb32);
int wp81_live_threads();
NTSTATUS spawn_arm32_thread(u32 start_routine, u32 start_param, u32 stack_reserve, u32 create_flags,
                            u64* handle_out, u32* tid_out = nullptr, u32* teb_out = nullptr);
NTSTATUS spawn_wp81_child(u32 paccess, u32 taccess, u32 pflags, u32 tflags,
                          u32 pp_addr, u32 ci_addr, u32 al_addr,
                          u32 p_out_addr, u32 t_out_addr);

int run_selftest();
int probe_pe(const std::string& root_dir, const std::string& pe_path, const std::vector<std::string>& args);
[[noreturn]] void boot_wp81(const std::string& root_dir, const BootSpec& spec,
                            const std::string& session_socket = {},
                            const std::vector<std::string>& kernel_args = {});
[[noreturn]] void boot_wp81_child(const std::string& root_dir, const BootSpec& spec,
                                  const std::vector<std::string>& kernel_args = {});

}  // namespace pn::wp81
