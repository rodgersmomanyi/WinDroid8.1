// WP8.1 NT 6.3 32-bit win32k syscall layer (SSNs 0x1000..0x1FFF).
//
// Structures and layouts verified directly from Lumia 930 WP8.1 (6.3.9651)
// gdi32.dll!ModerncoreGdiInit (0x4d502940), gdi32 DC lookup (0x4d501edc),
// minuser.dll!ModerncoreUserInit (0x10018134), and
// minuser.dll!SetProcessDpiAwarenessInternal (0x100181c4).
#include "wp81.hpp"

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "../log.hpp"
#include "../object.hpp"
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
constexpr u32 kUserConnectSize = 0x120u;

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
};

Win32k32State& state() {
    static Win32k32State s;
    return s;
}

bool is_writable32(u32 addr, u32 len) {
    if (addr == 0 || addr >= kWp81MaxUserAddress) return false;
    if (static_cast<u64>(addr) + len > kWp81MaxUserAddress) return false;
    return AddressSpace::get().writable(addr, len);
}

void write_u32(u32 addr, u32 v) {
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 4);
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
    write_u32(s.psi32 + 0x00u, 0u);  // dwSRVIFlags
    write_u32(s.psi32 + 0x04u, 1u);  // cHandleEntries

    // Populate primary MONITOR32 inside DISPLAYINFO32 (1080x1920 Lumia 930 panel).
    const u32 mon = s.disp_info32 + kMonitorOffset;
    write_u32(mon + 0x00u, 0x00010001u);  // hMonitor
    write_u32(mon + 0x10u, 1u);           // dwFlags = MONITORINFOF_PRIMARY
    // rcMonitor at +0x14, rcWork at +0x24
    for (u32 off : {0x14u, 0x24u}) {
        write_i32(mon + off + 0u, 0);
        write_i32(mon + off + 4u, 0);
        write_i32(mon + off + 8u, kScreenW);
        write_i32(mon + off + 12u, kScreenH);
    }
    write_u16(mon + 0x34u, 96u);  // dpiX
    write_u16(mon + 0x36u, 96u);  // dpiY

    // DISPLAYINFO32 header: cMonitors, pMonitorPrimary, pMonitorFirst, rcScreen.
    write_u32(s.disp_info32 + 0x00u, 1u);
    write_u32(s.disp_info32 + 0x04u, mon);
    write_u32(s.disp_info32 + 0x08u, mon);
    write_i32(s.disp_info32 + 0x0Cu, 0);
    write_i32(s.disp_info32 + 0x10u, 0);
    write_i32(s.disp_info32 + 0x14u, kScreenW);
    write_i32(s.disp_info32 + 0x18u, kScreenH);

    PN_INFO("[wp81-w32k] initialized MinUser shared memory: psi=0x%08x aheList=0x%08x dispInfo=0x%08x (%dx%d)",
            s.psi32, s.ahe_list32, s.disp_info32, kScreenW, kScreenH);
    return true;
}

}  // namespace

NTSTATUS dispatch_win32k32(u32 ssn, const char* /*name*/, u32* r, u32 /*sp*/, Arm32State& st, bool& handled) {
    handled = false;
    Win32k32State& s = state();

    switch (ssn) {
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
        case 0x1011u: {  // NtGdiOpenDCW (returns HDC)
            handled = true;
            std::lock_guard<std::mutex> lk(s.mu);
            const u32 hdc = alloc_gdi_dc_locked(s, st);
            PN_INFO("[wp81-w32k] NtGdiOpenDCW -> hdc=0x%08x", hdc);
            return hdc;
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
            write_u32(out_ptr, h_chan);
            PN_INFO("[wp81-w32k] NtDCompositionCreateDwmChannel -> chan=0x%08x", h_chan);
            return st::SUCCESS;
        }
        case 0x1025u: {  // NtDCompositionDestroyChannel(HANDLE hChannel) -> NTSTATUS
            handled = true;
            const u32 h_chan = r[0];
            if (t_self && h_chan) {
                handles().close(h_chan);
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
        case 0x102bu: {  // NtDCompositionGetConnectionBatch(HANDLE hConn, u32* pOut1, u32* ppBatch) -> NTSTATUS
            handled = true;
            if (r[1] && is_writable32(r[1], 4)) write_u32(r[1], 0u);
            if (r[2] && is_writable32(r[2], 4)) write_u32(r[2], 0u);
            return st::SUCCESS;
        }
        case 0x1045u: {  // NtDCompositionSubmitDWMBatch(HANDLE hChannel, PVOID pBatch) -> NTSTATUS
            handled = true;
            static std::atomic<u32> s_batches{0};
            const u32 n = s_batches.fetch_add(1, std::memory_order_relaxed);
            if (n < 10u) {
                PN_INFO("[wp81-w32k] NtDCompositionSubmitDWMBatch(chan=0x%08x batch=0x%08x) #%u -> 0",
                        r[0], r[1], n + 1u);
            }
            return st::SUCCESS;
        }
        case 0x10a9u: {  // D3DKMTSetProcessSchedulingPriorityClass(hProc, prio) -> NTSTATUS
            handled = true;
            PN_INFO("[wp81-w32k] D3DKMTSetProcessSchedulingPriorityClass(proc=0x%08x prio=%u) -> 0", r[0], r[1]);
            return st::SUCCESS;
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
