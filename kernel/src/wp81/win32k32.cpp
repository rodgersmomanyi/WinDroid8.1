// WP8.1 NT 6.3 32-bit win32k syscall layer (SSNs 0x1000..0x1FFF).
//
// Structures and layouts verified directly from Lumia 930 WP8.1 (6.3.9651)
// gdi32.dll!ModerncoreGdiInit (0x4d502940), gdi32 DC lookup (0x4d501edc),
// minuser.dll!ModerncoreUserInit (0x10018134), and
// minuser.dll!SetProcessDpiAwarenessInternal (0x100181c4).
#include "wp81.hpp"

#include <ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "../log.hpp"
#include "../object.hpp"
#include "../syscall.hpp"
#include "../thread.hpp"
#include "../vm.hpp"

namespace pn::wp81 {

namespace {

// Lumia 930 native panel geometry.
constexpr i32 kScreenW = 1080;
constexpr i32 kScreenH = 1920;

// GDI shared region: [0..0x10000) is 0x1000 * 16-byte GDI_TABLE_ENTRY32;
// [0x100000..0x110000) is GDI_SHARED_MEMORY (gdi32 adds 0x100000 to PEB32+0x94).
constexpr u32 kGdiMaxHandles = 0x1000u;
constexpr u32 kGdiEntrySize = 16u;
constexpr u32 kGdiRegionSize = 0x110000u;
constexpr u32 kGdiAttrSize = 0x200u;
constexpr u32 kGdiAttrPoolCount = 64u;
constexpr u32 kGdiAttrPoolBytes = kGdiAttrSize * kGdiAttrPoolCount;
constexpr u8 kGdiTypeDC = 1u;

// MinUser shared memory structures (32-bit).
constexpr u32 kServerInfoSize = 0x4000u;
constexpr u32 kUserMaxHandles = 0x1000u;
constexpr u32 kHandleEntry32Size = 12u;
constexpr u32 kHandleTableBytes = kUserMaxHandles * kHandleEntry32Size;
constexpr u32 kDispInfoSize = 0x1000u;
constexpr u32 kMonitorOffset = 0x100u;
constexpr u32 kMonitorRectOffset = 0x200u;
constexpr u32 kUserConnectSize = 0x120u;

i32 sys_metric32(int i) {
    const i32 w = kScreenW, h = kScreenH;
    switch (i) {
        case 0: case 16: case 78: return w;
        case 1: case 79: return h;
        case 17: return h - 23;
        case 2: case 3: case 9: case 10: case 20: case 21: return 17;
        case 4: case 51: return 23;
        case 5: case 6: case 83: case 84: return 1;
        case 7: case 8: return 3;
        case 11: case 12: case 13: case 14: return 32;
        case 15: return 20;
        case 19: case 75: case 80: case 81: return 1;
        case 28: case 34: return 136;
        case 29: case 35: return 39;
        case 30: return 36;
        case 31: return 22;
        case 32: case 33: return 4;
        case 36: case 37: case 68: case 69: return 4;
        case 38: case 39: return 75;
        case 43: return 3;
        case 45: case 46: return 2;
        case 47: case 57: return 160;
        case 48: case 58: return 28;
        case 49: case 50: return 16;
        case 52: case 53: case 54: case 55: return 22;
        case 56: return 8;
        case 59: return w + 26;
        case 60: return h + 26;
        case 61: return w + 16;
        case 62: return h + 16;
        case 63: return 3;
        case 71: case 72: return 15;
        case 92: return 4;
        default: return 0;
    }
}

struct Win32k32State {
    std::mutex mu;
    u32 gdi_table = 0;
    u32 gdi_next_idx = 1u;
    u32 gdi_reuse = 1u;
    u32 gdi_attr_pool = 0;
    u32 gdi_attr_used = 0;

    u32 psi32 = 0;
    u32 ahe_list32 = 0;
    u32 disp_info32 = 0;
    u32 dpi_awareness = 0;
    u32 compositor_port = 0;
    u32 session_port = 0;
    u32 dcomp_event = 0;
    u32 dcomp_conn = 0;
    u32 dcomp_next_synth = 0x00010000u;
    std::atomic<u64> dcomp_frame_id{1};
    std::atomic<u64> next_bind_id{1};
    std::atomic<u32> next_res_id{1};
    std::atomic<u32> dcomp_batch_id{1};
    std::shared_ptr<Event> tm_event;
    u32 tm_section_handle = 0;
    std::deque<u32> dcomp_batches;
    u32 dcomp_node_pool = 0;
    u32 dcomp_node_next = 0;
    u32 dcomp_next_chan_id = 1u;
    std::unordered_map<u32, u32> dcomp_chan_ids;
};

u32 alloc_dcomp_node_locked(Win32k32State& s) {
    if (!s.dcomp_node_pool) {
        u32 base = 0;
        if (!nt_success(alloc_guest32(base, 256u * 0x28u, PAGE_READWRITE))) return 0;
        s.dcomp_node_pool = base;
    }
    const u32 slot = s.dcomp_node_next++ & 255u;
    const u32 addr = s.dcomp_node_pool + slot * 0x28u;
    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), 0, 0x28u);
    return addr;
}

Win32k32State& state() {
    static Win32k32State s;
    return s;
}

bool is_writable32(u32 addr, u32 len) {
    if (addr == 0 || addr >= kWp81MaxUserAddress) return false;
    if (static_cast<u64>(addr) + len > kWp81MaxUserAddress) return false;
    return AddressSpace::get().writable(addr, len);
}

bool is_readable32(u32 addr, u32 len) {
    if (addr == 0 || addr >= kWp81MaxUserAddress) return false;
    if (static_cast<u64>(addr) + len > kWp81MaxUserAddress) return false;
    return AddressSpace::get().readable(addr, len);
}

u32 read_u32(u32 addr) {
    u32 v = 0;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), 4);
    return v;
}

u64 read_u64(u32 addr) {
    u64 v = 0;
    std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), 8);
    return v;
}

u8 read_u8(u32 addr) {
    return *reinterpret_cast<const u8*>(static_cast<uintptr_t>(addr));
}

void write_u32(u32 addr, u32 v) {
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 4);
}

void write_u64(u32 addr, u64 v) {
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 8);
}

void write_u16(u32 addr, u16 v) {
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 2);
}

void write_u8(u32 addr, u8 v) {
    *reinterpret_cast<u8*>(static_cast<uintptr_t>(addr)) = v;
}

void write_i32(u32 addr, i32 v) {
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 4);
}

void write_u16_str(u32 addr, const char16_t* s, size_t max_chars) {
    if (max_chars == 0) return;
    size_t i = 0;
    while (i + 1 < max_chars && s[i]) {
        write_u16(addr + static_cast<u32>(i * 2), static_cast<u16>(s[i]));
        ++i;
    }
    write_u16(addr + static_cast<u32>(i * 2), 0u);
}

NTSTATUS call_win32k64(const char* name, std::initializer_list<u64> args) {
    Handler fn = find_syscall_handler(name);
    if (!fn) return st::NOT_IMPLEMENTED;
    ucontext_t uc{};
    size_t i = 0;
    for (u64 v : args) {
        if (i < 8) uc.uc_mcontext.regs[i++] = v;
    }
    Call c{&uc, t_self};
    return static_cast<NTSTATUS>(fn(c));
}

u64 stack_arg32(u32 sp, u32 idx) {
    const u32 addr = sp + idx * 4u;
    return is_readable32(addr, 4) ? static_cast<u64>(read_u32(addr)) : 0ull;
}

// Helper for 64-bit host buffers passed into NtGdiDdDDI* thunks.
template <typename T>
void put_field(u8* buf, size_t off, T v) {
    std::memcpy(buf + off, &v, sizeof(T));
}

template <typename T>
T get_field(const u8* buf, size_t off) {
    T v{};
    std::memcpy(&v, buf + off, sizeof(T));
    return v;
}

u32 current_pid32() {
    const u64 p = process().pid ? process().pid : static_cast<u64>(getpid()) * 8u;
    return static_cast<u32>(p) & ~3u;
}

// Allocates the 32-bit GDI handle table + shared region once and publishes it at PEB32+0x94.
u32 ensure_gdi_table_locked(Win32k32State& s, Arm32State& st) {
    if (!s.gdi_table) {
        u32 base = 0;
        if (!nt_success(alloc_guest32(base, kGdiRegionSize, PAGE_READWRITE))) {
            PN_INFO("[wp81-w32k] failed to allocate GdiSharedHandleTable (%u bytes)", kGdiRegionSize);
            return 0;
        }
        std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(base)), 0, kGdiRegionSize);
        s.gdi_table = base;
        PN_INFO("[wp81-w32k] initialized GdiSharedHandleTable at 0x%08x (size=0x%x)", base, kGdiRegionSize);
    }
    if (st.peb32 && is_writable32(st.peb32 + 0x94u, 4)) {
        write_u32(st.peb32 + 0x94u, s.gdi_table);
    }
    return s.gdi_table;
}

u32 alloc_gdi_attr_locked(Win32k32State& s) {
    if (!s.gdi_attr_pool || s.gdi_attr_used + kGdiAttrSize > kGdiAttrPoolBytes) {
        u32 pool = 0;
        if (!nt_success(alloc_guest32(pool, kGdiAttrPoolBytes, PAGE_READWRITE))) {
            return 0;
        }
        std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(pool)), 0, kGdiAttrPoolBytes);
        s.gdi_attr_pool = pool;
        s.gdi_attr_used = 0;
    }
    const u32 addr = s.gdi_attr_pool + s.gdi_attr_used;
    s.gdi_attr_used += kGdiAttrSize;
    return addr;
}

u32 alloc_gdi_dc_locked(Win32k32State& s, Arm32State& st) {
    const u32 table = ensure_gdi_table_locked(s, st);
    if (!table || s.gdi_next_idx >= kGdiMaxHandles) return 0;
    const u32 idx = s.gdi_next_idx++;
    const u8 reuse = static_cast<u8>((s.gdi_reuse++ & 0x7Fu) | 1u);
    const u16 full_unique = static_cast<u16>((u16(reuse) << 8) | kGdiTypeDC);
    const u32 attr = alloc_gdi_attr_locked(s);

    const u32 entry = table + idx * kGdiEntrySize;
    write_u32(entry + 0x00u, 0u);             // pKernelInfo
    write_u32(entry + 0x04u, current_pid32()); // ProcessId (masked with ~3u)
    write_u16(entry + 0x08u, full_unique);    // FullUnique
    write_u8(entry + 0x0Au, kGdiTypeDC);      // Type (LO_DC_TYPE = 1)
    write_u8(entry + 0x0Bu, 0u);              // Flags
    write_u32(entry + 0x0Cu, attr);           // pUserInfo

    return idx | (static_cast<u32>(full_unique) << 16);
}

bool ensure_user_shared_locked(Win32k32State& s, Arm32State& st) {
    if (!ensure_gdi_table_locked(s, st)) return false;
    if (s.psi32) return true;

    const u32 total = kServerInfoSize + kHandleTableBytes + kDispInfoSize;
    u32 base = 0;
    if (!nt_success(alloc_guest32(base, total, PAGE_READWRITE))) {
        PN_INFO("[wp81-w32k] failed to allocate MinUser shared region (%u bytes)", total);
        return false;
    }
    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(base)), 0, total);
    s.psi32 = base;
    s.ahe_list32 = base + kServerInfoSize;
    s.disp_info32 = base + kServerInfoSize + kHandleTableBytes;

    // Minimal SERVERINFO32 header.
    write_u32(s.psi32 + 0x00u, 0u);               // dwSRVIFlags
    write_u32(s.psi32 + 0x04u, kUserMaxHandles);  // cHandleEntries
    // Populate MinUser's 3 aiSysMet tables (97 i32s each starting at psi+0x5D0).
    for (int table = 0; table < 3; ++table) {
        for (int i = 0; i < 96; ++i) {
            write_i32(s.psi32 + 0x5D0u + 4u * (97u * static_cast<u32>(table) + static_cast<u32>(i)),
                      sys_metric32(i));
        }
    }

    // Populate primary MONITOR32 inside DISPLAYINFO32 (1080x1920 Lumia 930 panel).
    // Offsets verified from Lumia 930 minuser.dll!GetMonitorInfoW (0x10017bd4..0x10017d36).
    const u32 mon = s.disp_info32 + kMonitorOffset;
    write_u32(mon + 0x00u, 0x00010001u);  // hMonitor
    for (u32 off : {0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0x60u}) {
        write_i32(mon + off + 0u, 0);
        write_i32(mon + off + 4u, 0);
        write_i32(mon + off + 8u, kScreenW);
        write_i32(mon + off + 12u, kScreenH);
    }
    write_u16(mon + 0x70u, 96u);  // dpiX
    write_u16(mon + 0x72u, 96u);  // dpiY

    // Primary monitor RECT for EnumDisplayMonitors callback (outside callback stack).
    const u32 mon_rect = s.disp_info32 + kMonitorRectOffset;
    write_i32(mon_rect + 0u, 0);
    write_i32(mon_rect + 4u, 0);
    write_i32(mon_rect + 8u, kScreenW);
    write_i32(mon_rect + 12u, kScreenH);

    // Register HMONITOR = 0x00010001 in aheList[1] (TYPE_MONITOR = 12, wUniq = 1).
    const u32 he = s.ahe_list32 + kHandleEntry32Size;
    write_u32(he + 0x00u, mon);   // phead
    write_u32(he + 0x04u, 0u);    // pOwner
    write_u8(he + 0x08u, 0x0Cu);  // bType = TYPE_MONITOR
    write_u8(he + 0x09u, 0u);     // bFlags
    write_u16(he + 0x0Au, 1u);    // wUniq

    // DISPLAYINFO32 header: cMonitors, pMonitorPrimary (+0x04 and +0x30), pMonitorFirst.
    write_u32(s.disp_info32 + 0x00u, 1u);
    write_u32(s.disp_info32 + 0x04u, mon);
    write_u32(s.disp_info32 + 0x08u, mon);
    write_u32(s.disp_info32 + 0x30u, mon);  // minuser.dll!GetMonitorInfoW reads [dispInfo+0x30]

    PN_INFO("[wp81-w32k] initialized MinUser shared memory: psi=0x%08x aheList=0x%08x dispInfo=0x%08x (%dx%d)",
            s.psi32, s.ahe_list32, s.disp_info32, kScreenW, kScreenH);
    return true;
}

}  // namespace

NTSTATUS dispatch_win32k32(u32 ssn, const char* /*name*/, u32* r, u32 sp, Arm32State& st, bool& handled) {
    handled = false;
    Win32k32State& s = state();

    switch (ssn) {
        case 0x1000u: {  // NtUserGetThreadState(routine)
            handled = true;
            if (r[0] == 14u) return t_self ? static_cast<u32>(t_self->tid) : 4u;
            return 0u;
        }
        case 0x1005u: {  // NtGdiDeleteObjectApp(HGDIOBJ) -> BOOL
            handled = true;
            std::lock_guard<std::mutex> lk(s.mu);
            if (s.gdi_table) {
                const u32 idx = r[0] & 0xFFFFu;
                if (idx > 0 && idx < kGdiMaxHandles) {
                    const u32 entry = s.gdi_table + idx * kGdiEntrySize;
                    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(entry)), 0, kGdiEntrySize);
                }
            }
            return 1u;
        }
        case 0x1006u: {  // NtUserCallTwoParam(a, b, routine)
            handled = true;
            switch (r[2]) {
                case 3u:  // GetMonitorInfoW device name (WCHAR[32])
                    if (is_writable32(r[1], 64u)) {
                        std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(r[1])), 0, 64u);
                        write_u16_str(r[1], u"\\\\.\\DISPLAY1", 32u);
                    }
                    return 1u;
                case 4u:  // RegisterLogonProcess
                    return 1u;
                case 5u:  // GetThreadDpiAwarenessContext
                    return 0x10u;
                default:
                    return 0u;
            }
        }
        case 0x1009u: {  // NtUserSystemParametersInfo(action, uiParam, pvParam, fWinIni) -> BOOL
            handled = true;
            const u32 action = r[0];
            const u32 pv = r[2];
            switch (action) {
                case 0x30u:  // SPI_GETWORKAREA
                    if (pv && is_writable32(pv, 16u)) {
                        write_i32(pv + 0u, 0);
                        write_i32(pv + 4u, 0);
                        write_i32(pv + 8u, kScreenW);
                        write_i32(pv + 12u, kScreenH);
                    }
                    return 1u;
                case 0x42u:  // SPI_GETHIGHCONTRAST (32-bit HIGHCONTRASTW = 12 bytes)
                    if (!pv || !is_writable32(pv, 12u)) return 0u;
                    write_u32(pv + 4u, 0x7Eu);
                    write_u32(pv + 8u, 0u);
                    return 1u;
                case 0x4au:  // SPI_GETFONTSMOOTHING
                    if (pv && is_writable32(pv, 4u)) write_u32(pv, 1u);
                    return 1u;
                case 0x59u:  // SPI_GETDEFAULTINPUTLANG (32-bit HKL = 4 bytes)
                    if (pv && is_writable32(pv, 4u)) write_u32(pv, 0x04090409u);
                    return 1u;
                default:
                    return call_win32k64("NtUserSystemParametersInfo", {
                        static_cast<u64>(r[0]),
                        static_cast<u64>(r[1]),
                        static_cast<u64>(r[2]),
                        static_cast<u64>(r[3]),
                    });
            }
        }
        case 0x100bu: {  // NtUserEnumDisplayMonitors(hdc, lprcClip, lpfnEnum, dwData) -> BOOL
            handled = true;
            if (!r[2]) return 0u;
            if (r[1] && is_readable32(r[1], 16u)) {
                i32 rc[4]{};
                std::memcpy(rc, reinterpret_cast<const void*>(static_cast<uintptr_t>(r[1])), sizeof(rc));
                if (std::max(rc[0], 0) >= std::min(rc[2], kScreenW) ||
                    std::max(rc[1], 0) >= std::min(rc[3], kScreenH)) {
                    return 1u;
                }
            }
            u32 rect_addr = 0u;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                if (!ensure_user_shared_locked(s, st)) return 0u;
                rect_addr = s.disp_info32 + kMonitorRectOffset;
            }
            const u32 cb_ret = call_arm32_callback(st, r[2], 0x00010001u, r[0], rect_addr, r[3]);
            static std::atomic<u32> s_enum_mon_logs{0};
            if (s_enum_mon_logs.fetch_add(1, std::memory_order_relaxed) < 5u) {
                PN_INFO("[wp81-w32k] NtUserEnumDisplayMonitors(cb=0x%08x data=0x%08x) -> cb_ret=%u",
                        r[2], r[3], cb_ret);
            }
            return 1u;
        }
        case 0x1011u: {  // NtGdiOpenDCW (returns HDC)
            handled = true;
            std::lock_guard<std::mutex> lk(s.mu);
            const u32 hdc = alloc_gdi_dc_locked(s, st);
            PN_INFO("[wp81-w32k] NtGdiOpenDCW -> hdc=0x%08x", hdc);
            return hdc;
        }
        case 0x1012u: {  // NtUserEnumDisplayDevices(pustrDev, iDevNum, lpDisplayDevice, dwFlags) -> NTSTATUS
            handled = true;
            if (r[1] != 0u) return 0xC0000001u;  // STATUS_UNSUCCESSFUL: end of device enumeration
            bool monitor = false;
            if (r[0] && is_readable32(r[0], sizeof(UnicodeString32))) {
                u16 len = 0;
                std::memcpy(&len, reinterpret_cast<const void*>(static_cast<uintptr_t>(r[0])), 2);
                monitor = (len > 0u);
            }
            const u32 dd = r[2];
            if (!is_writable32(dd, 4u)) return st::ACCESS_VIOLATION;
            u32 cb = read_u32(dd);
            if (cb < 0x44u) cb = 0x348u;
            if (cb > 0x348u) cb = 0x348u;
            if (!is_writable32(dd, cb)) return st::ACCESS_VIOLATION;
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(dd + 4u)), 0, cb - 4u);
            write_u16_str(dd + 0x004u, monitor ? u"\\\\.\\DISPLAY1\\Monitor0" : u"\\\\.\\DISPLAY1", 32u);
            if (cb >= 0x144u) {
                write_u16_str(dd + 0x044u, monitor ? u"Generic PnP Monitor" : u"Microsoft Basic Render Driver", 128u);
            }
            if (cb >= 0x148u) {
                write_u32(dd + 0x144u, monitor ? 3u : 0x00800005u);  // ACTIVE|ATTACHED vs WDDM|ATTACHED_TO_DESKTOP|PRIMARY_DEVICE
            }
            if (cb >= 0x248u) {
                const char16_t* id = !monitor ? u"ROOT\\DISPLAY"
                                   : (r[3] & 1u) ? u"\\\\?\\DISPLAY#PNT0001#1&0&0#{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7}"
                                                 : u"MONITOR\\Default_Monitor";
                write_u16_str(dd + 0x148u, id, 128u);
            }
            if (cb >= 0x348u) {
                write_u16_str(dd + 0x248u, u"", 128u);
            }
            return st::SUCCESS;
        }
        case 0x1014u: {  // NtUserEnumDisplaySettings(pustrDev, iModeNum, lpDevMode, dwFlags) -> NTSTATUS
            handled = true;
            const u32 mode_num = r[1];
            const u32 dm = r[2];
            if (mode_num != 0xFFFFFFFFu && mode_num != 0xFFFFFFFEu && mode_num != 0u) {
                return 0xC0000001u;  // STATUS_UNSUCCESSFUL: end of mode enumeration
            }
            if (!is_writable32(dm, 0xDCu)) {
                return st::ACCESS_VIOLATION;
            }
            write_u16(dm + 0x44u, 0xDCu);          // dmSize = 220
            write_u32(dm + 0x48u, 0x005C0080u);    // DM_DISPLAYORIENTATION | DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY
            write_u32(dm + 0x54u, 0u);             // dmDisplayOrientation = 0
            write_u32(dm + 0xA8u, 32u);            // dmBitsPerPel
            write_u32(dm + 0xACu, static_cast<u32>(kScreenW));  // dmPelsWidth
            write_u32(dm + 0xB0u, static_cast<u32>(kScreenH));  // dmPelsHeight
            write_u32(dm + 0xB4u, 0u);             // dmDisplayFlags
            write_u32(dm + 0xB8u, 60u);            // dmDisplayFrequency
            return st::SUCCESS;
        }
        case 0x1015u: {  // NtBindCompositionSurface(hSurface, hD3DRes, pBindInfo_0x320, pBindIdOut_u64) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[3], 8u)) return st::ACCESS_VIOLATION;
            write_u64(r[3], s.next_bind_id.fetch_add(1, std::memory_order_relaxed));
            return st::SUCCESS;
        }
        case 0x1018u: {  // NtCreateCompositionSurfaceHandle(pSecAttr, desiredAccess, phSurfaceOut) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[2], 4u)) return st::ACCESS_VIOLATION;
            u32 h_surf = 0;
            if (t_self) {
                auto obj = std::make_shared<Generic>(ObjType::Composition);
                obj->kind = "wp81_comp_surface";
                h_surf = static_cast<u32>(handles().insert(std::move(obj), 0x1FFFFFu));
            } else {
                std::lock_guard<std::mutex> lk(s.mu);
                h_surf = s.dcomp_next_synth++;
            }
            write_u32(r[2], h_surf);
            return st::SUCCESS;
        }
        case 0x101bu: {  // NtDCompositionBeginFrame(hConn, pStats, pFrameIdOut) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[2], 8u)) return st::ACCESS_VIOLATION;
            const u64 fid = s.dcomp_frame_id.fetch_add(1, std::memory_order_relaxed);
            write_u64(r[2], fid);
            static std::atomic<u32> s_bf_logs{0};
            if (s_bf_logs.fetch_add(1, std::memory_order_relaxed) < 5u) {
                PN_INFO("[wp81-w32k] NtDCompositionBeginFrame(conn=0x%08x) -> fid=%llu",
                        r[0], static_cast<unsigned long long>(fid));
            }
            return st::SUCCESS;
        }
        case 0x101cu: {  // NtDCompositionCommitChannel(hChannel, pBatchIdOut_opt, pOutEnqueued_u8, bWait) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[2], 1u)) return st::ACCESS_VIOLATION;
            const u32 bid = s.dcomp_batch_id.fetch_add(1, std::memory_order_relaxed);
            if (r[1] && is_writable32(r[1], 4u)) write_u32(r[1], bid);
            write_u8(r[2], 1u);
            if (bid <= 8u) {
                PN_INFO("[wp81-w32k] NtDCompositionCommitChannel(chan=0x%08x wait=%u) -> bid=%u", r[0], r[3], bid);
            }
            return st::SUCCESS;
        }
        case 0x101du: { // NtDCompositionConfirmFrame
            handled = true;
            static std::atomic<u32> s_cf_logs{0};
            if (s_cf_logs.fetch_add(1, std::memory_order_relaxed) < 5u) {
                PN_INFO("[wp81-w32k] NtDCompositionConfirmFrame(conn=0x%08x)", r[0]);
            }
            return st::SUCCESS;
        }
        case 0x1027u:  // NtDCompositionDiscardFrame
        case 0x102au:  // NtDCompositionEnableMMCSS
        case 0x1039u: { // NtDCompositionRetireFrame
            handled = true;
            return st::SUCCESS;
        }
        case 0x101fu: {  // NtDCompositionCreateSharedVisualHandle(hChannel, resId, flags, phOut) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[3], 4u)) return st::ACCESS_VIOLATION;
            u32 h_vis = 0;
            if (t_self) {
                auto obj = std::make_shared<Generic>(ObjType::Composition);
                obj->kind = "wp81_dcomp_visual";
                h_vis = static_cast<u32>(handles().insert(std::move(obj), 0x1FFFFFu));
            } else {
                std::lock_guard<std::mutex> lk(s.mu);
                h_vis = s.dcomp_next_synth++;
            }
            write_u32(r[3], h_vis);
            return st::SUCCESS;
        }
        case 0x1020u: {  // NtDCompositionCreateChannel(PHANDLE phChannelOut) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[0], 4u)) return st::ACCESS_VIOLATION;
            u32 h_chan = 0;
            if (t_self) {
                auto obj = std::make_shared<Generic>(ObjType::Composition);
                obj->kind = "wp81_dcomp_chan";
                h_chan = static_cast<u32>(handles().insert(std::move(obj), 0x1FFFFFu));
            } else {
                std::lock_guard<std::mutex> lk(s.mu);
                h_chan = s.dcomp_next_synth++;
            }
            write_u32(r[0], h_chan);
            static std::atomic<u32> s_cc_logs{0};
            if (s_cc_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
                PN_INFO("[wp81-w32k] NtDCompositionCreateChannel -> chan=0x%08x", h_chan);
            }
            return st::SUCCESS;
        }
        case 0x1023u: {  // NtDCompositionCreateResource(hChannel, resType, bShared, pResIdOut_u32) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[3], 4u)) return st::ACCESS_VIOLATION;
            write_u32(r[3], s.next_res_id.fetch_add(1, std::memory_order_relaxed));
            return st::SUCCESS;
        }
        case 0x1024u: {  // NtDCompositionCurrentBatchId(hChannel, bConfirmed, pBatchIdOut_u32) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[2], 4u)) return st::ACCESS_VIOLATION;
            write_u32(r[2], s.dcomp_batch_id.load(std::memory_order_relaxed));
            return st::SUCCESS;
        }
        case 0x102du:  // NtDCompositionGetFrameLegacyTokens(pFrameId, pCountOut, pMoreOut, ...)
        case 0x102fu: { // NtDCompositionGetFrameSurfaceUpdates(pFrameId, pCountOut, pMoreOut, ...)
            handled = true;
            if (r[1] && is_writable32(r[1], 4u)) write_u32(r[1], 0u);
            if (r[2] && is_writable32(r[2], 4u)) write_u32(r[2], 0u);
            return st::SUCCESS;
        }
        case 0x1021u: {  // NtDCompositionCreateConnection(HANDLE hEvent, PHANDLE phConnection) -> NTSTATUS
            handled = true;
            const u32 h_event = r[0];
            const u32 out_ptr = r[1];
            if (!is_writable32(out_ptr, 4)) {
                return st::ACCESS_VIOLATION;
            }
            u32 h_conn = 0;
            if (t_self) {
                auto obj = std::make_shared<Generic>(ObjType::Composition);
                obj->kind = "wp81_dcomp_conn";
                h_conn = static_cast<u32>(handles().insert(std::move(obj), 0x1FFFFFu));
            } else {
                std::lock_guard<std::mutex> lk(s.mu);
                h_conn = s.dcomp_next_synth++;
            }
            {
                std::lock_guard<std::mutex> lk(s.mu);
                s.dcomp_event = h_event;
                s.dcomp_conn = h_conn;
            }
            write_u32(out_ptr, h_conn);
            PN_INFO("[wp81-w32k] NtDCompositionCreateConnection(event=0x%08x) -> conn=0x%08x", h_event, h_conn);
            return st::SUCCESS;
        }
        case 0x1022u: {  // NtDCompositionCreateDwmChannel(PHANDLE phChannel) -> NTSTATUS
            handled = true;
            const u32 out_ptr = r[0];
            if (!is_writable32(out_ptr, 4)) {
                return st::ACCESS_VIOLATION;
            }
            u32 h_chan = 0;
            if (t_self) {
                auto obj = std::make_shared<Generic>(ObjType::Composition);
                obj->kind = "wp81_dcomp_chan";
                h_chan = static_cast<u32>(handles().insert(std::move(obj), 0x1FFFFFu));
            } else {
                std::lock_guard<std::mutex> lk(s.mu);
                h_chan = s.dcomp_next_synth++;
            }
            u32 chan_id = 0;
            u32 node = 0;
            u32 h_ev = 0;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                chan_id = s.dcomp_next_chan_id++;
                s.dcomp_chan_ids[h_chan] = chan_id;
                node = alloc_dcomp_node_locked(s);
                if (node) {
                    write_u32(node + 0x00u, 5u);       // OpenChannel
                    write_u32(node + 0x04u, 0x28u);    // Size
                    write_u32(node + 0x08u, 0u);       // pNext
                    write_u32(node + 0x10u, chan_id);  // ChannelId
                    write_u32(node + 0x14u, 0u);       // PartitionId (0 = default CComposition)
                    s.dcomp_batches.push_back(node);
                }
                h_ev = s.dcomp_event;
            }
            if (h_ev) {
                call_win32k64("NtSetEvent", {static_cast<u64>(h_ev), 0ull});
            }
            write_u32(out_ptr, h_chan);
            PN_INFO("[wp81-w32k] NtDCompositionCreateDwmChannel -> chan=0x%08x (id=%u node=0x%08x)",
                    h_chan, chan_id, node);
            return st::SUCCESS;
        }
        case 0x1025u: {  // NtDCompositionDestroyChannel(HANDLE hChannel) -> NTSTATUS
            handled = true;
            const u32 h_chan = r[0];
            if (t_self && h_chan) {
                handles().close(h_chan);
            }
            u32 h_ev = 0;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                auto it = s.dcomp_chan_ids.find(h_chan);
                if (it != s.dcomp_chan_ids.end()) {
                    const u32 chan_id = it->second;
                    s.dcomp_chan_ids.erase(it);
                    if (u32 node = alloc_dcomp_node_locked(s)) {
                        write_u32(node + 0x00u, 6u);       // CloseChannel
                        write_u32(node + 0x04u, 0x28u);    // Size
                        write_u32(node + 0x10u, chan_id);  // ChannelId
                        s.dcomp_batches.push_back(node);
                    }
                    h_ev = s.dcomp_event;
                }
            }
            if (h_ev) {
                call_win32k64("NtSetEvent", {static_cast<u64>(h_ev), 0ull});
            }
            PN_INFO("[wp81-w32k] NtDCompositionDestroyChannel(chan=0x%08x) -> 0", h_chan);
            return st::SUCCESS;
        }
        case 0x1026u: {  // NtDCompositionDestroyConnection(HANDLE hConnection) -> NTSTATUS
            handled = true;
            const u32 h_conn = r[0];
            if (t_self && h_conn) {
                handles().close(h_conn);
            }
            {
                std::lock_guard<std::mutex> lk(s.mu);
                if (s.dcomp_conn == h_conn) s.dcomp_conn = 0;
            }
            PN_INFO("[wp81-w32k] NtDCompositionDestroyConnection(conn=0x%08x) -> 0", h_conn);
            return st::SUCCESS;
        }
        case 0x102bu: {  // NtDCompositionGetConnectionBatch(HANDLE hConn, const u64* pFrameId, PVOID* ppBatchOut) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[2], 4u)) return st::ACCESS_VIOLATION;
            u32 node = 0u;
            u32 h_ev = 0u;
            bool more = false;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                if (!s.dcomp_batches.empty()) {
                    node = s.dcomp_batches.front();
                    s.dcomp_batches.pop_front();
                }
                more = !s.dcomp_batches.empty();
                h_ev = s.dcomp_event;
            }
            write_u32(r[2], node);
            if (node) {
                static std::atomic<u32> s_got{0};
                const u32 n = s_got.fetch_add(1, std::memory_order_relaxed);
                if (n < 15u) {
                    const u32 btype = is_readable32(node, 4u) ? read_u32(node) : 0u;
                    PN_INFO("[wp81-w32k] NtDCompositionGetConnectionBatch(conn=0x%08x) #%u -> node=0x%08x type=%u (more=%d)",
                            r[0], n + 1u, node, btype, more ? 1 : 0);
                }
                if (more && h_ev) {
                    call_win32k64("NtSetEvent", {static_cast<u64>(h_ev), 0ull});
                }
            }
            return st::SUCCESS;
        }
        case 0x1045u: {  // NtDCompositionSubmitDWMBatch(HANDLE hChannel, PVOID pBatch) -> NTSTATUS
            handled = true;
            const u32 h_chan = r[0];
            const u32 batch = r[1];
            u32 chan_id = 1u;
            u32 node = 0u;
            u32 h_ev = 0u;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                auto it = s.dcomp_chan_ids.find(h_chan);
                if (it != s.dcomp_chan_ids.end()) chan_id = it->second;
                node = alloc_dcomp_node_locked(s);
                if (node) {
                    write_u32(node + 0x00u, 8u);       // DwmBatch (direct CBatch*)
                    write_u32(node + 0x04u, 0x28u);    // Size
                    write_u32(node + 0x08u, 0u);       // pNext
                    write_u32(node + 0x10u, chan_id);  // ChannelId
                    write_u32(node + 0x18u, batch);    // pUserBatch (untouched)
                    s.dcomp_batches.push_back(node);
                }
                h_ev = s.dcomp_event;
            }
            s.dcomp_batch_id.fetch_add(1, std::memory_order_relaxed);
            if (h_ev) {
                call_win32k64("NtSetEvent", {static_cast<u64>(h_ev), 0ull});
            }
            static std::atomic<u32> s_batches{0};
            const u32 n = s_batches.fetch_add(1, std::memory_order_relaxed);
            if (n < 10u) {
                PN_INFO("[wp81-w32k] NtDCompositionSubmitDWMBatch(chan=0x%08x id=%u batch=0x%08x node=0x%08x ev=0x%08x) #%u -> 0",
                        h_chan, chan_id, batch, node, h_ev, n + 1u);
            }
            return st::SUCCESS;
        }
        // ---- D3DKMT 32->64 graphics kernel thunks (Lumia 930 WP8.1 gdi32.dll SSNs) ----
        case 0x1052u: {  // D3DKMTAcquireKeyedMutex
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x20u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x20]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u64>(b64, 0x08, read_u64(p + 0x08));
            put_field<u64>(b64, 0x10, static_cast<u64>(read_u32(p + 0x10)));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIAcquireKeyedMutex", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) write_u64(p + 0x18, get_field<u64>(b64, 0x18));
            return s;
        }
        case 0x1053u: {  // D3DKMTAcquireKeyedMutex2
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x28u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x30]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u64>(b64, 0x08, read_u64(p + 0x08));
            put_field<u64>(b64, 0x10, static_cast<u64>(read_u32(p + 0x10)));
            put_field<u64>(b64, 0x20, static_cast<u64>(read_u32(p + 0x20)));
            put_field<u32>(b64, 0x28, read_u32(p + 0x24));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIAcquireKeyedMutex2", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) write_u64(p + 0x18, get_field<u64>(b64, 0x18));
            return s;
        }
        case 0x1056u:  // D3DKMTCheckMonitorPowerState
        case 0x1059u:  // D3DKMTCheckSharedResourceAccess
        case 0x105au:  // D3DKMTCheckVidPnExclusiveOwnership
        case 0x10a1u:  // D3DKMTReleaseProcessVidPnSourceOwners
        case 0x10a6u:  // D3DKMTSetDisplayMode
        case 0x10acu:  // D3DKMTSetVidPnSourceOwner
        case 0x10adu: { // D3DKMTSetVidPnSourceOwner1
            handled = true;
            if (!r[0]) return st::INVALID_PARAMETER;
            return st::SUCCESS;
        }
        case 0x105bu: {  // D3DKMTCloseAdapter
            handled = true;
            return call_win32k64("NtGdiDdDDICloseAdapter", {r[0]});
        }
        case 0x105cu: {  // D3DKMTConfigureSharedResource
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x14u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x20]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));
            put_field<u8>(b64, 0x08, read_u8(p + 0x08));
            const u32 hp32 = read_u32(p + 0x0C);
            put_field<u64>(b64, 0x10, hp32 == 0xFFFFFFFFu ? ~0ull : static_cast<u64>(hp32));
            put_field<u8>(b64, 0x18, read_u8(p + 0x10));
            return call_win32k64("NtGdiDdDDIConfigureSharedResource", {reinterpret_cast<u64>(b64)});
        }
        case 0x105du: {  // D3DKMTCreateAllocation2
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x28u)) return st::ACCESS_VIOLATION;
            const u32 num = read_u32(p + 0x1C);
            const u32 infos32 = read_u32(p + 0x20);
            if (num > 4096u) return st::INVALID_PARAMETER;
            if (num > 0 && !is_writable32(infos32, num * 0x38u)) return st::ACCESS_VIOLATION;
            std::vector<u8> infos64(static_cast<size_t>(num) * 0x28u, 0);
            for (u32 i = 0; i < num; ++i) {
                const u32 src = infos32 + i * 0x38u;
                u8* dst = infos64.data() + static_cast<size_t>(i) * 0x28u;
                put_field<u32>(dst, 0x00, read_u32(src + 0x00));
                put_field<u64>(dst, 0x08, static_cast<u64>(read_u32(src + 0x04)));
                put_field<u64>(dst, 0x10, static_cast<u64>(read_u32(src + 0x08)));
                put_field<u32>(dst, 0x18, read_u32(src + 0x0C));
                put_field<u32>(dst, 0x1C, read_u32(src + 0x10));
                put_field<u32>(dst, 0x20, read_u32(src + 0x14));
            }
            alignas(8) u8 b64[0x40]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));  // hDevice
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));  // hResource
            put_field<u32>(b64, 0x08, read_u32(p + 0x08));  // hGlobalShare
            put_field<u64>(b64, 0x10, static_cast<u64>(read_u32(p + 0x0C)));  // pPrivateRuntimeData
            put_field<u32>(b64, 0x18, read_u32(p + 0x10));                    // PrivateRuntimeDataSize
            put_field<u64>(b64, 0x20, static_cast<u64>(read_u32(p + 0x14)));  // pPrivateDriverData
            put_field<u32>(b64, 0x28, read_u32(p + 0x18));                    // PrivateDriverDataSize
            put_field<u32>(b64, 0x2C, num);
            put_field<u64>(b64, 0x30, num ? reinterpret_cast<u64>(infos64.data()) : 0ull);
            put_field<u32>(b64, 0x38, read_u32(p + 0x24));  // Flags
            const NTSTATUS s = call_win32k64("NtGdiDdDDICreateAllocation", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x04, get_field<u32>(b64, 0x04));
                write_u32(p + 0x08, get_field<u32>(b64, 0x08));
                for (u32 i = 0; i < num; ++i) {
                    const u8* src = infos64.data() + static_cast<size_t>(i) * 0x28u;
                    write_u32(infos32 + i * 0x38u, get_field<u32>(src, 0x00));
                }
            }
            return s;
        }
        case 0x105eu: {  // D3DKMTCreateContext
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x38u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x60]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));
            put_field<u32>(b64, 0x08, read_u32(p + 0x08));
            put_field<u32>(b64, 0x0C, read_u32(p + 0x0C));
            put_field<u64>(b64, 0x10, static_cast<u64>(read_u32(p + 0x10)));
            put_field<u32>(b64, 0x18, read_u32(p + 0x14));
            put_field<u32>(b64, 0x1C, read_u32(p + 0x18));
            const NTSTATUS s = call_win32k64("NtGdiDdDDICreateContext", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                const u64 cmd = get_field<u64>(b64, 0x28);
                write_u32(p + 0x1C, get_field<u32>(b64, 0x20));
                write_u32(p + 0x20, static_cast<u32>(cmd));
                write_u32(p + 0x24, get_field<u32>(b64, 0x30));
                write_u32(p + 0x28, static_cast<u32>(get_field<u64>(b64, 0x38)));
                write_u32(p + 0x2C, get_field<u32>(b64, 0x40));
                write_u32(p + 0x30, static_cast<u32>(get_field<u64>(b64, 0x48)));
                write_u32(p + 0x34, get_field<u32>(b64, 0x50));
            }
            static std::atomic<u32> s_ctx{0};
            if (s_ctx.fetch_add(1, std::memory_order_relaxed) < 3u) {
                PN_INFO("[wp81-w32k] D3DKMTCreateContext(dev=0x%08x) -> 0x%08x ctx=0x%08x",
                        read_u32(p + 0x00), s, nt_success(s) ? read_u32(p + 0x1C) : 0u);
            }
            return s;
        }
        case 0x105fu: {  // D3DKMTCreateDCFromMemory
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x24u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x40]{};
            put_field<u64>(b64, 0x00, static_cast<u64>(read_u32(p + 0x00)));
            put_field<u32>(b64, 0x08, read_u32(p + 0x04));
            put_field<u32>(b64, 0x0C, read_u32(p + 0x08));
            put_field<u32>(b64, 0x10, read_u32(p + 0x0C));
            put_field<u32>(b64, 0x14, read_u32(p + 0x10));
            put_field<u64>(b64, 0x18, static_cast<u64>(read_u32(p + 0x14)));
            put_field<u64>(b64, 0x20, static_cast<u64>(read_u32(p + 0x18)));
            const NTSTATUS s = call_win32k64("NtGdiDdDDICreateDCFromMemory", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x1C, static_cast<u32>(get_field<u64>(b64, 0x28)));
                write_u32(p + 0x20, static_cast<u32>(get_field<u64>(b64, 0x30)));
            }
            return s;
        }
        case 0x1060u: {  // D3DKMTCreateDevice
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x0Cu)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x40]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x08, read_u32(p + 0x04));
            const NTSTATUS s = call_win32k64("NtGdiDdDDICreateDevice", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                const u32 hdev = get_field<u32>(b64, 0x0C);
                write_u32(p + 0x08, hdev);
                PN_INFO("[wp81-w32k] D3DKMTCreateDevice(adapter=0x%08x) -> dev=0x%08x", read_u32(p), hdev);
            }
            return s;
        }
        case 0x1061u: {  // D3DKMTCreateKeyedMutex
            handled = true;
            return call_win32k64("NtGdiDdDDICreateKeyedMutex", {r[0]});
        }
        case 0x1062u: {  // D3DKMTCreateKeyedMutex2
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x1Cu)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x28]{};
            put_field<u64>(b64, 0x00, read_u64(p + 0x00));
            put_field<u64>(b64, 0x10, static_cast<u64>(read_u32(p + 0x10)));
            put_field<u32>(b64, 0x18, read_u32(p + 0x14));
            put_field<u32>(b64, 0x1C, read_u32(p + 0x18));
            const NTSTATUS s = call_win32k64("NtGdiDdDDICreateKeyedMutex2", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x08, get_field<u32>(b64, 0x08));
                write_u32(p + 0x0C, get_field<u32>(b64, 0x0C));
            }
            return s;
        }
        case 0x1065u: {  // D3DKMTCreateSynchronizationObject2
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x60u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x60]{};
            std::memcpy(b64, reinterpret_cast<const void*>(static_cast<uintptr_t>(p)), 0x60u);
            const NTSTATUS s = call_win32k64("NtGdiDdDDICreateSynchronizationObject", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                const u32 type = read_u32(p + 0x08);
                if (type == 5u) {
                    write_u64(p + 0x18, get_field<u64>(b64, 0x18));
                    write_u64(p + 0x20, get_field<u64>(b64, 0x20));
                }
                write_u32(p + 0x50, get_field<u32>(b64, 0x50));
                write_u32(p + 0x58, get_field<u32>(b64, 0x58));
            }
            return s;
        }
        case 0x1066u: {  // D3DKMTDestroyAllocation
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x10u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x18]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));
            put_field<u64>(b64, 0x08, static_cast<u64>(read_u32(p + 0x08)));
            put_field<u32>(b64, 0x10, read_u32(p + 0x0C));
            return call_win32k64("NtGdiDdDDIDestroyAllocation", {reinterpret_cast<u64>(b64)});
        }
        case 0x1067u: {  // D3DKMTDestroyContext
            handled = true;
            return call_win32k64("NtGdiDdDDIDestroyContext", {r[0]});
        }
        case 0x1068u: {  // D3DKMTDestroyDCFromMemory
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x08u)) return st::ACCESS_VIOLATION;
            u64 b64[2] = {static_cast<u64>(read_u32(p + 0x00)), static_cast<u64>(read_u32(p + 0x04))};
            return call_win32k64("NtGdiDdDDIDestroyDCFromMemory", {reinterpret_cast<u64>(b64)});
        }
        case 0x1069u: {  // D3DKMTDestroyDevice
            handled = true;
            return call_win32k64("NtGdiDdDDIDestroyDevice", {r[0]});
        }
        case 0x106au: {  // D3DKMTDestroyKeyedMutex
            handled = true;
            return call_win32k64("NtGdiDdDDIDestroyKeyedMutex", {r[0]});
        }
        case 0x106du: {  // D3DKMTDestroySynchronizationObject
            handled = true;
            return call_win32k64("NtGdiDdDDIDestroySynchronizationObject", {r[0]});
        }
        case 0x106eu: {  // D3DKMTEnumAdapters
            handled = true;
            return call_win32k64("NtGdiDdDDIEnumAdapters", {r[0]});
        }
        case 0x106fu: {  // D3DKMTEscape
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x1Cu)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x28]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));
            put_field<u32>(b64, 0x08, read_u32(p + 0x08));
            put_field<u32>(b64, 0x0C, read_u32(p + 0x0C));
            put_field<u64>(b64, 0x10, static_cast<u64>(read_u32(p + 0x10)));
            put_field<u32>(b64, 0x18, read_u32(p + 0x14));
            put_field<u32>(b64, 0x1C, read_u32(p + 0x18));
            return call_win32k64("NtGdiDdDDIEscape", {reinterpret_cast<u64>(b64)});
        }
        case 0x1072u: {  // D3DKMTGetContextInProcessSchedulingPriority
            handled = true;
            return call_win32k64("NtGdiDdDDIGetContextInProcessSchedulingPriority", {r[0]});
        }
        case 0x1073u: {  // D3DKMTGetContextSchedulingPriority
            handled = true;
            return call_win32k64("NtGdiDdDDIGetContextSchedulingPriority", {r[0]});
        }
        case 0x1074u: {  // D3DKMTGetDeviceState
            handled = true;
            return call_win32k64("NtGdiDdDDIGetDeviceState", {r[0]});
        }
        case 0x1075u: {  // D3DKMTGetDisplayModeList
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x10u)) return st::ACCESS_VIOLATION;
            const u32 list = read_u32(p + 0x08);
            const u32 count = read_u32(p + 0x0C);
            if (!list) {
                write_u32(p + 0x0C, 1u);
                return st::SUCCESS;
            }
            if (count < 1u) {
                write_u32(p + 0x0C, 1u);
                return st::BUFFER_TOO_SMALL;
            }
            if (!is_writable32(list, 0x2Cu)) return st::ACCESS_VIOLATION;
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(list)), 0, 0x2Cu);
            write_u32(list + 0x00, static_cast<u32>(kScreenW));
            write_u32(list + 0x04, static_cast<u32>(kScreenH));
            write_u32(list + 0x08, 22u);  // D3DDDIFMT_X8R8G8B8
            write_u32(list + 0x0C, 60u);  // IntegerRefreshRate
            write_u32(list + 0x10, 60u);  // RefreshRate.Numerator
            write_u32(list + 0x14, 1u);   // RefreshRate.Denominator
            write_u32(list + 0x18, 1u);   // D3DDDI_SCANLINEORDERING_PROGRESSIVE
            write_u32(p + 0x0C, 1u);
            return st::SUCCESS;
        }
        case 0x1076u: {  // D3DKMTGetMultisampleMethodList
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x1Cu)) return st::ACCESS_VIOLATION;
            const u32 list = read_u32(p + 0x14);
            const u32 count = read_u32(p + 0x18);
            if (!list) {
                write_u32(p + 0x18, 1u);
                return st::SUCCESS;
            }
            if (count < 1u) {
                write_u32(p + 0x18, 1u);
                return st::BUFFER_TOO_SMALL;
            }
            if (!is_writable32(list, 8u)) return st::ACCESS_VIOLATION;
            write_u32(list + 0x00, 1u);  // NumSamples
            write_u32(list + 0x04, 0u);  // NumQualityLevels
            write_u32(p + 0x18, 1u);
            return st::SUCCESS;
        }
        case 0x107au: {  // D3DKMTGetProcessSchedulingPriorityClass
            handled = true;
            if (r[1] && is_writable32(r[1], 4)) write_u32(r[1], 0u);
            return st::SUCCESS;
        }
        case 0x107cu: {  // D3DKMTGetScanLine
            handled = true;
            return call_win32k64("NtGdiDdDDIGetScanLine", {r[0]});
        }
        case 0x107eu: {  // D3DKMTGetSharedResourceAdapterLuid
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x10u)) return st::ACCESS_VIOLATION;
            write_u32(p + 0x08, 0x9A5Eu);
            write_u32(p + 0x0C, 0u);
            return st::SUCCESS;
        }
        case 0x1080u: {  // D3DKMTLock
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x1Cu)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x28]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));
            put_field<u32>(b64, 0x08, read_u32(p + 0x08));
            put_field<u32>(b64, 0x0C, read_u32(p + 0x0C));
            put_field<u64>(b64, 0x10, static_cast<u64>(read_u32(p + 0x10)));
            put_field<u32>(b64, 0x20, read_u32(p + 0x18));
            const NTSTATUS s = call_win32k64("NtGdiDdDDILock", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x14, static_cast<u32>(get_field<u64>(b64, 0x18)));
            }
            return s;
        }
        case 0x1085u: {  // D3DKMTOpenAdapterFromDeviceName
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x10u)) return st::ACCESS_VIOLATION;
            write_u32(p + 0x04, 0x40000040u);
            write_u32(p + 0x08, 0x9A5Eu);
            write_u32(p + 0x0C, 0u);
            return st::SUCCESS;
        }
        case 0x1086u: {  // D3DKMTOpenAdapterFromHdc
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x14u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x18]{};
            put_field<u64>(b64, 0x00, static_cast<u64>(read_u32(p + 0x00)));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIOpenAdapterFromHdc", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x04, get_field<u32>(b64, 0x08));
                write_u32(p + 0x08, get_field<u32>(b64, 0x0C));
                write_u32(p + 0x0C, get_field<u32>(b64, 0x10));
                write_u32(p + 0x10, get_field<u32>(b64, 0x14));
            }
            static std::atomic<u32> s_hdc_open{0};
            if (s_hdc_open.fetch_add(1, std::memory_order_relaxed) < 5u) {
                PN_INFO("[wp81-w32k] D3DKMTOpenAdapterFromHdc(hdc=0x%08x) -> 0x%08x adapter=0x%08x luid=0x%x",
                        read_u32(p + 0x00), s, nt_success(s) ? read_u32(p + 0x04) : 0u,
                        nt_success(s) ? read_u32(p + 0x08) : 0u);
            }
            return s;
        }
        case 0x1087u: {  // D3DKMTOpenAdapterFromLuid
            handled = true;
            return call_win32k64("NtGdiDdDDIOpenAdapterFromLuid", {r[0]});
        }
        case 0x1088u: {  // D3DKMTOpenKeyedMutex
            handled = true;
            return call_win32k64("NtGdiDdDDIOpenKeyedMutex", {r[0]});
        }
        case 0x1089u: {  // D3DKMTOpenKeyedMutex2
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x10u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x18]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u64>(b64, 0x08, static_cast<u64>(read_u32(p + 0x08)));
            put_field<u32>(b64, 0x10, read_u32(p + 0x0C));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIOpenKeyedMutex2", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) write_u32(p + 0x04, get_field<u32>(b64, 0x04));
            return s;
        }
        case 0x108bu: {  // D3DKMTOpenResource2
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x2Cu)) return st::ACCESS_VIOLATION;
            const u32 num = read_u32(p + 0x08);
            const u32 infos32 = read_u32(p + 0x0C);
            if (num > 4096u) return st::INVALID_PARAMETER;
            if (num > 0 && !is_writable32(infos32, num * 0x30u)) return st::ACCESS_VIOLATION;
            std::vector<u8> infos64(static_cast<size_t>(num) * 0x50u, 0);
            alignas(8) u8 b64[0x50]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));  // hDevice
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));  // hGlobalShare
            put_field<u32>(b64, 0x08, num);
            put_field<u64>(b64, 0x10, num ? reinterpret_cast<u64>(infos64.data()) : 0ull);
            put_field<u64>(b64, 0x18, static_cast<u64>(read_u32(p + 0x10)));
            put_field<u32>(b64, 0x20, read_u32(p + 0x14));
            put_field<u64>(b64, 0x28, static_cast<u64>(read_u32(p + 0x18)));
            put_field<u32>(b64, 0x30, read_u32(p + 0x1C));
            put_field<u64>(b64, 0x38, static_cast<u64>(read_u32(p + 0x20)));
            put_field<u32>(b64, 0x40, read_u32(p + 0x24));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIOpenResource", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x24, get_field<u32>(b64, 0x40));
                write_u32(p + 0x28, get_field<u32>(b64, 0x44));
                for (u32 i = 0; i < num; ++i) {
                    const u8* src = infos64.data() + static_cast<size_t>(i) * 0x50u;
                    const u32 dst = infos32 + i * 0x30u;
                    write_u32(dst + 0x00, get_field<u32>(src, 0x00));
                    write_u32(dst + 0x04, static_cast<u32>(get_field<u64>(src, 0x08)));
                    write_u32(dst + 0x08, get_field<u32>(src, 0x10));
                }
            }
            return s;
        }
        case 0x108cu: {  // D3DKMTOpenResourceFromNtHandle
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x3Cu)) return st::ACCESS_VIOLATION;
            const u32 num = read_u32(p + 0x08);
            const u32 infos32 = read_u32(p + 0x0C);
            if (num > 4096u) return st::INVALID_PARAMETER;
            if (num > 0 && !is_writable32(infos32, num * 0x30u)) return st::ACCESS_VIOLATION;
            std::vector<u8> infos64(static_cast<size_t>(num) * 0x50u, 0);
            alignas(8) u8 b64[0x70]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u64>(b64, 0x08, static_cast<u64>(read_u32(p + 0x04)));
            put_field<u32>(b64, 0x10, num);
            put_field<u64>(b64, 0x18, num ? reinterpret_cast<u64>(infos64.data()) : 0ull);
            put_field<u32>(b64, 0x20, read_u32(p + 0x10));
            put_field<u64>(b64, 0x28, static_cast<u64>(read_u32(p + 0x14)));
            put_field<u32>(b64, 0x30, read_u32(p + 0x18));
            put_field<u64>(b64, 0x38, static_cast<u64>(read_u32(p + 0x1C)));
            put_field<u32>(b64, 0x40, read_u32(p + 0x20));
            put_field<u64>(b64, 0x48, static_cast<u64>(read_u32(p + 0x24)));
            put_field<u64>(b64, 0x58, static_cast<u64>(read_u32(p + 0x30)));
            put_field<u32>(b64, 0x60, read_u32(p + 0x34));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIOpenResourceFromNtHandle", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x20, get_field<u32>(b64, 0x40));
                write_u32(p + 0x28, get_field<u32>(b64, 0x50));
                write_u32(p + 0x2C, get_field<u32>(b64, 0x54));
                write_u32(p + 0x38, get_field<u32>(b64, 0x64));
                for (u32 i = 0; i < num; ++i) {
                    const u8* src = infos64.data() + static_cast<size_t>(i) * 0x50u;
                    const u32 dst = infos32 + i * 0x30u;
                    write_u32(dst + 0x00, get_field<u32>(src, 0x00));
                    write_u32(dst + 0x04, static_cast<u32>(get_field<u64>(src, 0x08)));
                    write_u32(dst + 0x08, get_field<u32>(src, 0x10));
                }
            }
            return s;
        }
        case 0x108du: {  // D3DKMTOpenSyncObjectFromNtHandle
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x08u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x10]{};
            put_field<u64>(b64, 0x00, static_cast<u64>(read_u32(p + 0x00)));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIOpenSyncObjectFromNtHandle", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) write_u32(p + 0x04, get_field<u32>(b64, 0x08));
            return s;
        }
        case 0x108eu: {  // D3DKMTOpenSynchronizationObject
            handled = true;
            return call_win32k64("NtGdiDdDDIOpenSynchronizationObject", {r[0]});
        }
        case 0x1096u: {  // D3DKMTPresent
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x4Cu)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x5B0]{};
            const u32 hctx = read_u32(p + 0x00);
            const u32 hwnd = read_u32(p + 0x04);
            const u32 hsrc = read_u32(p + 0x0C);
            const u32 flags = read_u32(p + 0x48);
            put_field<u32>(b64, 0x00, hctx);
            put_field<u64>(b64, 0x08, static_cast<u64>(hwnd));
            put_field<u32>(b64, 0x10, read_u32(p + 0x08));  // VidPnSourceId
            put_field<u32>(b64, 0x14, hsrc);
            put_field<u32>(b64, 0x18, read_u32(p + 0x10));  // hDestination
            put_field<u32>(b64, 0x1C, read_u32(p + 0x14));  // Color
            std::memcpy(b64 + 0x20, reinterpret_cast<const void*>(static_cast<uintptr_t>(p + 0x18)), 16);  // DstRect
            std::memcpy(b64 + 0x30, reinterpret_cast<const void*>(static_cast<uintptr_t>(p + 0x28)), 16);  // SrcRect
            put_field<u32>(b64, 0x40, read_u32(p + 0x38));  // SubRectCnt
            put_field<u64>(b64, 0x48, static_cast<u64>(read_u32(p + 0x3C)));  // pSrcSubRects
            put_field<u32>(b64, 0x50, read_u32(p + 0x40));  // PresentCount
            put_field<u32>(b64, 0x54, read_u32(p + 0x44));  // FlipInterval
            put_field<u32>(b64, 0x58, flags);
            const NTSTATUS s = call_win32k64("NtGdiDdDDIPresent", {reinterpret_cast<u64>(b64)});
            static std::atomic<u32> s_presents{0};
            const u32 n = s_presents.fetch_add(1, std::memory_order_relaxed);
            if (n < 5u || !nt_success(s)) {
                PN_INFO("[wp81-w32k] D3DKMTPresent #%u(ctx=0x%08x hwnd=0x%08x src=0x%08x flags=0x%x) -> 0x%08x",
                        n + 1u, hctx, hwnd, hsrc, flags, s);
            }
            return s;
        }
        case 0x1098u: {  // D3DKMTQueryAdapterInfo
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x10u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x18]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));
            put_field<u64>(b64, 0x08, static_cast<u64>(read_u32(p + 0x08)));
            put_field<u32>(b64, 0x10, read_u32(p + 0x0C));
            return call_win32k64("NtGdiDdDDIQueryAdapterInfo", {reinterpret_cast<u64>(b64)});
        }
        case 0x109bu: {  // D3DKMTQueryResourceInfo
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x1Cu)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x28]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));
            put_field<u64>(b64, 0x08, static_cast<u64>(read_u32(p + 0x08)));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIQueryResourceInfo", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x0C, get_field<u32>(b64, 0x10));
                write_u32(p + 0x10, get_field<u32>(b64, 0x14));
                write_u32(p + 0x14, get_field<u32>(b64, 0x18));
                write_u32(p + 0x18, get_field<u32>(b64, 0x1C));
            }
            return s;
        }
        case 0x109cu: {  // D3DKMTQueryResourceInfoFromNtHandle
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x1Cu)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x30]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u64>(b64, 0x08, static_cast<u64>(read_u32(p + 0x04)));
            put_field<u64>(b64, 0x10, static_cast<u64>(read_u32(p + 0x08)));
            const NTSTATUS s = call_win32k64("NtGdiDdDDIQueryResourceInfoFromNtHandle", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x0C, get_field<u32>(b64, 0x18));
                write_u32(p + 0x10, get_field<u32>(b64, 0x1C));
                write_u32(p + 0x14, get_field<u32>(b64, 0x20));
                write_u32(p + 0x18, get_field<u32>(b64, 0x24));
            }
            return s;
        }
        case 0x109fu: {  // D3DKMTReleaseKeyedMutex
            handled = true;
            return call_win32k64("NtGdiDdDDIReleaseKeyedMutex", {r[0]});
        }
        case 0x10a0u: {  // D3DKMTReleaseKeyedMutex2
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x20u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x28]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u64>(b64, 0x08, read_u64(p + 0x08));
            put_field<u64>(b64, 0x10, read_u64(p + 0x10));
            put_field<u64>(b64, 0x18, static_cast<u64>(read_u32(p + 0x18)));
            put_field<u32>(b64, 0x20, read_u32(p + 0x1C));
            return call_win32k64("NtGdiDdDDIReleaseKeyedMutex2", {reinterpret_cast<u64>(b64)});
        }
        case 0x10a2u: {  // D3DKMTRender
            handled = true;
            const u32 p = r[0];
            if (!is_writable32(p, 0x30u)) return st::ACCESS_VIOLATION;
            alignas(8) u8 b64[0x50]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));  // hContext
            put_field<u32>(b64, 0x04, read_u32(p + 0x04));  // CommandOffset
            put_field<u32>(b64, 0x08, read_u32(p + 0x08));  // CommandLength
            put_field<u32>(b64, 0x0C, read_u32(p + 0x0C));  // AllocationCount
            put_field<u32>(b64, 0x10, read_u32(p + 0x10));  // PatchLocationCount
            put_field<u32>(b64, 0x44, read_u32(p + 0x2C));  // Flags
            const NTSTATUS s = call_win32k64("NtGdiDdDDIRender", {reinterpret_cast<u64>(b64)});
            if (nt_success(s)) {
                write_u32(p + 0x14, static_cast<u32>(get_field<u64>(b64, 0x18)));
                write_u32(p + 0x18, get_field<u32>(b64, 0x20));
                write_u32(p + 0x1C, static_cast<u32>(get_field<u64>(b64, 0x28)));
                write_u32(p + 0x20, get_field<u32>(b64, 0x30));
                write_u32(p + 0x24, static_cast<u32>(get_field<u64>(b64, 0x38)));
                write_u32(p + 0x28, get_field<u32>(b64, 0x40));
            }
            static std::atomic<u32> s_render{0};
            if (s_render.fetch_add(1, std::memory_order_relaxed) < 3u) {
                PN_INFO("[wp81-w32k] D3DKMTRender(ctx=0x%08x len=%u) -> 0x%08x",
                        read_u32(p + 0x00), read_u32(p + 0x08), s);
            }
            return s;
        }
        case 0x10a4u: {  // D3DKMTSetContextInProcessSchedulingPriority
            handled = true;
            return call_win32k64("NtGdiDdDDISetContextInProcessSchedulingPriority", {r[0]});
        }
        case 0x10a5u: {  // D3DKMTSetContextSchedulingPriority
            handled = true;
            return call_win32k64("NtGdiDdDDISetContextSchedulingPriority", {r[0]});
        }
        case 0x10a9u: {  // D3DKMTSetProcessSchedulingPriorityClass(hProc, prio) -> NTSTATUS
            handled = true;
            PN_INFO("[wp81-w32k] D3DKMTSetProcessSchedulingPriorityClass(proc=0x%08x prio=%u) -> 0", r[0], r[1]);
            return st::SUCCESS;
        }
        case 0x10aau: {  // D3DKMTSetQueuedLimit
            handled = true;
            return st::SUCCESS;
        }
        case 0x10aeu: {  // D3DKMTShareObjects(cObjects, pObjects, pObjAttr32, DesiredAccess, pSharedHandle32)
            handled = true;
            const u32 out32 = static_cast<u32>(stack_arg32(sp, 0));
            if (!is_writable32(out32, 4)) return st::ACCESS_VIOLATION;
            u64 h64 = 0;
            const NTSTATUS s = call_win32k64("NtGdiDdDDIShareObjects", {
                static_cast<u64>(r[0]),
                static_cast<u64>(r[1]),
                0ull,
                static_cast<u64>(r[3]),
                reinterpret_cast<u64>(&h64),
            });
            if (nt_success(s)) write_u32(out32, static_cast<u32>(h64));
            return s;
        }
        case 0x10b1u: {  // D3DKMTSignalSynchronizationObject2
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x198u)) return st::ACCESS_VIOLATION;
            const u32 hctx = read_u32(p + 0x00);
            const u32 count = read_u32(p + 0x04);
            const u32 flags = read_u32(p + 0x88);
            if (flags & 2u) {  // EnqueueCpuEvent
                alignas(8) u8 b64[0x28]{};
                u32 ctxs[1] = {hctx};
                put_field<u32>(b64, 0x00, 0u);
                put_field<u32>(b64, 0x10, flags);
                put_field<u32>(b64, 0x14, 1u);
                put_field<u64>(b64, 0x18, reinterpret_cast<u64>(ctxs));
                put_field<u64>(b64, 0x20, static_cast<u64>(read_u32(p + 0x190)));
                return call_win32k64("NtGdiDdDDISignalSynchronizationObjectFromGpu2", {reinterpret_cast<u64>(b64)});
            }
            if (count == 0) return st::SUCCESS;
            if (count > 32u) return st::INVALID_PARAMETER;
            alignas(8) u8 b64[0x18]{};
            put_field<u32>(b64, 0x00, hctx);
            put_field<u32>(b64, 0x04, count);
            put_field<u64>(b64, 0x08, static_cast<u64>(p + 0x08));
            put_field<u64>(b64, 0x10, read_u64(p + 0x190));
            return call_win32k64("NtGdiDdDDISignalSynchronizationObjectFromGpu", {reinterpret_cast<u64>(b64)});
        }
        case 0x10b2u: {  // D3DKMTUnlock
            handled = true;
            return st::SUCCESS;
        }
        case 0x10b6u: {  // D3DKMTWaitForSynchronizationObject2
            handled = true;
            const u32 p = r[0];
            if (!is_readable32(p, 0x90u)) return st::ACCESS_VIOLATION;
            const u32 count = read_u32(p + 0x04);
            if (count == 0) return st::SUCCESS;
            if (count > 32u) return st::INVALID_PARAMETER;
            alignas(8) u8 b64[0x18]{};
            put_field<u32>(b64, 0x00, read_u32(p + 0x00));
            put_field<u32>(b64, 0x04, count);
            put_field<u64>(b64, 0x08, static_cast<u64>(p + 0x08));
            put_field<u64>(b64, 0x10, read_u64(p + 0x88));
            return call_win32k64("NtGdiDdDDIWaitForSynchronizationObjectFromGpu", {reinterpret_cast<u64>(b64)});
        }
        case 0x10b7u:  // D3DKMTWaitForVerticalBlankEvent
        case 0x10b8u: { // D3DKMTWaitForVerticalBlankEvent2
            handled = true;
            return call_win32k64("NtGdiDdDDIWaitForVerticalBlankEvent", {r[0]});
        }
        case 0x10beu: {  // NtGdiGetDeviceCaps(hdc, index) -> int
            handled = true;
            switch (r[1]) {
                case 0:   return 0x4000u;                    // DRIVERVERSION
                case 2:   return 1u;                         // TECHNOLOGY = DT_RASDISPLAY
                case 4:   return 62u;                        // HORZSIZE (mm, 5" 1080p)
                case 6:   return 110u;                       // VERTSIZE (mm)
                case 8:   return static_cast<u32>(kScreenW); // HORZRES
                case 10:  return static_cast<u32>(kScreenH); // VERTRES
                case 12:  return 32u;                        // BITSPIXEL
                case 14:  return 1u;                         // PLANES
                case 24:  return 0xFFFFFFFFu;                // NUMCOLORS = -1
                case 38:  return 0x7E99u;                    // RASTERCAPS
                case 88:  return 96u;                        // LOGPIXELSX
                case 90:  return 96u;                        // LOGPIXELSY
                case 104: return 0u;                         // SIZEPALETTE
                case 108: return 24u;                        // COLORRES
                case 116: return 60u;                        // VREFRESH
                case 117: return static_cast<u32>(kScreenH); // DESKTOPVERTRES
                case 118: return static_cast<u32>(kScreenW); // DESKTOPHORZRES
                case 119: return 1u;                         // BLTALIGNMENT
                case 120: return 3u;                         // SHADEBLENDCAPS
                default:  return 0u;
            }
        }
        case 0x10c3u: {  // NtGdiInit() -> BOOL
            handled = true;
            std::lock_guard<std::mutex> lk(s.mu);
            const u32 table = ensure_gdi_table_locked(s, st);
            PN_INFO("[wp81-w32k] NtGdiInit -> %u (PEB32+0x94=0x%08x)", table ? 1u : 0u, table);
            return table ? 1u : 0u;
        }
        case 0x10c8u: {  // RegisterSessionWorkerThread(...) -> BOOL
            handled = true;
            PN_INFO("[wp81-w32k] RegisterSessionWorkerThread(r0=0x%08x) -> 1", r[0]);
            return 1u;
        }
        case 0x10c9u: {  // NtUserProcessConnect(USERCONNECT32* out_0x120, u32* flag_ptr) -> NTSTATUS
            handled = true;
            const u32 out_buf = r[0];
            const u32 flag_ptr = r[1];
            if (!is_writable32(out_buf, kUserConnectSize)) {
                return st::ACCESS_VIOLATION;
            }
            std::lock_guard<std::mutex> lk(s.mu);
            if (!ensure_user_shared_locked(s, st)) {
                return st::NO_MEMORY;
            }
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(out_buf)), 0, kUserConnectSize);
            write_u32(out_buf + 0x00u, 0x00050000u);  // ulVersion
            // SHAREDINFO32 starts at out_buf + 0x04 (minuser copies 0x11c bytes from sp+4).
            write_u32(out_buf + 0x04u, s.psi32);               // psi
            write_u32(out_buf + 0x08u, s.ahe_list32);          // aheList
            write_u32(out_buf + 0x0Cu, kHandleEntry32Size);    // HeEntrySize
            write_u32(out_buf + 0x10u, s.disp_info32);         // pDispInfo
            write_u32(out_buf + 0x14u, 0u);                    // ulSharedDelta
            if (flag_ptr && is_writable32(flag_ptr, 4)) {
                write_u32(flag_ptr, 0u);
            }
            PN_INFO("[wp81-w32k] NtUserProcessConnect(out=0x%08x flag=0x%08x) -> 0", out_buf, flag_ptr);
            return st::SUCCESS;
        }
        case 0x10cau: {  // RegisterCompositorPort(HANDLE) -> NTSTATUS
            handled = true;
            std::lock_guard<std::mutex> lk(s.mu);
            s.compositor_port = r[0];
            PN_INFO("[wp81-w32k] RegisterCompositorPort(port=0x%08x) -> 0", r[0]);
            return st::SUCCESS;
        }
        case 0x10cbu: {  // RegisterSessionProcess(...) -> BOOL
            handled = true;
            PN_INFO("[wp81-w32k] RegisterSessionProcess(r0=0x%08x r1=0x%08x) -> 1", r[0], r[1]);
            return 1u;
        }
        case 0x10ccu:  // RegisterNavigationWindowHandle
        case 0x10cdu:  // RegisterSharedInputGlobal
        case 0x10cfu:  // UnregisterNavigationWindowHandle
        case 0x10f3u: { // UnregisterSessionPort
            handled = true;
            return 1u;
        }
        case 0x10dfu: {  // NtTokenManagerDeleteOutstandingDirectFlipTokens
            handled = true;
            return st::SUCCESS;
        }
        case 0x10e1u: {  // NtTokenManagerOpenEvent(PHANDLE phEventOut) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[0], 4u)) return st::ACCESS_VIOLATION;
            std::shared_ptr<Event> ev;
            {
                std::lock_guard<std::mutex> lk(s.mu);
                if (!s.tm_event) s.tm_event = std::make_shared<Event>(false, false);
                ev = s.tm_event;
            }
            const u32 h = static_cast<u32>(handles().insert(ev, 0x1F0003u));
            write_u32(r[0], h);
            return st::SUCCESS;
        }
        case 0x10e2u: {  // NtTokenManagerOpenSection(PHANDLE phSectionOut, PSIZE_T pSizeOut) -> NTSTATUS
            handled = true;
            if (!is_writable32(r[0], 4u) || !is_writable32(r[1], 4u)) return st::ACCESS_VIOLATION;
            u64 h64 = 0;
            u64 max_sz64 = 0x10000ull;
            const NTSTATUS res = call_win32k64("NtCreateSection", {
                reinterpret_cast<u64>(&h64),
                0xF001Full,
                0ull,
                reinterpret_cast<u64>(&max_sz64),
                static_cast<u64>(PAGE_READWRITE),
                0x08000000ull,  // SEC_COMMIT
                0ull,
            });
            if (nt_success(res)) {
                write_u32(r[0], static_cast<u32>(h64));
                write_u32(r[1], 0x10000u);
            }
            return res;
        }
        case 0x1016u: {  // NtCompositionInputThread(hEvent1, hEvent2, pCallback, bFlag) -> NTSTATUS
            handled = true;
            auto ev1 = (t_self && r[0]) ? handles().get(r[0]) : nullptr;
            auto ev2 = (t_self && r[1]) ? handles().get(r[1]) : nullptr;
            while (!stop_requested() &&
                   (!ev1 || !ev1->signaled(t_self)) &&
                   (!ev2 || !ev2->signaled(t_self))) {
                ::usleep(50'000);
            }
            return st::SUCCESS;
        }
        case 0x10e3u: {  // NtTokenManagerThread(pInfo_0x4c) -> NTSTATUS
            handled = true;
            if (!is_readable32(r[0], 0x4Cu)) return st::ACCESS_VIOLATION;
            const u32 h_stop = read_u32(r[0]);
            auto stop_ev = h_stop ? handles().get(h_stop) : nullptr;
            while (!stop_requested() && (!stop_ev || !stop_ev->signaled(t_self))) {
                ::usleep(50'000);
            }
            return st::SUCCESS;
        }
        case 0x10e7u:  // CreateDCompositionHwndTarget
        case 0x10e8u: { // DestroyDCompositionHwndTarget
            handled = true;
            return st::SUCCESS;
        }
        case 0x10e9u: {  // NtUserDisplayConfigGetDeviceInfo
            handled = true;
            return call_win32k64("NtUserDisplayConfigGetDeviceInfo", {r[0]});
        }
        case 0x10eau:  // NtUserDisplayConfigSetDeviceInfo
        case 0x10f0u: { // NtUserSetDisplayConfig
            handled = true;
            return st::SUCCESS;
        }
        case 0x10ebu: {  // NtUserGetDisplayConfigBufferSizes
            handled = true;
            return call_win32k64("NtUserGetDisplayConfigBufferSizes", {r[0], r[1], r[2]});
        }
        case 0x10ecu: {  // NtUserGetDpiForMonitorInternal(hMon, dpiType, pDpiX, pDpiY)
            handled = true;
            if (r[2] && is_writable32(r[2], 4u)) write_u32(r[2], 96u);
            if (r[3] && is_writable32(r[3], 4u)) write_u32(r[3], 96u);
            return 1u;
        }
        case 0x10edu: {  // NtUserGetProcessDpiAwarenessInternal(hProc, pOut)
            handled = true;
            if (!is_writable32(r[1], 4u)) return 0u;
            std::lock_guard<std::mutex> lk(s.mu);
            write_u32(r[1], s.dpi_awareness ? s.dpi_awareness : 2u);
            return 1u;
        }
        case 0x10eeu: {  // NtUserQueryDisplayConfig
            handled = true;
            return call_win32k64("NtUserQueryDisplayConfig", {r[0], r[1], r[2], r[3], stack_arg32(sp, 0), stack_arg32(sp, 1), 0ull});
        }
        case 0x10ceu: {  // SetNavigationServiceSid(PSID) -> NTSTATUS
            handled = true;
            PN_INFO("[wp81-w32k] SetNavigationServiceSid(sid=0x%08x) -> 0", r[0]);
            return st::SUCCESS;
        }
        case 0x10efu: {  // RegisterSessionPort(HANDLE) -> BOOL
            handled = true;
            std::lock_guard<std::mutex> lk(s.mu);
            s.session_port = r[0];
            PN_INFO("[wp81-w32k] RegisterSessionPort(port=0x%08x) -> 1", r[0]);
            return 1u;
        }
        case 0x10f1u: {  // SetProcessDpiAwarenessInternal kernel call -> BOOL
            handled = true;
            std::lock_guard<std::mutex> lk(s.mu);
            s.dpi_awareness = r[0];
            PN_INFO("[wp81-w32k] NtUserSetProcessDpiAwarenessInternal(awareness=%u) -> 1", r[0]);
            return 1u;
        }
        default:
            return st::NOT_IMPLEMENTED;
    }
}

}  // namespace pn::wp81
