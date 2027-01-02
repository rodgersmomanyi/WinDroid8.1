// Thumb-2 ARMNT (WP8.1 NT 6.3) syscall stub scanner and 32->64 syscall dispatcher.
#include "wp81.hpp"

#include <strings.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../boot.hpp"
#include "../fs.hpp"
#include "../image.hpp"
#include "../ke.hpp"
#include "../log.hpp"
#include "../nt/alpc.hpp"
#include "../object.hpp"
#include "../syscall.hpp"
#include "../thread.hpp"
#include "../vm.hpp"

namespace pn {
std::u16string file_device_path(Object*);
}

namespace pn::wp81 {

namespace {

struct SysTraceEntry {
    u64 seq = 0;
    u32 ssn = 0;
    const char* name = nullptr;
    u32 lr = 0;
    u32 r0 = 0, r1 = 0, r2 = 0, r3 = 0;
    u32 ret = 0;
};
thread_local SysTraceEntry g_sys_ring[512]{};
thread_local u32 g_sys_ring_pos = 0;
thread_local u32 g_sys_ring_count = 0;

void record_sys_ring(u64 seq, u32 ssn, const char* name, u32 lr, u32 r0, u32 r1, u32 r2, u32 r3, u32 ret) {
    g_sys_ring[g_sys_ring_pos & 511u] = {seq, ssn, name, lr, r0, r1, r2, r3, ret};
    ++g_sys_ring_pos;
    if (g_sys_ring_count < 512u) ++g_sys_ring_count;
}

void dump_sys_ring(u32 max_entries = 128u) {
    const u32 n = std::min<u32>(g_sys_ring_count, max_entries);
    const u32 start = g_sys_ring_pos - n;
    for (u32 i = 0; i < n; ++i) {
        const auto& e = g_sys_ring[(start + i) & 511u];
        PN_INFO("[wp81-tail #%llu] ssn=0x%04x %s lr=0x%08x (r0=%08x r1=%08x r2=%08x r3=%08x) -> 0x%08x",
                static_cast<unsigned long long>(e.seq), e.ssn, e.name ? e.name : "unknown",
                e.lr, e.r0, e.r1, e.r2, e.r3, e.ret);
    }
}

std::atomic<bool> g_active{false};
std::atomic<u64> g_total_syscalls{0};
std::atomic<u32> g_post_loadkey_trace{0};
std::atomic<u32> g_last_guest_pc{0};
std::atomic<u32> g_last_ssn{0xFFFFFFFFu};
std::atomic<StatusHook> g_status_hook{nullptr};

struct Slot32 {
    const char* name = nullptr;
    Handler fn = nullptr;
    std::atomic<u64> hits{0};
    std::atomic<bool> missing_logged{false};
};

Slot32 g_table[0x4000];
std::deque<std::string> g_names;
std::mutex g_table_mu;

bool is_valid_mem32(u32 addr, u32 len) {
    if (addr == 0 || addr >= kWp81MaxUserAddress) return false;
    if (static_cast<u64>(addr) + len > kWp81MaxUserAddress) return false;
    return AddressSpace::get().readable(addr, len);
}

bool is_writable_mem32(u32 addr, u32 len) {
    if (addr == 0 || addr >= kWp81MaxUserAddress) return false;
    if (static_cast<u64>(addr) + len > kWp81MaxUserAddress) return false;
    return AddressSpace::get().writable(addr, len);
}

u32 read_u32(u32 addr) {
    u32 v = 0;
    if (is_valid_mem32(addr, 4)) std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), 4);
    return v;
}

void write_u32(u32 addr, u32 v) {
    if (is_writable_mem32(addr, 4)) std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 4);
}

std::string oa32_path_narrow(u32 oa32_addr) {
    if (!oa32_addr || !is_valid_mem32(oa32_addr, 12)) return {};
    const u32 ustr_addr = read_u32(oa32_addr + 8);
    if (!ustr_addr || !is_valid_mem32(ustr_addr, 8)) return {};
    u16 byte_len = 0;
    std::memcpy(&byte_len, reinterpret_cast<const void*>(static_cast<uintptr_t>(ustr_addr)), 2);
    const u32 buf = read_u32(ustr_addr + 4);
    const u32 nchars = std::min<u32>(byte_len / 2u, 256u);
    if (!buf || nchars == 0 || !is_valid_mem32(buf, nchars * 2u)) return {};
    const auto* w = reinterpret_cast<const u16*>(static_cast<uintptr_t>(buf));
    std::string out;
    out.reserve(nchars);
    for (u32 i = 0; i < nchars; ++i) {
        const u16 ch = w[i];
        out.push_back((ch >= 0x20u && ch < 0x7Fu) ? static_cast<char>(ch) : '?');
    }
    return out;
}

u64 stack_arg32(u32 sp, int idx) {
    // On ARM32 AAPCS, args 0..3 are in r0..r3, args 4+ are on the stack at [sp + (idx-4)*4].
    if (idx < 4) return 0;
    u32 addr = sp + static_cast<u32>((idx - 4) * 4);
    return read_u32(addr);
}

u32 arg32(const u32* r, u32 sp, int idx) {
    return idx < 4 ? r[idx] : static_cast<u32>(stack_arg32(sp, idx));
}

// Decodes Thumb-2 MOV.W r12, #imm / MOVW r12, #imm16 followed within 1..4 instructions by SVC #1 or UDF #0xF8.
bool decode_thumb2_syscall_stub(u64 addr, u32& ssn_out) {
    const u64 p = addr & ~1ULL;
    if (p < 0x10000 || p >= kWp81MaxUserAddress) return false;
    if (!AddressSpace::get().readable(p, 16)) return false;

    u32 cur = 0;
    bool have_ssn = false;
    u64 scan = p;
    for (int step = 0; step < 5; ++step) {
        u16 hw1 = 0;
        std::memcpy(&hw1, reinterpret_cast<const void*>(static_cast<uintptr_t>(scan)), 2);

        // 16-bit Thumb instructions
        if ((hw1 >> 11) < 0x1D) {
            if (hw1 == 0xDF01 || hw1 == 0xDEF8) {  // SVC #1 or UDF #0xF8
                if (have_ssn) {
                    ssn_out = cur;
                    return true;
                }
                return false;
            }
            if ((hw1 & 0xFF00) == 0xDF00 && (hw1 & 0xFF) != 0) {
                // Alternate SVC #imm (sometimes used directly)
                if (have_ssn) {
                    ssn_out = cur;
                    return true;
                }
            }
            scan += 2;
            continue;
        }

        // 32-bit Thumb-2 instructions
        u16 hw2 = 0;
        if (!AddressSpace::get().readable(scan + 2, 2)) return false;
        std::memcpy(&hw2, reinterpret_cast<const void*>(static_cast<uintptr_t>(scan + 2)), 2);

        // MOVW Rd, #imm16 (T3): 1111 0 i 10 0100 imm4 | 0 imm3 Rd imm8
        if ((hw1 & 0xFBF0) == 0xF240 && (hw2 & 0x8F00) == 0x0C00) {
            const u32 i = (hw1 >> 10) & 1;
            const u32 imm4 = hw1 & 0xF;
            const u32 imm3 = (hw2 >> 12) & 0x7;
            const u32 imm8 = hw2 & 0xFF;
            cur = (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8;
            have_ssn = true;
        } else if ((hw1 & 0xFBFF) == 0xF04F && (hw2 & 0x8F00) == 0x0C00) {
            // MOV.W r12, #imm (T2): 1111 0 i 00 0100 1111 | 0 imm3 1100 imm8
            const u32 i = (hw1 >> 10) & 1;
            const u32 imm3 = (hw2 >> 12) & 0x7;
            const u32 imm8 = hw2 & 0xFF;
            const u32 imm12 = (i << 11) | (imm3 << 8) | imm8;
            if ((imm12 & 0xF00) == 0) {
                cur = imm8;
                have_ssn = true;
            } else {
                const u32 rot = (imm12 >> 7) & 0x1F;
                const u32 base = 0x80u | (imm12 & 0x7Fu);
                cur = (base >> rot) | (base << (32 - rot));
                have_ssn = true;
            }
        } else if ((hw1 & 0xFBFF) == 0xF44F && (hw2 & 0x8F00) == 0x0C00) {
            // MOV.W r12, #modified_imm (T2 alt mask)
            const u32 i = (hw1 >> 10) & 1;
            const u32 imm3 = (hw2 >> 12) & 0x7;
            const u32 imm8 = hw2 & 0xFF;
            const u32 imm12 = (i << 11) | (imm3 << 8) | imm8;
            const u32 rot = (imm12 >> 7) & 0x1F;
            const u32 base = 0x80u | (imm12 & 0x7Fu);
            cur = rot ? ((base >> rot) | (base << (32 - rot))) : imm8;
            have_ssn = true;
        }
        scan += 4;
    }
    return false;
}

// Direct NT 6.3 32-bit Phase 1-2 syscall implementations that operate cleanly even in standalone
// bring-up / --wp81-selftest mode without requiring a 64-bit ntdll.dll context.
u64 now_qpc_100ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<u64>(ts.tv_sec) * 10'000'000ull + static_cast<u64>(ts.tv_nsec) / 100ull;
}

struct ThunkScratch {
    u8* base = nullptr;
    size_t used = 0;
    static constexpr size_t kSize = 0x20000;
    void reset() {
        if (!base) {
            u32 addr = 0;
            if (nt_success(alloc_guest32(addr, kSize, PAGE_READWRITE))) {
                base = reinterpret_cast<u8*>(static_cast<uintptr_t>(addr));
            }
        }
        used = 0;
    }
    template <typename T>
    T* alloc(size_t count = 1) {
        used = (used + 15u) & ~15u;
        const size_t bytes = sizeof(T) * count;
        if (!base || used + bytes > kSize) return nullptr;
        auto* p = reinterpret_cast<T*>(base + used);
        std::memset(p, 0, bytes);
        used += bytes;
        return p;
    }
};

NTSTATUS handle_known_wp81(const char* name, u32* r, u32 sp, Arm32State& st, bool& handled) {
    handled = true;

    if (std::strcmp(name, "NtQueryPerformanceCounter") == 0) {
        const u32 counter_ptr = arg32(r, sp, 0);
        const u32 freq_ptr = arg32(r, sp, 1);
        if (!is_writable_mem32(counter_ptr, 8)) return st::ACCESS_VIOLATION;
        const u64 qpc = now_qpc_100ns();
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(counter_ptr)), &qpc, 8);
        if (freq_ptr) {
            if (!is_writable_mem32(freq_ptr, 8)) return st::ACCESS_VIOLATION;
            const u64 freq = 10'000'000ull;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(freq_ptr)), &freq, 8);
        }
        return st::SUCCESS;
    }

    if (std::strcmp(name, "NtAllocateVirtualMemory") == 0) {
        const u32 h = arg32(r, sp, 0);
        const u32 base_ptr = arg32(r, sp, 1);
        const u32 zero_bits = arg32(r, sp, 2);
        const u32 size_ptr = arg32(r, sp, 3);
        const u32 alloc_type = arg32(r, sp, 4);
        const u32 prot = arg32(r, sp, 5);
        if (!is_writable_mem32(base_ptr, 4) || !is_writable_mem32(size_ptr, 4)) return st::ACCESS_VIOLATION;
        u64 base = read_u32(base_ptr);
        u64 size = read_u32(size_ptr);
        if (size == 0) return st::INVALID_PARAMETER;
        if (t_self && h != 0 && h != 0xFFFFFFFFu) {
            if (Handler fn = find_syscall_handler(name)) {
                ucontext_t uc{};
                uc.uc_mcontext.regs[0] = (h >= 0xFFFFFFF0u) ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h))) : static_cast<u64>(h);
                uc.uc_mcontext.regs[1] = reinterpret_cast<u64>(&base);
                uc.uc_mcontext.regs[2] = zero_bits ? static_cast<u64>(zero_bits) : 1ull;  // keep remote 32-bit allocation < 2GB
                uc.uc_mcontext.regs[3] = reinterpret_cast<u64>(&size);
                uc.uc_mcontext.regs[4] = alloc_type;
                uc.uc_mcontext.regs[5] = prot;
                Call c{&uc, t_self};
                const NTSTATUS s = static_cast<NTSTATUS>(fn(c));
                if (nt_success(s)) {
                    write_u32(base_ptr, static_cast<u32>(base));
                    write_u32(size_ptr, static_cast<u32>(size));
                } else {
                    PN_INFO("[wp81-vm] remote NtAllocateVirtualMemory(h=0x%08x base=0x%08x size=0x%x) -> 0x%08x",
                            h, read_u32(base_ptr), read_u32(size_ptr), s);
                }
                return s;
            }
        }
        VmPlacement where{};
        where.highest = kWp81MaxUserAddress - 1;
        NTSTATUS s = AddressSpace::get().allocate(base, size, alloc_type, prot, where);
        if (nt_success(s)) {
            write_u32(base_ptr, static_cast<u32>(base));
            write_u32(size_ptr, static_cast<u32>(size));
        }
        return s;
    }

    if (std::strcmp(name, "NtFreeVirtualMemory") == 0) {
        const u32 h = arg32(r, sp, 0);
        const u32 base_ptr = arg32(r, sp, 1);
        const u32 size_ptr = arg32(r, sp, 2);
        const u32 free_type = arg32(r, sp, 3);
        if (!is_writable_mem32(base_ptr, 4) || !is_writable_mem32(size_ptr, 4)) return st::ACCESS_VIOLATION;
        u64 base = read_u32(base_ptr);
        u64 size = read_u32(size_ptr);
        if (t_self && h != 0 && h != 0xFFFFFFFFu) {
            if (Handler fn = find_syscall_handler(name)) {
                ucontext_t uc{};
                uc.uc_mcontext.regs[0] = (h >= 0xFFFFFFF0u) ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h))) : static_cast<u64>(h);
                uc.uc_mcontext.regs[1] = reinterpret_cast<u64>(&base);
                uc.uc_mcontext.regs[2] = reinterpret_cast<u64>(&size);
                uc.uc_mcontext.regs[3] = free_type;
                Call c{&uc, t_self};
                const NTSTATUS s = static_cast<NTSTATUS>(fn(c));
                if (nt_success(s)) {
                    write_u32(base_ptr, static_cast<u32>(base));
                    write_u32(size_ptr, static_cast<u32>(size));
                }
                return s;
            }
        }
        NTSTATUS s = AddressSpace::get().free(base, size, free_type);
        if (nt_success(s)) {
            write_u32(base_ptr, static_cast<u32>(base));
            write_u32(size_ptr, static_cast<u32>(size));
            if (h == 0 || h == 0xFFFFFFFFu) invalidate_jit_cache();
        }
        return s;
    }

    if (std::strcmp(name, "NtProtectVirtualMemory") == 0) {
        const u32 h = arg32(r, sp, 0);
        const u32 base_ptr = arg32(r, sp, 1);
        const u32 size_ptr = arg32(r, sp, 2);
        const u32 new_prot = arg32(r, sp, 3);
        const u32 old_ptr = arg32(r, sp, 4);
        if (!is_writable_mem32(base_ptr, 4) || !is_writable_mem32(size_ptr, 4)) return st::ACCESS_VIOLATION;
        u64 base = read_u32(base_ptr);
        u64 size = read_u32(size_ptr);
        if (t_self && h != 0 && h != 0xFFFFFFFFu) {
            if (Handler fn = find_syscall_handler(name)) {
                u32 old32 = 0;
                ucontext_t uc{};
                uc.uc_mcontext.regs[0] = (h >= 0xFFFFFFF0u) ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h))) : static_cast<u64>(h);
                uc.uc_mcontext.regs[1] = reinterpret_cast<u64>(&base);
                uc.uc_mcontext.regs[2] = reinterpret_cast<u64>(&size);
                uc.uc_mcontext.regs[3] = new_prot;
                uc.uc_mcontext.regs[4] = old_ptr ? reinterpret_cast<u64>(&old32) : 0;
                Call c{&uc, t_self};
                const NTSTATUS s = static_cast<NTSTATUS>(fn(c));
                if (nt_success(s)) {
                    write_u32(base_ptr, static_cast<u32>(base));
                    write_u32(size_ptr, static_cast<u32>(size));
                    if (old_ptr && is_writable_mem32(old_ptr, 4)) write_u32(old_ptr, old32);
                    if ((new_prot & 0xF0u) != 0 && (h == 0 || h == 0xFFFFFFFFu)) invalidate_jit_cache();
                }
                return s;
            }
        }
        u32 old_prot = 0;
        NTSTATUS s = AddressSpace::get().protect(base, size, new_prot, old_prot);
        if (nt_success(s)) {
            write_u32(base_ptr, static_cast<u32>(base));
            write_u32(size_ptr, static_cast<u32>(size));
            if (old_ptr && is_writable_mem32(old_ptr, 4)) write_u32(old_ptr, old_prot);
            if ((new_prot & 0xF0u) != 0 && (h == 0 || h == 0xFFFFFFFFu)) invalidate_jit_cache();
        }
        return s;
    }

    if (std::strcmp(name, "NtQueryVirtualMemory") == 0) {
        const u32 addr = arg32(r, sp, 1);
        const u32 cls = arg32(r, sp, 2);
        const u32 buf = arg32(r, sp, 3);
        const u32 len = arg32(r, sp, 4);
        const u32 ret_ptr = arg32(r, sp, 5);
        auto& as = AddressSpace::get();
        if (cls == 0 || cls == 8) {  // MemoryBasicInformation
            struct MemInfo32 {
                u32 BaseAddress;
                u32 AllocationBase;
                u32 AllocationProtect;
                u32 RegionSize;
                u32 State;
                u32 Protect;
                u32 Type;
            };
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(MemInfo32));
            if (len < sizeof(MemInfo32) || !is_writable_mem32(buf, sizeof(MemInfo32))) return st::INFO_LENGTH_MISMATCH;
            MemInfo mi{};
            if (!as.query(addr, mi)) return st::INVALID_PARAMETER;
            MemInfo32 m32{
                static_cast<u32>(mi.BaseAddress),
                static_cast<u32>(mi.AllocationBase),
                mi.AllocationProtect,
                static_cast<u32>(mi.RegionSize),
                mi.State,
                mi.Protect,
                mi.Type,
            };
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &m32, sizeof(m32));
            return st::SUCCESS;
        }
        if (cls == 2) {  // MemoryMappedFilenameInformation (UnicodeString32 + UTF-16 path)
            auto sec = as.section_at(addr);
            if (!sec || sec->nt_path.empty()) return st::INVALID_ADDRESS;
            const std::u16string mname = device_path(sec->nt_path);
            const u32 need = static_cast<u32>(sizeof(UnicodeString32) + (mname.size() + 1) * 2);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (len < need || !is_writable_mem32(buf, need)) return st::BUFFER_OVERFLOW;
            UnicodeString32 us{
                static_cast<u16>(mname.size() * 2),
                static_cast<u16>((mname.size() + 1) * 2),
                buf + static_cast<u32>(sizeof(UnicodeString32)),
            };
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &us, sizeof(us));
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(us.Buffer)), mname.data(), mname.size() * 2);
            u16 nul = 0;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(us.Buffer + mname.size() * 2)), &nul, 2);
            return st::SUCCESS;
        }
        if (cls == 3) {  // MemoryRegionInformation (32-bit, 0x14 bytes)
            struct MemRegion32 {
                u32 AllocationBase;
                u32 AllocationProtect;
                u32 RegionType;
                u32 RegionSize;
                u32 CommitSize;
            };
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(MemRegion32));
            if (len < sizeof(MemRegion32) || !is_writable_mem32(buf, sizeof(MemRegion32))) return st::INFO_LENGTH_MISMATCH;
            MemInfo mi{};
            if (!as.query(addr, mi) || mi.State == MEM_FREE) return st::INVALID_ADDRESS;
            u64 total = 0;
            for (u64 a = mi.AllocationBase;;) {
                MemInfo seg{};
                if (!as.query(a, seg) || seg.AllocationBase != mi.AllocationBase || seg.RegionSize == 0) break;
                total += seg.RegionSize;
                a += seg.RegionSize;
            }
            // In NT 6.3 (WP8.1), MEMORY_REGION_INFORMATION.RegionType stores the raw MEM_* type
            // (MEM_IMAGE=0x01000000, MEM_MAPPED=0x00040000, MEM_PRIVATE=0x00020000), unlike Win10's 1/2/4 bitmask.
            MemRegion32 mr{
                static_cast<u32>(mi.AllocationBase),
                mi.AllocationProtect,
                mi.Type,
                static_cast<u32>(total),
                static_cast<u32>(total),
            };
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &mr, sizeof(mr));
            return st::SUCCESS;
        }
        if (cls == 4) {  // MemoryWorkingSetExInformation (32-bit: array of {u32 Va, u32 Attrs})
            if (!is_writable_mem32(buf, len)) return st::ACCESS_VIOLATION;
            for (u32 at = buf; at + 8 <= buf + len; at += 8) {
                MemInfo mi{};
                u32 attrs = 0;
                if (as.query(read_u32(at), mi) && mi.State == MEM_COMMIT) {
                    attrs = 1u | ((mi.Protect & 0x7FFu) << 4) | (mi.Type != MEM_PRIVATE ? (1u << 15) : 0u);
                }
                write_u32(at + 4, attrs);
            }
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, len);
            return st::SUCCESS;
        }
        if (cls == 6) {  // MemoryImageInformation (32-bit, 0x0C bytes)
            struct MemImage32 {
                u32 ImageBase;
                u32 SizeOfImage;
                u32 Flags;
            };
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(MemImage32));
            if (len < sizeof(MemImage32) || !is_writable_mem32(buf, sizeof(MemImage32))) return st::INFO_LENGTH_MISMATCH;
            auto sec = as.section_at(addr);
            if (!sec || !sec->image) return st::INVALID_ADDRESS;
            MemInfo mi{};
            as.query(addr, mi);
            MemImage32 img32{static_cast<u32>(mi.AllocationBase), sec->img.size_of_image, 0};
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &img32, sizeof(img32));
            return st::SUCCESS;
        }
        return st::INVALID_INFO_CLASS;
    }

    if (std::strcmp(name, "NtFlushInstructionCache") == 0) {
        invalidate_jit_cache();
        return st::SUCCESS;
    }

    if (std::strcmp(name, "NtFlushProcessWriteBuffers") == 0 ||
        std::strcmp(name, "NtLockVirtualMemory") == 0 ||
        std::strcmp(name, "NtUnlockVirtualMemory") == 0 ||
        std::strcmp(name, "NtSetInformationVirtualMemory") == 0 ||
        std::strcmp(name, "NtTestAlert") == 0 ||
        std::strcmp(name, "NtInitializeRegistry") == 0 ||
        std::strcmp(name, "NtFlushKey") == 0 ||
        std::strcmp(name, "NtIsUILanguageComitted") == 0 ||
        std::strcmp(name, "NtCloseObjectAuditAlarm") == 0 ||
        std::strcmp(name, "NtOpenObjectAuditAlarm") == 0 ||
        std::strcmp(name, "NtDeleteObjectAuditAlarm") == 0 ||
        std::strcmp(name, "NtPrivilegeObjectAuditAlarm") == 0 ||
        std::strcmp(name, "NtPrivilegedServiceAuditAlarm") == 0) {
        if (std::strcmp(name, "NtInitializeRegistry") == 0) {
            static std::atomic<bool> s_reported{false};
            if (!s_reported.exchange(true)) {
                notify_boot_status("SMSS.EXE LIVE", "SYSTEM REGISTRY INITIALIZED");
            }
        }
        return st::SUCCESS;
    }

    if (std::strcmp(name, "NtGetCurrentProcessorNumber") == 0) {
        return 0;
    }
    if (std::strcmp(name, "NtGetCurrentProcessorNumberEx") == 0) {
        const u32 p = arg32(r, sp, 0);
        if (p && is_writable_mem32(p, 4)) write_u32(p, 0);
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtQueryTimerResolution") == 0) {
        const u32 a = arg32(r, sp, 0), b = arg32(r, sp, 1), c = arg32(r, sp, 2);
        if (a && is_writable_mem32(a, 4)) write_u32(a, 156250);
        if (b && is_writable_mem32(b, 4)) write_u32(b, 5000);
        if (c && is_writable_mem32(c, 4)) write_u32(c, 156250);
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtSetTimerResolution") == 0) {
        const u32 out = arg32(r, sp, 2);
        if (out && is_writable_mem32(out, 4)) write_u32(out, 156250);
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtGetMUIRegistryInfo") == 0) {
        return st::OBJECT_NAME_NOT_FOUND;
    }
    if (std::strcmp(name, "NtShutdownSystem") == 0) {
        PN_INFO("[wp81] NtShutdownSystem(action=%u) suppressed during bring-up", arg32(r, sp, 0));
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtMapCMFModule") == 0) {
        return 0xC0000098u;  // STATUS_FILE_INVALID (matches kernel/src/nt/system.cpp)
    }
    if (std::strcmp(name, "NtQueryDebugFilterState") == 0) {
        return st::SUCCESS;  // FALSE (matches kernel/src/nt/system.cpp)
    }
    if (std::strcmp(name, "NtQuerySystemEnvironmentValue") == 0 ||
        std::strcmp(name, "NtQuerySystemEnvironmentValueEx") == 0) {
        return 0xC0000100u;  // STATUS_VARIABLE_NOT_FOUND
    }
    if (std::strcmp(name, "NtSetSystemEnvironmentValue") == 0 ||
        std::strcmp(name, "NtSetSystemEnvironmentValueEx") == 0 ||
        std::strcmp(name, "NtAddBootEntry") == 0 ||
        std::strcmp(name, "NtModifyBootEntry") == 0 ||
        std::strcmp(name, "NtDeleteBootEntry") == 0 ||
        std::strcmp(name, "NtSetBootEntryOrder") == 0 ||
        std::strcmp(name, "NtSetBootOptions") == 0) {
        return st::NOT_SUPPORTED;
    }
    if (std::strcmp(name, "NtEnumerateBootEntries") == 0 ||
        std::strcmp(name, "NtEnumerateDriverEntries") == 0 ||
        std::strcmp(name, "NtQueryBootEntryOrder") == 0 ||
        std::strcmp(name, "NtQueryDriverEntryOrder") == 0) {
        const u32 len_ptr = arg32(r, sp, 1);
        if (!len_ptr || !is_writable_mem32(len_ptr, 4)) return st::ACCESS_VIOLATION;
        write_u32(len_ptr, 0);
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtEnumerateSystemEnvironmentValuesEx") == 0) {
        const u32 len_ptr = arg32(r, sp, 2);
        if (!len_ptr || !is_writable_mem32(len_ptr, 4)) return st::ACCESS_VIOLATION;
        write_u32(len_ptr, 0);
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtApphelpCacheControl") == 0) {
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtDisplayString") == 0) {
        const u32 us_addr = arg32(r, sp, 0);
        if (us_addr && is_valid_mem32(us_addr, sizeof(UnicodeString32))) {
            UnicodeString32 us{};
            std::memcpy(&us, reinterpret_cast<const void*>(static_cast<uintptr_t>(us_addr)), sizeof(us));
            std::string msg;
            if (us.Buffer && us.Length && is_valid_mem32(us.Buffer, us.Length)) {
                const auto* w = reinterpret_cast<const u16*>(static_cast<uintptr_t>(us.Buffer));
                for (u32 i = 0; i < us.Length / 2 && i < 256; ++i) {
                    msg.push_back(w[i] < 128 && w[i] >= 32 ? static_cast<char>(w[i]) : ' ');
                }
            }
            PN_INFO("[wp81-display] %s", msg.c_str());
        }
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtInitializeNlsFiles") == 0) {
        const u32 base_ptr = arg32(r, sp, 0);
        const u32 lcid_ptr = arg32(r, sp, 1);
        const u32 rev_ptr = arg32(r, sp, 2);
        const std::string p = find_sys32_file_icase(wp81_root_dir(), "locale.nls");
        if (p.empty()) return st::OBJECT_NAME_NOT_FOUND;
        u32 sz = 0;
        const u32 base = load_file_guest32_ro(p, &sz);
        if (!base) return st::NO_MEMORY;
        if (base_ptr && is_writable_mem32(base_ptr, 4)) write_u32(base_ptr, base);
        if (lcid_ptr && is_writable_mem32(lcid_ptr, 4)) write_u32(lcid_ptr, 0x0409u);
        if (rev_ptr && is_writable_mem32(rev_ptr, 8)) {
            write_u32(rev_ptr, 0);
            write_u32(rev_ptr + 4, 0);
        }
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtGetNlsSectionPtr") == 0) {
        const u32 type = arg32(r, sp, 0);
        const u32 id = arg32(r, sp, 1);
        const u32 base_ptr = arg32(r, sp, 3);
        const u32 size_ptr = arg32(r, sp, 4);
        std::string fname;
        if (type == 11) fname = "C_" + std::to_string(id) + ".NLS";
        else if (type == 9) fname = "SortDefault.nls";
        else if (type == 12) {
            fname = "normnfc.nls";
            if (id == 2) fname = "normnfd.nls";
            else if (id == 5) fname = "normnfkc.nls";
            else if (id == 6) fname = "normnfkd.nls";
            else if (id == 13) fname = "normidna.nls";
        } else {
            return st::OBJECT_NAME_NOT_FOUND;
        }
        const std::string p = find_sys32_file_icase(wp81_root_dir(), fname.c_str());
        if (p.empty()) return st::OBJECT_NAME_NOT_FOUND;
        u32 sz = 0;
        const u32 base = load_file_guest32_ro(p, &sz);
        if (!base) return st::NO_MEMORY;
        if (base_ptr && is_writable_mem32(base_ptr, 4)) write_u32(base_ptr, base);
        if (size_ptr && is_writable_mem32(size_ptr, 4)) write_u32(size_ptr, sz);
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtRaiseException") == 0) {
        const u32 rec_addr = arg32(r, sp, 0);
        const u32 ctx_addr = arg32(r, sp, 1);
        const u32 first_chance = arg32(r, sp, 2) & 1u;
        u32 code = 0xC0000005u, flags = 0, exc_addr = 0, nparams = 0;
        u32 p0 = 0, p1 = 0;
        if (rec_addr && is_valid_mem32(rec_addr, 20)) {
            code = read_u32(rec_addr + 0);
            flags = read_u32(rec_addr + 4);
            exc_addr = read_u32(rec_addr + 12);
            nparams = read_u32(rec_addr + 16);
            if (nparams >= 1 && is_valid_mem32(rec_addr + 20, 4)) p0 = read_u32(rec_addr + 20);
            if (nparams >= 2 && is_valid_mem32(rec_addr + 24, 4)) p1 = read_u32(rec_addr + 24);
        }
        u32 ctx_pc = 0, ctx_lr = 0, ctx_sp = 0;
        if (ctx_addr && is_valid_mem32(ctx_addr, 0x48)) {
            ctx_sp = read_u32(ctx_addr + 0x38);
            ctx_lr = read_u32(ctx_addr + 0x3C);
            ctx_pc = read_u32(ctx_addr + 0x40);
        }
        PN_INFO("[wp81] NtRaiseException(code=0x%08x flags=0x%x addr=0x%08x first=%u params=%u [0x%08x, 0x%08x] ctx_pc=0x%08x ctx_lr=0x%08x ctx_sp=0x%08x)",
                code, flags, exc_addr, first_chance, nparams, p0, p1, ctx_pc, ctx_lr, ctx_sp);
        if (g_verbose >= 1) {
            std::fprintf(stderr,
                         "[wp81] NtRaiseException(code=0x%08x flags=0x%x addr=0x%08x first=%u params=%u [0x%08x, 0x%08x] ctx_pc=0x%08x ctx_lr=0x%08x ctx_sp=0x%08x)\n",
                         code, flags, exc_addr, first_chance, nparams, p0, p1, ctx_pc, ctx_lr, ctx_sp);
            std::fflush(stderr);
        }
        st.terminated = true;
        st.exit_status = code;
        st.fault_reason = "unhandled exception";
        st.fault_addr = exc_addr;
        st.fault_pc = ctx_pc ? ctx_pc : st.r[15];
        return code;
    }

    if (std::strcmp(name, "NtDelayExecution") == 0) {
        const u32 interval_ptr = arg32(r, sp, 1);
        if (interval_ptr && is_valid_mem32(interval_ptr, 8)) {
            i64 iv = 0;
            std::memcpy(&iv, reinterpret_cast<const void*>(static_cast<uintptr_t>(interval_ptr)), 8);
            if (iv < 0) {
                const u64 us = static_cast<u64>(-iv) / 10ull;
                usleep(static_cast<useconds_t>(std::min<u64>(us, 500'000ull)));
            }
        }
        return st::SUCCESS;
    }

    if (std::strcmp(name, "NtTerminateProcess") == 0) {
        const u32 h = arg32(r, sp, 0);
        const u32 status = arg32(r, sp, 1);
        if (h == 0) {
            // RtlExitUserProcess calls NtTerminateProcess(NULL, status) first, then (-1, status).
            PN_INFO("[wp81] NtTerminateProcess(NULL, status=0x%08x, lr=0x%08x) -> continuing to self-exit",
                    status, st.lr_at_syscall);
            return st::SUCCESS;
        }
        if (h == 0xFFFFFFFFu) {
            st.terminated = true;
            st.process_terminated = true;
            st.exit_status = status;
            PN_INFO("[wp81] NtTerminateProcess(self, status=0x%08x, lr=0x%08x, syscalls=%llu)",
                    status, st.lr_at_syscall, static_cast<unsigned long long>(st.syscalls));
            dump_sys_ring();
            return st::SUCCESS;
        }
        if (t_self) {
            if (Handler fn = find_syscall_handler(name)) {
                ucontext_t uc{};
                uc.uc_mcontext.regs[0] = (h >= 0xFFFFFFF0u) ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h))) : static_cast<u64>(h);
                uc.uc_mcontext.regs[1] = status;
                Call c{&uc, t_self};
                return static_cast<NTSTATUS>(fn(c));
            }
        }
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtTerminateThread") == 0) {
        const u32 h = arg32(r, sp, 0);
        const u32 status = arg32(r, sp, 1);
        if (h == 0 || h == 0xFFFFFFFEu) {
            st.terminated = true;
            st.exit_status = status;
            PN_INFO("[wp81] NtTerminateThread(self, status=0x%08x)", status);
            return st::SUCCESS;
        }
        if (t_self) {
            if (Handler fn = find_syscall_handler(name)) {
                ucontext_t uc{};
                uc.uc_mcontext.regs[0] = (h >= 0xFFFFFFF0u) ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h))) : static_cast<u64>(h);
                uc.uc_mcontext.regs[1] = status;
                Call c{&uc, t_self};
                return static_cast<NTSTATUS>(fn(c));
            }
        }
        return st::SUCCESS;
    }

    if (std::strcmp(name, "NtQuerySystemInformation") == 0) {
        const u32 cls = arg32(r, sp, 0);
        const u32 buf = arg32(r, sp, 1);
        const u32 len = arg32(r, sp, 2);
        const u32 ret_ptr = arg32(r, sp, 3);
        if (cls == 0 || cls == 0x3E) {  // SystemBasicInformation / SystemEmulationBasicInformation (32-bit, 0x2C bytes)
            struct SysBasic32 {
                u32 Reserved;
                u32 TimerResolution;
                u32 PageSize;
                u32 NumberOfPhysicalPages;
                u32 LowestPhysicalPageNumber;
                u32 HighestPhysicalPageNumber;
                u32 AllocationGranularity;
                u32 MinimumUserModeAddress;
                u32 MaximumUserModeAddress;
                u32 ActiveProcessorsAffinityMask;
                u8 NumberOfProcessors;
                u8 Pad[3];
            };
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(SysBasic32));
            if (len < sizeof(SysBasic32) || !is_writable_mem32(buf, sizeof(SysBasic32))) return st::INFO_LENGTH_MISMATCH;
            SysBasic32 info{};
            info.TimerResolution = 156250;
            info.PageSize = 4096;
            info.NumberOfPhysicalPages = 512 * 1024;  // 2 GB
            info.LowestPhysicalPageNumber = 1;
            info.HighestPhysicalPageNumber = 512 * 1024;
            info.AllocationGranularity = 65536;
            info.MinimumUserModeAddress = 0x10000;
            info.MaximumUserModeAddress = kWp81MaxUserAddress - 1;
            info.ActiveProcessorsAffinityMask = 1;
            info.NumberOfProcessors = 1;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &info, sizeof(info));
            return st::SUCCESS;
        }
        if (cls == 1 || cls == 0x3F) {  // SystemProcessorInformation (12 bytes)
            struct SysProc32 { u16 Arch, Level, Rev, MaxProcs; u32 Features; };
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(SysProc32));
            if (len < sizeof(SysProc32) || !is_writable_mem32(buf, sizeof(SysProc32))) return st::INFO_LENGTH_MISMATCH;
            SysProc32 p{5, 7, 1, 1, 0};  // PROCESSOR_ARCHITECTURE_ARM
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &p, sizeof(p));
            return st::SUCCESS;
        }
        if (cls == 0x09) {  // SystemFlagsInformation (NtGlobalFlag)
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            if (len < 4 || !is_writable_mem32(buf, 4)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, 0);
            return st::SUCCESS;
        }
        if (cls == 0x1C) {  // SystemTimeAdjustmentInformation
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 12);
            if (len < 12 || !is_writable_mem32(buf, 12)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, 156250);
            write_u32(buf + 4, 156250);
            write_u32(buf + 8, 1);
            return st::SUCCESS;
        }
        if (cls == 0x23) {  // SystemKernelDebuggerInformation
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 2);
            if (len < 2 || !is_writable_mem32(buf, 2)) return st::INFO_LENGTH_MISMATCH;
            const u16 kd = 0x0100;  // Enabled=0, NotPresent=1
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &kd, 2);
            return st::SUCCESS;
        }
        if (cls == 0x32) {  // SystemRangeStartInformation (32-bit kernel start)
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            if (len < 4 || !is_writable_mem32(buf, 4)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, 0x80000000u);
            return st::SUCCESS;
        }
        if (cls == 0x3A) {  // SystemRecommendedSharedDataAlignment
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            if (len < 4 || !is_writable_mem32(buf, 4)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, 64);
            return st::SUCCESS;
        }
        if (cls == 0x37) {  // SystemNumaProcessorMap (32-bit SYSTEM_NUMA_INFORMATION: 0x108 bytes)
            const u32 need = 0x108;
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (len < 0x10 || !is_writable_mem32(buf, std::min(len, need))) return st::INFO_LENGTH_MISMATCH;
            const u32 fill = std::min(len, need);
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), 0, fill);
            write_u32(buf + 0, 0);  // HighestNodeNumber = 0 (single node)
            write_u32(buf + 8, 1);  // ActiveProcessorsAffinityMask[0] = 1
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, fill);
            return st::SUCCESS;
        }
        if (cls == 0x3C) {  // SystemNumaAvailableMemory
            const u32 need = 0x208;
            if (len < 0x10 || !is_writable_mem32(buf, std::min(len, need))) return st::INFO_LENGTH_MISMATCH;
            const u32 fill = std::min(len, need);
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), 0, fill);
            write_u32(buf + 0, 0);
            const u64 avail = 1024ull * 1024ull * 1024ull;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf + 8)), &avail, 8);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, fill);
            return st::SUCCESS;
        }
        if (cls == 0x49) {  // SystemLogicalProcessorInformation (32-bit: 3 * 24 = 72 bytes)
            struct LogProc32 { u32 Mask; u32 Relationship; u8 Union[16]; };
            static_assert(sizeof(LogProc32) == 24);
            const u32 need = sizeof(LogProc32) * 3;
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (len < need || !is_writable_mem32(buf, need)) return st::INFO_LENGTH_MISMATCH;
            LogProc32 entries[3]{};
            entries[0].Mask = 1; entries[0].Relationship = 0;  // RelationProcessorCore
            entries[1].Mask = 1; entries[1].Relationship = 1;  // RelationNumaNode (node 0)
            entries[2].Mask = 1; entries[2].Relationship = 3;  // RelationProcessorPackage
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), entries, sizeof(entries));
            return st::SUCCESS;
        }
        if (cls == 0x63) {  // SystemSystemDiskInformation (UnicodeString32)
            const std::u16string disk = u"\\Device\\Harddisk0\\DR0";
            const u32 need = static_cast<u32>(sizeof(UnicodeString32) + (disk.size() + 1) * 2);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (len < need || !is_writable_mem32(buf, need)) return st::INFO_LENGTH_MISMATCH;
            UnicodeString32 us{
                static_cast<u16>(disk.size() * 2),
                static_cast<u16>((disk.size() + 1) * 2),
                buf + static_cast<u32>(sizeof(UnicodeString32)),
            };
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &us, sizeof(us));
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(us.Buffer)), disk.data(), disk.size() * 2);
            u16 nul = 0;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(us.Buffer + disk.size() * 2)), &nul, 2);
            return st::SUCCESS;
        }
        if (cls == 0x67) {  // SystemCodeIntegrityInformation
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 8);
            if (len < 8 || !is_writable_mem32(buf, 8)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, 8);
            write_u32(buf + 4, 0x203u);
            return st::SUCCESS;
        }
        if (cls == 0x73) {  // SystemErrorPortTimeouts
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 8);
            if (len < 8 || !is_writable_mem32(buf, 8)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, 15000);
            write_u32(buf + 4, 10000);
            return st::SUCCESS;
        }
        if (cls == 0x8F) return 0x80430006u;  // STATUS_SECUREBOOT_NOT_ENABLED
        if (cls == 0x91) {  // SystemSecureBootInformation
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 2);
            if (len < 2 || !is_writable_mem32(buf, 2)) return st::INFO_LENGTH_MISMATCH;
            const u16 sb = 0;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &sb, 2);
            return st::SUCCESS;
        }
        if (cls == 0x9E) {  // SystemEnergyEstimationConfigInformation
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 1);
            if (len < 1 || !is_writable_mem32(buf, 1)) return st::INFO_LENGTH_MISMATCH;
            *reinterpret_cast<u8*>(static_cast<uintptr_t>(buf)) = 0;
            return st::SUCCESS;
        }
        if (cls == 0xA4) {  // SystemCodeIntegrityPolicyInformation
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 0x20);
            if (len < 0x20 || !is_writable_mem32(buf, 0x20)) return st::INFO_LENGTH_MISMATCH;
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), 0, 0x20);
            return st::SUCCESS;
        }
        if (cls == 0x7B) {  // SystemBasicPerformanceInformation32 (4 x u32 = 16 bytes)
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 16u);
            if (len < 16u || !is_writable_mem32(buf, 16u)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf + 0, 262144u);  // AvailablePages (~1 GB)
            write_u32(buf + 4, 65536u);   // CommittedPages (~256 MB)
            write_u32(buf + 8, 524288u);  // CommitLimit (~2 GB)
            write_u32(buf + 12, 65536u);  // PeakCommitment
            return st::SUCCESS;
        }
        if (cls == 0x62) {  // SystemSystemPartitionInformation
            return st::OBJECT_NAME_NOT_FOUND;
        }
        if (cls == 0x9D) {  // SystemManufacturingInformation32 {u64 options; UnicodeString32 profile;}
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 16u);
            if (len < 16u || !is_writable_mem32(buf, 16u)) return st::INFO_LENGTH_MISMATCH;
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), 0, 16u);
            return st::SUCCESS;
        }
        if (cls == 0x86) {  // SystemPolicyInformation: no dev/clip license installed
            // combase.dll checks HRESULT_FROM_NT(0xC000A281..0xC000A283) and treats it as S_OK (*out = 0).
            return static_cast<NTSTATUS>(0xC000A281u);
        }
        if (cls == 0x71) {  // SystemVhdBootInformation: not booted from a VHD
            // psmsrv.dll explicitly checks status == 0xC00001A9 to return IsVhdBoot() == FALSE.
            return static_cast<NTSTATUS>(0xC00001A9u);
        }
        if (cls == 0x15) {  // SystemFileCacheInformation32 (9 x u32 = 36 bytes)
            constexpr u32 kCacheInfoSz = 36u;
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, kCacheInfoSz);
            if (len < kCacheInfoSz || !is_writable_mem32(buf, kCacheInfoSz)) return st::INFO_LENGTH_MISMATCH;
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), 0, kCacheInfoSz);
            write_u32(buf + 0x00, 64u * 1024u * 1024u);   // CurrentSize
            write_u32(buf + 0x04, 64u * 1024u * 1024u);   // PeakSize
            write_u32(buf + 0x0C, 4u * 1024u * 1024u);    // MinimumWorkingSet
            write_u32(buf + 0x10, 256u * 1024u * 1024u);  // MaximumWorkingSet
            return st::SUCCESS;
        }
        if (cls == 0x05 || cls == 0x39) {  // SystemProcessInformation / Extended (32-bit ARMNT)
            struct ProcEntry32 {
                std::u16string name;
                u32 pid = 0;
                u32 parent = 0;
                u32 tid = 0;
                u32 session = 0;
            };
            std::vector<ProcEntry32> all;
            all.push_back({u"", 0u, 0u, 0u, 0u});
            all.push_back({u"System", 4u, 0u, 8u, 0u});
            {
                ke::Guard g;
                for (ke::Cell* c : ke::processes()) {
                    if (!c || c->ended) continue;
                    std::u16string path(c->nt_path.begin(), c->nt_path.end());
                    const size_t slash = path.rfind(u'\\');
                    std::u16string base = (slash != std::u16string::npos) ? path.substr(slash + 1) : path;
                    const u32 pid = static_cast<u32>(c->pid);
                    const u32 parent = static_cast<u32>(c->parent);
                    const u32 tid = c->main_tid ? static_cast<u32>(c->main_tid) : (pid + 4u);
                    all.push_back({std::move(base), pid, parent, tid, 1u});
                }
            }
            const u32 hdr_sz = 0xB8u;
            const u32 per_thread = (cls == 0x39) ? 0x60u : 0x40u;
            auto size_of = [&](const ProcEntry32& e) -> u32 {
                const u32 str_bytes = e.name.empty() ? 0u : static_cast<u32>((e.name.size() + 1u) * 2u);
                return (hdr_sz + per_thread + str_bytes + 7u) & ~7u;
            };
            u32 need = 0;
            for (const auto& e : all) need += size_of(e);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (len < need || !is_writable_mem32(buf, need)) return st::INFO_LENGTH_MISMATCH;
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), 0, need);
            u32 p = buf;
            for (size_t i = 0; i < all.size(); ++i) {
                const auto& e = all[i];
                const u32 sz = size_of(e);
                write_u32(p + 0x00, (i + 1 < all.size()) ? sz : 0u);  // NextEntryOffset
                write_u32(p + 0x04, 1u);                              // NumberOfThreads
                write_u32(p + 0x14, 1u);                              // NumberOfThreadsHighWatermark
                if (!e.name.empty()) {
                    const u32 text = p + hdr_sz + per_thread;
                    const u32 bytes = static_cast<u32>((e.name.size() + 1u) * 2u);
                    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(text)), e.name.c_str(), bytes);
                    const u16 ulen = static_cast<u16>(e.name.size() * 2u);
                    const u16 umax = static_cast<u16>(ulen + 2u);
                    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(p + 0x38)), &ulen, 2);
                    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(p + 0x3A)), &umax, 2);
                    write_u32(p + 0x3C, text);
                }
                const u32 prio = e.pid ? 8u : 0u;
                write_u32(p + 0x40, prio);      // BasePriority
                write_u32(p + 0x44, e.pid);     // UniqueProcessId
                write_u32(p + 0x48, e.parent);  // InheritedFromUniqueProcessId
                write_u32(p + 0x4C, 64u);       // HandleCount
                write_u32(p + 0x50, e.session); // SessionId
                const u32 t = p + hdr_sz;
                write_u32(t + 0x20, e.pid);     // ClientId.UniqueProcess
                write_u32(t + 0x24, e.tid);     // ClientId.UniqueThread
                write_u32(t + 0x28, prio);      // Priority
                write_u32(t + 0x2C, prio);      // BasePriority
                write_u32(t + 0x34, 5u);        // ThreadState = Waiting
                write_u32(t + 0x38, 6u);        // WaitReason = UserRequest
                p += sz;
            }
            return st::SUCCESS;
        }
        if (t_self && (cls == 0x02 || cls == 0x03 || cls == 0x07 || cls == 0x08 || cls == 0x09 ||
                       cls == 0x1C || cls == 0x24 || cls == 0x2C || cls == 0x53 || cls == 0x5A ||
                       cls == 0x66 || cls == 0x69 || cls == 0xB6)) {
            Handler fn = find_syscall_handler("NtQuerySystemInformation");
            if (fn) {
                ucontext_t uc{};
                uc.uc_mcontext.regs[0] = cls;
                uc.uc_mcontext.regs[1] = buf;
                uc.uc_mcontext.regs[2] = len;
                uc.uc_mcontext.regs[3] = ret_ptr;
                Call c{&uc, t_self};
                return static_cast<NTSTATUS>(fn(c));
            }
        }
        return st::INVALID_INFO_CLASS;
    }

    if (std::strcmp(name, "NtQuerySystemInformationEx") == 0) {
        const u32 cls = arg32(r, sp, 0);
        const u32 in_buf = arg32(r, sp, 1);
        const u32 in_len = arg32(r, sp, 2);
        const u32 out_buf = arg32(r, sp, 3);
        const u32 out_len = arg32(r, sp, 4);
        const u32 ret_ptr = arg32(r, sp, 5);
        if (cls == 0x6B) {  // SystemLogicalProcessorInformationEx (32-bit ARMNT)
            const u32 rel = (in_buf && in_len >= 4 && is_valid_mem32(in_buf, 4)) ? read_u32(in_buf) : 0xFFFFu;
            std::vector<u8> blob;
            auto push_u32_v = [&](u32 v) {
                const size_t pos = blob.size();
                blob.resize(pos + 4);
                std::memcpy(blob.data() + pos, &v, 4);
            };
            auto append_zeros = [&](size_t n) { blob.resize(blob.size() + n, 0); };
            auto append_proc_rel = [&](u32 rtype) {
                // Header (8) + PROCESSOR_RELATIONSHIP (24 + GROUP_AFFINITY(12) = 36) = 44 (0x2C)
                push_u32_v(rtype);
                push_u32_v(44);
                const size_t base = blob.size();
                append_zeros(36);
                blob[base + 22] = 1;  // GroupCount = 1 (u16 at +0x16)
                u32 mask = 1;
                std::memcpy(blob.data() + base + 24, &mask, 4);  // GroupMask[0].Mask = 1
            };
            auto append_numa_rel = [&]() {
                // Header (8) + NUMA_NODE_RELATIONSHIP (24 + GROUP_AFFINITY(12) = 36) = 44 (0x2C)
                push_u32_v(1);
                push_u32_v(44);
                const size_t base = blob.size();
                append_zeros(36);
                u32 mask = 1;
                std::memcpy(blob.data() + base + 24, &mask, 4);  // GroupMask.Mask = 1
            };
            auto append_group_rel = [&]() {
                // Header (8) + GROUP_RELATIONSHIP (24 + PROCESSOR_GROUP_INFO(44) = 68) = 76 (0x4C)
                push_u32_v(4);
                push_u32_v(76);
                const size_t base = blob.size();
                append_zeros(68);
                blob[base + 0] = 1;   // MaximumGroupCount = 1
                blob[base + 2] = 1;   // ActiveGroupCount = 1
                blob[base + 24] = 1;  // GroupInfo[0].MaximumProcessorCount = 1
                blob[base + 25] = 1;  // GroupInfo[0].ActiveProcessorCount = 1
                u32 mask = 1;
                std::memcpy(blob.data() + base + 24 + 40, &mask, 4);  // ActiveProcessorMask = 1
            };
            if (rel == 0xFFFFu) {
                append_proc_rel(0);
                append_numa_rel();
                append_proc_rel(3);
                append_group_rel();
            } else if (rel == 0 || rel == 3) {
                append_proc_rel(rel);
            } else if (rel == 1) {
                append_numa_rel();
            } else if (rel == 4) {
                append_group_rel();
            } else if (rel == 2) {
                // RelationCache: Header(8) + CACHE_RELATIONSHIP(32 + 12 = 44) = 52
                push_u32_v(2);
                push_u32_v(52);
                const size_t base = blob.size();
                append_zeros(44);
                blob[base + 0] = 1;  // Level 1
                blob[base + 1] = 4;  // Associativity
                blob[base + 2] = 64; // LineSize
                u32 csz = 32768, ctype = 2, mask = 1;
                std::memcpy(blob.data() + base + 4, &csz, 4);
                std::memcpy(blob.data() + base + 8, &ctype, 4);
                std::memcpy(blob.data() + base + 32, &mask, 4);
            }
            const u32 need = static_cast<u32>(blob.size());
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (out_len < need || !out_buf || !is_writable_mem32(out_buf, need)) return st::INFO_LENGTH_MISMATCH;
            if (need > 0) std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(out_buf)), blob.data(), need);
            return st::SUCCESS;
        }
        return st::INVALID_INFO_CLASS;
    }

    if (std::strcmp(name, "NtQueryInformationProcess") == 0) {
        const u32 h32 = arg32(r, sp, 0);
        const u32 cls = arg32(r, sp, 1);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret_ptr = arg32(r, sp, 4);
        const u64 h64 = (h32 >= 0xFFFFFFF0u) ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h32))) : static_cast<u64>(h32);
        auto rp = remote_process(h64);
        auto put_u32_info = [&](u32 val) -> NTSTATUS {
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            if (len < 4 || !is_writable_mem32(buf, 4)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, val);
            return st::SUCCESS;
        };
        auto put_ustr32_info = [&](const std::u16string& s) -> NTSTATUS {
            const u32 need = static_cast<u32>(sizeof(UnicodeString32) + (s.size() + 1) * 2);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (len < need || !is_writable_mem32(buf, need)) return st::INFO_LENGTH_MISMATCH;
            UnicodeString32 us{
                static_cast<u16>(s.size() * 2),
                static_cast<u16>((s.size() + 1) * 2),
                buf + static_cast<u32>(sizeof(UnicodeString32)),
            };
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &us, sizeof(us));
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(us.Buffer)), s.data(), s.size() * 2);
            u16 nul = 0;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(us.Buffer + s.size() * 2)), &nul, 2);
            return st::SUCCESS;
        };
        auto put_sec_img32 = [&](const SectionImageInformation& src) -> NTSTATUS {
            struct SecImg32 {
                u32 TransferAddress;
                u32 ZeroBits;
                u32 MaximumStackSize;
                u32 CommittedStackSize;
                u32 SubSystemType;
                u16 SubSystemMinorVersion;
                u16 SubSystemMajorVersion;
                u16 MinorOperatingSystemVersion;
                u16 MajorOperatingSystemVersion;
                u16 ImageCharacteristics;
                u16 DllCharacteristics;
                u16 Machine;
                u8 ImageContainsCode;
                u8 ImageFlags;
                u32 LoaderFlags;
                u32 ImageFileSize;
                u32 CheckSum;
            };
            static_assert(sizeof(SecImg32) == 0x30);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(SecImg32));
            if (len < sizeof(SecImg32) || !is_writable_mem32(buf, sizeof(SecImg32))) return st::INFO_LENGTH_MISMATCH;
            SecImg32 si{};
            si.TransferAddress = static_cast<u32>(src.TransferAddress);
            si.ZeroBits = src.ZeroBits;
            si.MaximumStackSize = static_cast<u32>(src.MaximumStackSize);
            si.CommittedStackSize = static_cast<u32>(src.CommittedStackSize);
            si.SubSystemType = src.SubSystemType;
            si.SubSystemMinorVersion = src.SubSystemMinorVersion;
            si.SubSystemMajorVersion = src.SubSystemMajorVersion;
            si.MinorOperatingSystemVersion = src.MinorOperatingSystemVersion;
            si.MajorOperatingSystemVersion = src.MajorOperatingSystemVersion;
            si.ImageCharacteristics = src.ImageCharacteristics;
            si.DllCharacteristics = src.DllCharacteristics;
            si.Machine = src.Machine;
            si.ImageContainsCode = src.ImageContainsCode;
            si.ImageFlags = src.ImageFlags;
            si.LoaderFlags = src.LoaderFlags;
            si.ImageFileSize = src.ImageFileSize;
            si.CheckSum = src.CheckSum;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &si, sizeof(si));
            return st::SUCCESS;
        };
        if (rp) {
            std::unique_lock lk(wait_mutex());
            const u32 exit_st = rp->status();
            lk.unlock();
            switch (cls) {
                case 0x00: {
                    u32 pbi[6] = {
                        exit_st,
                        static_cast<u32>(rp->peb32 ? rp->peb32 : rp->peb),
                        1u, 8u,
                        static_cast<u32>(rp->pid),
                        static_cast<u32>(rp->cell ? rp->cell->parent : process().pid),
                    };
                    if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 24);
                    if (len < 24 || !is_writable_mem32(buf, 24)) return st::INFO_LENGTH_MISMATCH;
                    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), pbi, sizeof(pbi));
                    return st::SUCCESS;
                }
                case 0x18: return put_u32_info(0);
                case 0x1A: return put_u32_info(0);
                case 0x1B: return put_ustr32_info(device_path(rp->image_path));
                case 0x25: return put_sec_img32(rp->image);
                case 0x2B: {
                    const std::u16string& ip = rp->image_path;
                    return put_ustr32_info(ip.rfind(u"\\??\\", 0) == 0 ? ip.substr(4) : ip);
                }
                case 0x3C: return put_ustr32_info(rp->command_line);
                default: break;
            }
        }
        switch (cls) {
            case 0x00: {  // ProcessBasicInformation32 (24 bytes, or 32 bytes for ExtendedBasic)
                const u32 pid = static_cast<u32>(process().pid ? process().pid : static_cast<u64>(getpid()) * 8u);
                u32 pbi[6] = {st::PENDING, st.peb32, 1, 8, pid, 4};
                if (len == 32 && is_writable_mem32(buf, 32) && read_u32(buf) >= 32) {
                    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf + 4)), pbi, sizeof(pbi));
                    write_u32(buf + 28, 0);  // Flags
                    if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 32);
                    return st::SUCCESS;
                }
                if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 24);
                if (len < 24 || !is_writable_mem32(buf, 24)) return st::INFO_LENGTH_MISMATCH;
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), pbi, sizeof(pbi));
                return st::SUCCESS;
            }
            case 0x01: {  // ProcessQuotaLimits / ProcessQuotaLimitsEx (32-bit: 0x20 or 0x38 bytes)
                const u32 n = (len >= 0x38u) ? 0x38u : 0x20u;
                if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, n);
                if (len < 0x20u || !is_writable_mem32(buf, n)) return st::INFO_LENGTH_MISMATCH;
                const u32 q[14] = {
                    0xFFFFFFFFu, 0xFFFFFFFFu, 0x32000u, 0x159000u,
                    0xFFFFFFFFu, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu,
                    0u, 0u, 0u, 0u, 0u, 0u,
                };
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), q, n);
                return st::SUCCESS;
            }
            case 0x03: {  // ProcessVmCounters / EX / EX2 (32-bit: 0x2C, 0x30, or 0x38 bytes)
                const u32 n = (len >= 0x38u) ? 0x38u : (len >= 0x30u) ? 0x30u : 0x2Cu;
                if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, n);
                if (len < 0x2Cu || !buf || !is_writable_mem32(buf, n)) return st::INFO_LENGTH_MISMATCH;
                const u32 v[14] = {
                    0x04000000u, 0x04000000u, 100u, 0x01000000u, 0x01000000u,
                    0u, 0u, 0u, 0u,
                    0x00800000u, 0x00800000u, 0x00800000u, 0x00800000u, 0u,
                };
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), v, n);
                return st::SUCCESS;
            }
            case 0x07: return put_u32_info(0);          // ProcessDebugPort
            case 0x0C: return put_u32_info(0);          // ProcessDefaultHardErrorMode
            case 0x14: return put_u32_info(static_cast<u32>(handles().snapshot().size()));  // ProcessHandleCount
            case 0x15: return put_u32_info(1);          // ProcessAffinityMask
            case 0x18: return put_u32_info(0);          // ProcessSessionInformation (SMSS = session 0)
            case 0x1A: return put_u32_info(0);          // ProcessWow64Information (native ARM32 = 0)
            case 0x1B: return put_ustr32_info(device_path(process().image_path));  // ProcessImageFileName
            case 0x1E: return st::PORT_NOT_SET;         // ProcessDebugObjectHandle
            case 0x1F: return put_u32_info(1);          // ProcessDebugFlags (not debugged)
            case 0x22: return put_u32_info(0x0Au);      // ProcessExecuteFlags (NX enabled, permanent)
            case 0x24: {                                // ProcessCookie (used by ntdll!LdrpInitSecurityCookie / RtlEncodePointer)
                const u32 pid_c = static_cast<u32>(process().pid ? process().pid : static_cast<u64>(getpid()) * 8u);
                const u32 cookie = (pid_c * 0x9E3779B1u) | 1u;
                return put_u32_info(cookie);
            }
            case 0x25: {                                // ProcessImageInformation (32-bit: 0x30 bytes)
                SectionImageInformation info = process().image;
                if (info.Machine == 0) {
                    if (auto sec = AddressSpace::get().section_at(process().image_base)) {
                        info = image_information(sec->img);
                        info.TransferAddress = process().image_base + sec->img.entry_rva;
                    }
                }
                return put_sec_img32(info);
            }
            case 0x2B: {                                // ProcessImageFileNameWin32
                const std::u16string& ip = process().image_path;
                const std::u16string dos = ip.rfind(u"\\??\\", 0) == 0 ? ip.substr(4) : ip;
                return put_ustr32_info(dos);
            }
            case 0x2D: return put_u32_info(0);          // ProcessAffinityUpdateMode
            case 0x34: {                                // ProcessMitigationPolicy {Policy, Flags}
                if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 8);
                if (len < 8 || !is_writable_mem32(buf, 8)) return st::INFO_LENGTH_MISMATCH;
                write_u32(buf + 4, 0);
                return st::SUCCESS;
            }
            case 0x3C: return put_ustr32_info(process().command_line);  // ProcessCommandLineInformation
            case 0x3D: {                                // ProcessProtectionInformation (1 byte)
                if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 1);
                if (len < 1 || !is_writable_mem32(buf, 1)) return st::INFO_LENGTH_MISMATCH;
                *reinterpret_cast<u8*>(static_cast<uintptr_t>(buf)) = 0;
                return st::SUCCESS;
            }
        }
        return st::INVALID_INFO_CLASS;
    }

    if (std::strcmp(name, "NtClose") == 0) {
        if (!t_self) return st::SUCCESS;
        const u32 h = arg32(r, sp, 0);
        Handler fn = find_syscall_handler("NtClose");
        if (!fn) return st::SUCCESS;
        ucontext_t uc{};
        uc.uc_mcontext.regs[0] = (h >= 0xFFFFFFF0u) ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h))) : static_cast<u64>(h);
        Call c{&uc, t_self};
        return static_cast<NTSTATUS>(fn(c));
    }

    // ---- Phase 2: 32->64 NT 6.3 thunking into PocketNT kernel/src/nt/* handlers ----
    if (!t_self) {
        handled = false;
        return st::NOT_IMPLEMENTED;
    }

    auto expand_handle = [](u32 h) -> u64 {
        return (h >= 0xFFFFFFF0u) ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h))) : static_cast<u64>(h);
    };

    auto call_nt64 = [](const char* nt_name, std::initializer_list<u64> args) -> NTSTATUS {
        Handler fn = find_syscall_handler(nt_name);
        if (!fn) return st::NOT_IMPLEMENTED;
        ucontext_t uc{};
        u64 stack_args[16]{};
        size_t i = 0;
        for (u64 a : args) {
            if (i < 8) uc.uc_mcontext.regs[i] = a;
            else if (i - 8 < 16) stack_args[i - 8] = a;
            ++i;
        }
        uc.uc_mcontext.sp = reinterpret_cast<uintptr_t>(stack_args);
        Call c{&uc, t_self};
        return static_cast<NTSTATUS>(fn(c));
    };

    thread_local ThunkScratch scratch;
    scratch.reset();

    auto widen_ustr = [&](u32 us32_addr) -> u64 {
        if (!us32_addr || !is_valid_mem32(us32_addr, sizeof(UnicodeString32))) return 0;
        UnicodeString32 u32s{};
        std::memcpy(&u32s, reinterpret_cast<const void*>(static_cast<uintptr_t>(us32_addr)), sizeof(u32s));
        auto* u64s = scratch.alloc<UnicodeString>(1);
        if (!u64s) return 0;
        u64s->Length = u32s.Length;
        u64s->MaximumLength = u32s.MaximumLength;
        u64s->Buffer = static_cast<u64>(u32s.Buffer);
        return reinterpret_cast<u64>(u64s);
    };

    auto widen_sd = [&](u32 sd32_addr) -> u64 {
        if (!sd32_addr || !is_valid_mem32(sd32_addr, 20)) return 0;
        u16 control = 0;
        std::memcpy(&control, reinterpret_cast<const void*>(static_cast<uintptr_t>(sd32_addr + 2)), 2);
        if (control & 0x8000u) {  // SE_SELF_RELATIVE: identical 32-bit/64-bit header layout
            return static_cast<u64>(sd32_addr);
        }
        // Absolute 32-bit SECURITY_DESCRIPTOR (20 bytes) -> 64-bit absolute SECURITY_DESCRIPTOR (40 bytes)
        auto* sd64 = scratch.alloc<u8>(40);
        if (!sd64) return 0;
        std::memcpy(sd64, reinterpret_cast<const void*>(static_cast<uintptr_t>(sd32_addr)), 4);
        const u64 owner = read_u32(sd32_addr + 4);
        const u64 group = read_u32(sd32_addr + 8);
        const u64 sacl = read_u32(sd32_addr + 12);
        const u64 dacl = read_u32(sd32_addr + 16);
        std::memcpy(sd64 + 8, &owner, 8);
        std::memcpy(sd64 + 16, &group, 8);
        std::memcpy(sd64 + 24, &sacl, 8);
        std::memcpy(sd64 + 32, &dacl, 8);
        return reinterpret_cast<u64>(sd64);
    };

    auto widen_oa = [&](u32 oa32_addr) -> u64 {
        if (!oa32_addr || !is_valid_mem32(oa32_addr, sizeof(ObjectAttributes32))) return 0;
        ObjectAttributes32 a32{};
        std::memcpy(&a32, reinterpret_cast<const void*>(static_cast<uintptr_t>(oa32_addr)), sizeof(a32));
        auto* a64 = scratch.alloc<ObjectAttributes>(1);
        if (!a64) return 0;
        a64->Length = sizeof(ObjectAttributes);
        a64->RootDirectory = expand_handle(a32.RootDirectory);
        a64->ObjectName = a32.ObjectName ? widen_ustr(a32.ObjectName) : 0;
        a64->Attributes = a32.Attributes;
        a64->SecurityDescriptor = a32.SecurityDescriptor ? widen_sd(a32.SecurityDescriptor) : 0;
        a64->SecurityQualityOfService = static_cast<u64>(a32.SecurityQualityOfService);
        return reinterpret_cast<u64>(a64);
    };

    auto narrow_iosb = [](u32 iosb32_addr) -> u64 {
        return iosb32_addr ? (static_cast<u64>(iosb32_addr) | kNarrowBlock) : 0;
    };

    // -- Remote/self memory read & write --
    if (std::strcmp(name, "NtReadVirtualMemory") == 0 ||
        std::strcmp(name, "NtWriteVirtualMemory") == 0) {
        const u64 proc = expand_handle(arg32(r, sp, 0));
        const u64 base = static_cast<u64>(arg32(r, sp, 1));
        const u64 buf = static_cast<u64>(arg32(r, sp, 2));
        const u64 len = static_cast<u64>(arg32(r, sp, 3));
        const u32 out32 = arg32(r, sp, 4);
        u64* done64 = out32 ? scratch.alloc<u64>(1) : nullptr;
        if (done64) *done64 = 0;
        const NTSTATUS s = call_nt64(name, {proc, base, buf, len, reinterpret_cast<u64>(done64)});
        if (out32 && done64 && is_writable_mem32(out32, 4)) {
            write_u32(out32, static_cast<u32>(*done64));
        }
        if (!nt_success(s)) {
            PN_INFO("[wp81-vm] %s(h=0x%llx base=0x%llx len=0x%llx) -> 0x%08x",
                    name, static_cast<unsigned long long>(proc),
                    static_cast<unsigned long long>(base),
                    static_cast<unsigned long long>(len), s);
        }
        return s;
    }

    // -- File I/O --
    if (std::strcmp(name, "NtCreateFile") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtCreateFile", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            narrow_iosb(arg32(r, sp, 3)),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
            arg32(r, sp, 10),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        if (!nt_success(s) && g_verbose >= 1 && st.syscalls <= 2500) {
            const u32 oa32 = arg32(r, sp, 2);
            std::string fname = "(unnamed)";
            if (oa32 && is_valid_mem32(oa32, sizeof(ObjectAttributes32))) {
                const u32 us_addr = read_u32(oa32 + 8);
                if (us_addr && is_valid_mem32(us_addr, sizeof(UnicodeString32))) {
                    UnicodeString32 us{};
                    std::memcpy(&us, reinterpret_cast<const void*>(static_cast<uintptr_t>(us_addr)), sizeof(us));
                    if (us.Buffer && us.Length && !(us.Length & 1u) && is_valid_mem32(us.Buffer, us.Length)) {
                        fname.clear();
                        const auto* chars = reinterpret_cast<const u16*>(static_cast<uintptr_t>(us.Buffer));
                        for (u32 i = 0; i < us.Length / 2 && i < 512; ++i) {
                            fname.push_back(chars[i] >= 32 && chars[i] < 128 ? static_cast<char>(chars[i]) : '?');
                        }
                    }
                }
            }
            std::fprintf(stderr, "[wp81] NtCreateFile failed name=\"%s\" status=0x%08x\n", fname.c_str(), s);
            std::fflush(stderr);
        }
        return s;
    }
    if (std::strcmp(name, "NtCreateNamedPipeFile") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtCreateNamedPipeFile", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            narrow_iosb(arg32(r, sp, 3)),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
            arg32(r, sp, 10),
            arg32(r, sp, 11),
            arg32(r, sp, 12),
            arg32(r, sp, 13),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtOpenProcess") == 0 || std::strcmp(name, "NtOpenThread") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        const u32 cid32 = arg32(r, sp, 3);
        auto* h64 = scratch.alloc<u64>(1);
        auto* cid64 = scratch.alloc<u64>(2);
        if (!h64 || !cid64) return st::NO_MEMORY;
        if (cid32 && is_valid_mem32(cid32, sizeof(ClientId32))) {
            cid64[0] = read_u32(cid32 + 0);
            cid64[1] = read_u32(cid32 + 4);
        } else {
            cid64[0] = 0;
            cid64[1] = 0;
        }
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            cid32 ? reinterpret_cast<u64>(cid64) : 0,
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtAreMappedFilesTheSame") == 0) {
        return call_nt64("NtAreMappedFilesTheSame", {
            arg32(r, sp, 0),
            arg32(r, sp, 1),
        });
    }
    if (std::strcmp(name, "NtOpenFile") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        const u32 access = arg32(r, sp, 1);
        const u32 oa32_addr = arg32(r, sp, 2);
        const u32 iosb32_addr = arg32(r, sp, 3);
        const u32 share = arg32(r, sp, 4);
        const u32 opts = arg32(r, sp, 5);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtOpenFile", {
            reinterpret_cast<u64>(h64),
            access,
            widen_oa(oa32_addr),
            narrow_iosb(iosb32_addr),
            share,
            opts,
        });
        if (s == 0xC0000034u && (access & 0x01000000u) != 0u) {
            std::u16string u16path;
            std::string path;
            bool root_zero = false;
            if (oa32_addr && is_valid_mem32(oa32_addr, sizeof(ObjectAttributes32))) {
                ObjectAttributes32 a32{};
                std::memcpy(&a32, reinterpret_cast<const void*>(static_cast<uintptr_t>(oa32_addr)), sizeof(a32));
                root_zero = (a32.RootDirectory == 0u);
                if (a32.ObjectName && is_valid_mem32(a32.ObjectName, sizeof(UnicodeString32))) {
                    UnicodeString32 u32s{};
                    std::memcpy(&u32s, reinterpret_cast<const void*>(static_cast<uintptr_t>(a32.ObjectName)), sizeof(u32s));
                    const u32 nchars = u32s.Length / 2u;
                    if (u32s.Buffer && nchars > 0u && nchars < 512u && is_valid_mem32(u32s.Buffer, nchars * 2u)) {
                        const auto* wbuf = reinterpret_cast<const u16*>(static_cast<uintptr_t>(u32s.Buffer));
                        u16path.reserve(nchars);
                        path.reserve(nchars);
                        for (u32 i = 0; i < nchars; ++i) {
                            const u16 ch = wbuf[i];
                            u16path.push_back(static_cast<char16_t>(ch));
                            path.push_back((ch >= 0x20u && ch < 0x7Fu) ? static_cast<char>(ch) : '?');
                        }
                    }
                }
            }
            if (root_zero && !u16path.empty()) {
                std::string low;
                low.reserve(path.size());
                for (char ch : path) low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
                const bool is_data = (low.size() > 12 && low.compare(0, 12, "\\??\\c:\\data\\") == 0);
                const bool is_pdata = (low.size() > 19 && low.compare(0, 19, "\\??\\c:\\programdata\\") == 0);
                if ((is_data || is_pdata) && low.find("..") == std::string::npos) {
                    std::u16string rel = u16path.substr(6);  // strip "\??\C:"
                    while (rel.size() > 1 && rel.back() == u'\\') rel.pop_back();
                    const auto slash = rel.find_last_of(u'\\');
                    const std::u16string leaf = (slash == std::u16string::npos) ? rel : rel.substr(slash + 1);
                    if (!leaf.empty() && leaf.find(u'.') == std::u16string::npos) {
                        pn::make_folder_on_c(rel);
                        s = call_nt64("NtOpenFile", {
                            reinterpret_cast<u64>(h64),
                            access,
                            widen_oa(oa32_addr),
                            narrow_iosb(iosb32_addr),
                            share,
                            opts,
                        });
                        static std::atomic<u32> s_autocreate_logs{0};
                        if (s_autocreate_logs.fetch_add(1, std::memory_order_relaxed) < 30u) {
                            PN_INFO("[wp81-open-autocreate] NtOpenFile(access=0x%08x path=\"%s\") -> retry=0x%08x",
                                    access, path.c_str(), s);
                        }
                    }
                }
            }
            if (s == 0xC0000034u) {
                static std::atomic<u32> s_open_miss_logs{0};
                if (s_open_miss_logs.fetch_add(1, std::memory_order_relaxed) < 15u) {
                    PN_INFO("[wp81-open-miss] NtOpenFile(access=0x%08x path=\"%s\") -> 0xc0000034", access, path.c_str());
                }
            }
        }
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtReadFile") == 0 || std::strcmp(name, "NtWriteFile") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            narrow_iosb(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
        });
    }
    if (std::strcmp(name, "NtReadFileScatter") == 0 || std::strcmp(name, "NtWriteFileGather") == 0) {
        const bool is_write = (name[2] == 'W');
        const u32 seg_arr = arg32(r, sp, 5);
        const u32 len = arg32(r, sp, 6);
        if (len > 256u * 1024u * 1024u) return st::INVALID_PARAMETER;
        const u32 nseg = (len + 4095u) / 4096u;
        std::vector<u64> segs;
        if (nseg > 0) {
            if (!seg_arr || !is_valid_mem32(seg_arr, nseg * 8u)) return st::ACCESS_VIOLATION;
            segs.resize(nseg);
            u32 left = len;
            for (u32 i = 0; i < nseg; ++i) {
                const u32 pg = read_u32(seg_arr + i * 8u);
                const u32 chunk = std::min<u32>(left, 4096u);
                if (!(is_write ? is_valid_mem32(pg, chunk) : is_writable_mem32(pg, chunk))) {
                    return st::ACCESS_VIOLATION;
                }
                segs[i] = static_cast<u64>(pg);
                left -= chunk;
            }
        }
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            narrow_iosb(arg32(r, sp, 4)),
            nseg ? reinterpret_cast<u64>(segs.data()) : 0ull,
            len,
            arg32(r, sp, 7),
            arg32(r, sp, 8),
        });
    }
    if (std::strcmp(name, "NtSetInformationFile") == 0) {
        const u32 cls = arg32(r, sp, 4);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        if (cls == 30 || cls == 61) {  // FileCompletionInformation / FileReplaceCompletionInformation
            if (len < 8 || !is_valid_mem32(buf, 8)) return st::INFO_LENGTH_MISMATCH;
            auto* info64 = scratch.alloc<u64>(2);
            if (!info64) return st::NO_MEMORY;
            const u32 port32 = read_u32(buf + 0);
            info64[0] = port32 ? expand_handle(port32) : 0;
            info64[1] = static_cast<u64>(read_u32(buf + 4));
            return call_nt64(name, {
                expand_handle(arg32(r, sp, 0)),
                narrow_iosb(arg32(r, sp, 1)),
                reinterpret_cast<u64>(info64),
                16,
                cls,
            });
        }
        if (cls == 10 || cls == 11 || cls == 65) {  // FileRenameInformation(Ex) / FileLinkInformation
            if (len < 12 || !is_valid_mem32(buf, 12)) return st::INFO_LENGTH_MISMATCH;
            const u32 flags32 = read_u32(buf + 0);
            const u32 root32 = read_u32(buf + 4);
            const u32 nlen = read_u32(buf + 8);
            if (nlen > len - 12 || !is_valid_mem32(buf + 12, nlen)) return st::INFO_LENGTH_MISMATCH;
            const u32 len64 = 20u + nlen;
            auto* info64 = scratch.alloc<u8>(len64);
            if (!info64) return st::NO_MEMORY;
            std::memset(info64, 0, 20u);
            std::memcpy(info64 + 0, &flags32, 4);
            const u64 root64 = root32 ? expand_handle(root32) : 0ull;
            std::memcpy(info64 + 8, &root64, 8);
            std::memcpy(info64 + 16, &nlen, 4);
            if (nlen) {
                std::memcpy(info64 + 20, reinterpret_cast<const void*>(static_cast<uintptr_t>(buf + 12)), nlen);
            }
            return call_nt64(name, {
                expand_handle(arg32(r, sp, 0)),
                narrow_iosb(arg32(r, sp, 1)),
                reinterpret_cast<u64>(info64),
                len64,
                cls,
            });
        }
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            narrow_iosb(arg32(r, sp, 1)),
            buf,
            len,
            cls,
        });
    }
    if (std::strcmp(name, "NtQueryInformationFile") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            narrow_iosb(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtQueryAttributesFile") == 0 || std::strcmp(name, "NtQueryFullAttributesFile") == 0) {
        return call_nt64(name, {
            widen_oa(arg32(r, sp, 0)),
            arg32(r, sp, 1),
        });
    }
    if (std::strcmp(name, "NtQueryDirectoryFile") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            narrow_iosb(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            widen_ustr(arg32(r, sp, 9)),
            arg32(r, sp, 10),
        });
    }
    if (std::strcmp(name, "NtNotifyChangeDirectoryFile") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            narrow_iosb(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
        });
    }
    if (std::strcmp(name, "NtDeviceIoControlFile") == 0 || std::strcmp(name, "NtFsControlFile") == 0) {
        const u32 ioctl = arg32(r, sp, 5);
        u64 in_buf64 = arg32(r, sp, 6);
        u32 in_len = arg32(r, sp, 7);
        if (std::strcmp(name, "NtDeviceIoControlFile") == 0 && ioctl == 0x22E028u &&
            in_len >= 12u && in_len < 24u && is_valid_mem32(static_cast<u32>(in_buf64), 12u)) {
            u8* b64 = scratch.alloc<u8>(24);
            if (!b64) return st::NO_MEMORY;
            std::memset(b64, 0, 24);
            const u32 in_buf32 = static_cast<u32>(in_buf64);
            const u64 h64 = expand_handle(read_u32(in_buf32 + 0));
            const u32 what = read_u32(in_buf32 + 4);
            const u32 sd32 = read_u32(in_buf32 + 8);
            const u64 sd64 = sd32 ? widen_sd(sd32) : 0;
            std::memcpy(b64 + 0, &h64, 8);
            std::memcpy(b64 + 8, &what, 4);
            std::memcpy(b64 + 16, &sd64, 8);
            in_buf64 = reinterpret_cast<u64>(b64);
            in_len = 24u;
        }
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            narrow_iosb(arg32(r, sp, 4)),
            ioctl,
            in_buf64,
            in_len,
            arg32(r, sp, 8),
            arg32(r, sp, 9),
        });
    }

    // -- Sections / DLL mapping --
    if (std::strcmp(name, "NtCreateSection") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtCreateSection", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            expand_handle(arg32(r, sp, 6)),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtOpenSection") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        const u32 oa_addr = arg32(r, sp, 2);
        if (g_verbose >= 1 && oa_addr && is_valid_mem32(oa_addr, sizeof(ObjectAttributes32))) {
            ObjectAttributes32 oa{};
            std::memcpy(&oa, reinterpret_cast<const void*>(static_cast<uintptr_t>(oa_addr)), sizeof(oa));
            std::string object_name = "(unnamed)";
            if (oa.ObjectName && is_valid_mem32(oa.ObjectName, sizeof(UnicodeString32))) {
                UnicodeString32 us{};
                std::memcpy(&us, reinterpret_cast<const void*>(static_cast<uintptr_t>(oa.ObjectName)), sizeof(us));
                if (us.Buffer && us.Length && !(us.Length & 1u) && is_valid_mem32(us.Buffer, us.Length)) {
                    object_name.clear();
                    const auto* chars = reinterpret_cast<const u16*>(static_cast<uintptr_t>(us.Buffer));
                    for (u32 i = 0; i < us.Length / 2 && i < 512; ++i) {
                        object_name.push_back(chars[i] >= 32 && chars[i] < 128 ? static_cast<char>(chars[i]) : '?');
                    }
                }
            }
            std::fprintf(stderr, "[wp81] NtOpenSection name=\"%s\" access=0x%08x attrs=0x%08x\n",
                         object_name.c_str(), arg32(r, sp, 1), oa.Attributes);
            std::fflush(stderr);
        }
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtOpenSection", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(oa_addr),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtMapViewOfSection") == 0) {
        const u32 base_ptr = arg32(r, sp, 2);
        const u32 view_ptr = arg32(r, sp, 6);
        auto* base64 = scratch.alloc<u64>(1);
        auto* view64 = scratch.alloc<u64>(1);
        if (!base64 || !view64) return st::NO_MEMORY;
        *base64 = (base_ptr && is_valid_mem32(base_ptr, 4)) ? read_u32(base_ptr) : 0;
        *view64 = (view_ptr && is_valid_mem32(view_ptr, 4)) ? read_u32(view_ptr) : 0;
        u64 zero_bits = arg32(r, sp, 3);
        if (zero_bits == 0) zero_bits = 1;  // Keep mapped views < 2 GB (32-bit WP8.1 user space)
        NTSTATUS s = call_nt64("NtMapViewOfSection", {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            reinterpret_cast<u64>(base64),
            zero_bits,
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            reinterpret_cast<u64>(view64),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
        });
        if (base_ptr && is_writable_mem32(base_ptr, 4)) write_u32(base_ptr, static_cast<u32>(*base64));
        if (view_ptr && is_writable_mem32(view_ptr, 4)) write_u32(view_ptr, static_cast<u32>(*view64));
        if (nt_success(s) && (arg32(r, sp, 1) == 0 || arg32(r, sp, 1) == 0xFFFFFFFFu)) {
            invalidate_jit_cache();
        }
        if (nt_success(s) && *base64 > 0 && *base64 < kWp81MaxUserAddress) {
            auto obj = handles().get(expand_handle(arg32(r, sp, 0)));
            if (obj && obj->type == ObjType::Section) {
                auto* sec = static_cast<Section*>(obj.get());
                if (sec->image) {
                    std::string bname = !sec->host_path.empty() ? sec->host_path : narrow(sec->nt_path);
                    const size_t sl = bname.find_last_of("/\\");
                    if (sl != std::string::npos) bname = bname.substr(sl + 1);
                    if (::strcasecmp(bname.c_str(), "user32.dll") == 0 ||
                        ::strcasecmp(bname.c_str(), "gdi32.dll") == 0 ||
                        ::strcasecmp(bname.c_str(), "minuser.dll") == 0 ||
                        ::strcasecmp(bname.c_str(), "dcomp.dll") == 0 ||
                        ::strcasecmp(bname.c_str(), "win32u.dll") == 0 ||
                        ::strcasecmp(bname.c_str(), "d3d11.dll") == 0 ||
                        ::strcasecmp(bname.c_str(), "dxgi.dll") == 0) {
                        static std::mutex s_w32_mu;
                        static std::unordered_set<std::string> s_w32_done;
                        std::string low = bname;
                        for (char& ch : low) ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
                        bool need = false;
                        {
                            std::lock_guard<std::mutex> lk(s_w32_mu);
                            need = s_w32_done.insert(low).second;
                        }
                        if (need) bind_syscalls_arm32(*base64, bname.c_str());
                    }
                }
            }
        }
        return s;
    }
    if (std::strcmp(name, "NtUnmapViewOfSection") == 0 ||
        std::strcmp(name, "NtUnmapViewOfSectionEx") == 0) {
        const u32 proc_h = arg32(r, sp, 0);
        const NTSTATUS s = call_nt64("NtUnmapViewOfSection", {expand_handle(proc_h), arg32(r, sp, 1)});
        if (nt_success(s) && (proc_h == 0 || proc_h == 0xFFFFFFFFu)) invalidate_jit_cache();
        return s;
    }
    if (std::strcmp(name, "NtQuerySection") == 0) {
        const u64 h = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret_ptr = arg32(r, sp, 4);
        NTSTATUS s = st::SUCCESS;
        auto sec = ref_as<Section>(h, ObjType::Section, s);
        if (!sec) return s;
        if (cls == 0) {  // SectionBasicInformation32 (16 bytes)
            struct SecBasic32 { u32 BaseAddress; u32 Attributes; u64 Size; };
            static_assert(sizeof(SecBasic32) == 16);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(SecBasic32));
            if (len < sizeof(SecBasic32) || !is_writable_mem32(buf, sizeof(SecBasic32))) return st::INFO_LENGTH_MISMATCH;
            SecBasic32 sb{0, sec->attrs, sec->size};
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &sb, sizeof(sb));
            return st::SUCCESS;
        }
        if (cls == 1) {  // SectionImageInformation32 (48 bytes = 0x30)
            if (!sec->image) return st::SECTION_NOT_IMAGE;
            struct SecImg32 {
                u32 TransferAddress;
                u32 ZeroBits;
                u32 MaximumStackSize;
                u32 CommittedStackSize;
                u32 SubSystemType;
                u16 SubSystemMinorVersion;
                u16 SubSystemMajorVersion;
                u16 MinorOperatingSystemVersion;
                u16 MajorOperatingSystemVersion;
                u16 ImageCharacteristics;
                u16 DllCharacteristics;
                u16 Machine;
                u8 ImageContainsCode;
                u8 ImageFlags;
                u32 LoaderFlags;
                u32 ImageFileSize;
                u32 CheckSum;
            };
            static_assert(sizeof(SecImg32) == 0x30);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(SecImg32));
            if (len < sizeof(SecImg32) || !is_writable_mem32(buf, sizeof(SecImg32))) return st::INFO_LENGTH_MISMATCH;
            const auto& img = sec->img;
            SecImg32 si{};
            si.TransferAddress = static_cast<u32>(img.image_base + img.entry_rva);
            si.MaximumStackSize = static_cast<u32>(img.stack_reserve);
            si.CommittedStackSize = static_cast<u32>(img.stack_commit);
            si.SubSystemType = img.subsystem;
            si.SubSystemMinorVersion = img.subsystem_minor;
            si.SubSystemMajorVersion = img.subsystem_major;
            si.MinorOperatingSystemVersion = img.os_minor;
            si.MajorOperatingSystemVersion = img.os_major;
            si.ImageCharacteristics = img.characteristics;
            si.DllCharacteristics = img.dll_characteristics;
            si.Machine = img.machine;
            si.ImageContainsCode = img.contains_code ? 1 : 0;
            si.LoaderFlags = img.loader_flags;
            si.ImageFileSize = img.file_size;
            si.CheckSum = img.checksum;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &si, sizeof(si));
            return st::SUCCESS;
        }
        if (cls == 2) {  // SectionRelocationInformation (4-byte i32 relocation delta)
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            if (len < 4 || !is_writable_mem32(buf, 4)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, 0);
            return st::SUCCESS;
        }
        return st::INVALID_INFO_CLASS;
    }

    // -- Registry --
    if (std::strcmp(name, "NtOpenKey") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtOpenKey", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtOpenKeyEx") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtOpenKeyEx", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtCreateKey") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtCreateKey", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            widen_ustr(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtQueryValueKey") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            widen_ustr(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
    }
    if (std::strcmp(name, "NtSetValueKey") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            widen_ustr(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
    }
    if (std::strcmp(name, "NtEnumerateKey") == 0 || std::strcmp(name, "NtEnumerateValueKey") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
    }
    if (std::strcmp(name, "NtQueryKey") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtDeleteKey") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtNotifyChangeKey") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            static_cast<u64>(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
        });
    }
    if (std::strcmp(name, "NtNotifyChangeMultipleKeys") == 0) {
        const u32 count = arg32(r, sp, 1);
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            count,
            count ? widen_oa(arg32(r, sp, 2)) : 0,
            expand_handle(arg32(r, sp, 3)),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            static_cast<u64>(arg32(r, sp, 6)),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
            arg32(r, sp, 10),
            arg32(r, sp, 11),
        });
    }
    if (std::strcmp(name, "NtQueryMultipleValueKey") == 0) {
        const u32 entries32 = arg32(r, sp, 1);
        const u32 count = arg32(r, sp, 2);
        if (count == 0 || count > 256 || !is_writable_mem32(entries32, count * 16u)) {
            return st::INVALID_PARAMETER;
        }
        auto* entries64 = scratch.alloc<u8>(static_cast<size_t>(count) * 0x18u);
        if (!entries64) return st::NO_MEMORY;
        for (u32 i = 0; i < count; ++i) {
            const u64 name64 = widen_ustr(read_u32(entries32 + i * 16u));
            std::memcpy(entries64 + static_cast<size_t>(i) * 0x18u, &name64, 8);
        }
        NTSTATUS s = call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            reinterpret_cast<u64>(entries64),
            count,
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
        if (nt_success(s) || s == st::BUFFER_OVERFLOW) {
            for (u32 i = 0; i < count; ++i) {
                const u8* e64 = entries64 + static_cast<size_t>(i) * 0x18u;
                u32 dlen = 0, doff = 0, dtype = 0;
                std::memcpy(&dlen, e64 + 8, 4);
                std::memcpy(&doff, e64 + 12, 4);
                std::memcpy(&dtype, e64 + 16, 4);
                write_u32(entries32 + i * 16u + 4u, dlen);
                write_u32(entries32 + i * 16u + 8u, doff);
                write_u32(entries32 + i * 16u + 12u, dtype);
            }
        }
        return s;
    }

    // -- Sync & Wait --
    if (std::strcmp(name, "NtCreateEvent") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtOpenEvent") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtSetEvent") == 0 || std::strcmp(name, "NtResetEvent") == 0 || std::strcmp(name, "NtClearEvent") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtWaitForSingleObject") == 0) {
        if (g_verbose >= 1 && st.syscalls <= 2500) {
            std::fprintf(stderr, "[wp81-wait #%llu] NtWaitForSingleObject(h=%08x alert=%u timeout=%08x)\n",
                         static_cast<unsigned long long>(st.syscalls), arg32(r, sp, 0), arg32(r, sp, 1), arg32(r, sp, 2));
            std::fflush(stderr);
        }
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2)});
    }
    if (std::strcmp(name, "NtWaitForMultipleObjects") == 0) {
        const u32 count = arg32(r, sp, 0);
        const u32 arr32 = arg32(r, sp, 1);
        if (g_verbose >= 1 && st.syscalls <= 2500) {
            std::fprintf(stderr, "[wp81-wait #%llu] NtWaitForMultipleObjects(count=%u arr=%08x type=%u timeout=%08x)\n",
                         static_cast<unsigned long long>(st.syscalls), count, arr32, arg32(r, sp, 2), arg32(r, sp, 4));
            std::fflush(stderr);
        }
        if (count == 0 || count > 64 || !is_valid_mem32(arr32, count * 4)) return st::INVALID_PARAMETER;
        auto* arr64 = scratch.alloc<u64>(count);
        if (!arr64) return st::NO_MEMORY;
        for (u32 i = 0; i < count; ++i) arr64[i] = expand_handle(read_u32(arr32 + i * 4));
        return call_nt64(name, {
            count,
            reinterpret_cast<u64>(arr64),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtCreateMutant") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtReleaseMutant") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtCreateSemaphore") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtReleaseSemaphore") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2)});
    }

    // -- Object Manager & Security --
    if (std::strcmp(name, "NtOpenDirectoryObject") == 0 || std::strcmp(name, "NtCreateDirectoryObject") == 0 ||
        std::strcmp(name, "NtCreateDirectoryObjectEx") == 0 || std::strcmp(name, "NtOpenSymbolicLinkObject") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            expand_handle(arg32(r, sp, 3)),
            arg32(r, sp, 4),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtOpenPrivateNamespace") == 0 ||
        std::strcmp(name, "NtCreatePrivateNamespace") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        *h64 = 0;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),  // boundary descriptor pointer (32-bit layout)
        });
        if (nt_success(s) && h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtDeletePrivateNamespace") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtQueryObject") == 0) {
        const u64 h = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret_ptr = arg32(r, sp, 4);
        if (cls == 0 || cls == 4) {  // ObjectBasicInformation (56 bytes), ObjectHandleFlagInformation (2 bytes)
            return call_nt64(name, {h, cls, buf, len, ret_ptr});
        }
        std::shared_ptr<Object> obj;
        if (h == kCurrentProcess) obj = process_ref();
        else if (h == kCurrentThread) obj = find_thread(t_self->tid);
        else obj = handles().get(h);
        if (!obj) return st::INVALID_HANDLE;
        if (cls == 1) {  // ObjectNameInformation (UnicodeString32 + UTF-16)
            std::u16string oname = obj->name;
            if (obj->type == ObjType::File) {
                oname = pn::file_device_path(obj.get());
            }
            const u32 need = static_cast<u32>(sizeof(UnicodeString32) + (oname.empty() ? 0 : (oname.size() + 1) * 2));
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (len < need || !is_writable_mem32(buf, need)) return st::INFO_LENGTH_MISMATCH;
            UnicodeString32 us{};
            if (!oname.empty()) {
                us.Length = static_cast<u16>(oname.size() * 2);
                us.MaximumLength = static_cast<u16>((oname.size() + 1) * 2);
                us.Buffer = buf + static_cast<u32>(sizeof(UnicodeString32));
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(us.Buffer)), oname.data(), oname.size() * 2);
                u16 nul = 0;
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(us.Buffer + oname.size() * 2)), &nul, 2);
            }
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &us, sizeof(us));
            return st::SUCCESS;
        }
        if (cls == 2) {  // ObjectTypeInformation32 (UNICODE_STRING32 + 0x58 fixed fields + UTF-16 name)
            const std::u16string tn = widen(type_name(obj->type));
            constexpr u32 kExtra = 0x58u;
            const u32 hdr = static_cast<u32>(sizeof(UnicodeString32)) + kExtra;
            const u32 need = hdr + static_cast<u32>((tn.size() + 1) * 2);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need);
            if (len < need || !buf || !is_writable_mem32(buf, need)) return st::INFO_LENGTH_MISMATCH;
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), 0, need);
            UnicodeString32 us{
                static_cast<u16>(tn.size() * 2),
                static_cast<u16>((tn.size() + 1) * 2),
                buf + hdr,
            };
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &us, sizeof(us));
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf + hdr)), tn.data(), tn.size() * 2);
            return st::SUCCESS;
        }
        return st::INVALID_INFO_CLASS;
    }
    if (std::strcmp(name, "NtSetInformationObject") == 0 ||
        std::strcmp(name, "NtMakeTemporaryObject") == 0 ||
        std::strcmp(name, "NtMakePermanentObject") == 0 ||
        std::strcmp(name, "NtCreatePagingFile") == 0 ||
        std::strcmp(name, "NtSerializeBoot") == 0 ||
        std::strcmp(name, "NtSetSystemInformation") == 0 ||
        std::strcmp(name, "NtSetDefaultHardErrorPort") == 0 ||
        std::strcmp(name, "NtRegisterThreadTerminatePort") == 0 ||
        std::strcmp(name, "NtAlpcDeletePortSection") == 0 ||
        std::strcmp(name, "NtAlpcDeleteResourceReserve") == 0 ||
        std::strcmp(name, "NtAlpcDeleteSecurityContext") == 0 ||
        std::strcmp(name, "NtAlpcRevokeSecurityContext") == 0) {
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtDeleteFile") == 0) {
        return call_nt64(name, {widen_oa(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtQueryEvent") == 0 || std::strcmp(name, "NtPowerInformation") == 0) {
        return call_nt64(name, {
            std::strcmp(name, "NtQueryEvent") == 0 ? expand_handle(arg32(r, sp, 0)) : static_cast<u64>(arg32(r, sp, 0)),
            arg32(r, sp, 1), arg32(r, sp, 2), arg32(r, sp, 3), arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtResumeThread") == 0 ||
        std::strcmp(name, "NtAlertResumeThread") == 0 ||
        std::strcmp(name, "NtSuspendThread") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtQueryDirectoryObject") == 0) {
        const u32 ret_ptr = arg32(r, sp, 6);
        if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 0);
        return 0x8000001Au;  // STATUS_NO_MORE_ENTRIES
    }
    if (std::strcmp(name, "NtQuerySymbolicLinkObject") == 0) {
        const u32 target32 = arg32(r, sp, 1);
        const u64 target64 = widen_ustr(target32);
        NTSTATUS s = call_nt64(name, {expand_handle(arg32(r, sp, 0)), target64, arg32(r, sp, 2)});
        if (nt_success(s) && target64 && target32 && is_writable_mem32(target32, sizeof(UnicodeString32))) {
            auto* u64s = reinterpret_cast<UnicodeString*>(target64);
            UnicodeString32 u32s{u64s->Length, u64s->MaximumLength, static_cast<u32>(u64s->Buffer)};
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(target32)), &u32s, sizeof(u32s));
        }
        return s;
    }
    if (std::strcmp(name, "NtOpenProcessToken") == 0) {
        const u32 h_ptr = arg32(r, sp, 2);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), reinterpret_cast<u64>(h64)});
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtOpenProcessTokenEx") == 0) {
        const u32 h_ptr = arg32(r, sp, 3);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2), reinterpret_cast<u64>(h64)});
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtQueryInformationToken") == 0) {
        const u64 tok = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret_ptr = arg32(r, sp, 4);

        // Pointer-bearing token classes: token.cpp writes 64-bit pointers / 16-byte SID_AND_ATTRIBUTES.
        // Narrow to 32-bit pointers / 8-byte SID_AND_ATTRIBUTES32 and rebase pointers into `buf`.
        const bool is_ptr_attr = (cls == 1 || cls == 25);  // TokenUser, TokenIntegrityLevel
        const bool is_single_ptr = (cls == 4 || cls == 5 || cls == 6 || cls == 31);  // Owner, PrimaryGroup, DefaultDacl, AppContainerSid
        const bool is_groups = (cls == 2 || cls == 11 || cls == 28 || cls == 30 || cls == 37);  // TOKEN_GROUPS*
        if (is_ptr_attr || is_single_ptr || is_groups) {
            std::vector<u8> tmp(4096);
            u32 ret64 = 0;
            NTSTATUS s = call_nt64(name, {
                tok,
                cls,
                reinterpret_cast<u64>(tmp.data()),
                static_cast<u64>(tmp.size()),
                reinterpret_cast<u64>(&ret64),
            });
            if (s == st::BUFFER_TOO_SMALL && ret64 > tmp.size() && ret64 <= 0x100000u) {
                tmp.assign(ret64, 0);
                s = call_nt64(name, {
                    tok,
                    cls,
                    reinterpret_cast<u64>(tmp.data()),
                    static_cast<u64>(tmp.size()),
                    reinterpret_cast<u64>(&ret64),
                });
            }
            if (!nt_success(s)) return s;

            const u64 base64 = reinterpret_cast<u64>(tmp.data());
            auto rd_u64 = [&](u32 off) -> u64 {
                u64 v = 0;
                std::memcpy(&v, tmp.data() + off, 8);
                return v;
            };
            auto rd_u32 = [&](u32 off) -> u32 {
                u32 v = 0;
                std::memcpy(&v, tmp.data() + off, 4);
                return v;
            };

            if (is_ptr_attr) {
                constexpr u32 kHdr64 = 16;
                constexpr u32 kHdr32 = 8;
                const u32 payload_len = (ret64 > kHdr64) ? (ret64 - kHdr64) : 0;
                const u32 need32 = kHdr32 + payload_len;
                if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need32);
                if (!buf || len < need32) return st::BUFFER_TOO_SMALL;
                if (!is_writable_mem32(buf, need32)) return st::ACCESS_VIOLATION;
                if (payload_len) {
                    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf + kHdr32)),
                                tmp.data() + kHdr64, payload_len);
                }
                const u64 ptr64 = rd_u64(0);
                const u32 attr = rd_u32(8);
                const u32 ptr32 = (ptr64 >= base64 + kHdr64 && ptr64 < base64 + ret64)
                                      ? static_cast<u32>(buf + kHdr32 + (ptr64 - (base64 + kHdr64)))
                                      : 0u;
                write_u32(buf + 0, ptr32);
                write_u32(buf + 4, attr);
                return st::SUCCESS;
            }
            if (is_single_ptr) {
                constexpr u32 kHdr64 = 8;
                constexpr u32 kHdr32 = 4;
                const u32 payload_len = (ret64 > kHdr64) ? (ret64 - kHdr64) : 0;
                const u32 need32 = kHdr32 + payload_len;
                if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need32);
                if (!buf || len < need32) return st::BUFFER_TOO_SMALL;
                if (!is_writable_mem32(buf, need32)) return st::ACCESS_VIOLATION;
                if (payload_len) {
                    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf + kHdr32)),
                                tmp.data() + kHdr64, payload_len);
                }
                const u64 ptr64 = rd_u64(0);
                const u32 ptr32 = (ptr64 >= base64 + kHdr64 && ptr64 < base64 + ret64)
                                      ? static_cast<u32>(buf + kHdr32 + (ptr64 - (base64 + kHdr64)))
                                      : 0u;
                write_u32(buf + 0, ptr32);
                return st::SUCCESS;
            }
            // is_groups
            if (ret64 < 8) return st::INFO_LENGTH_MISMATCH;
            const u32 count = rd_u32(0);
            if (count > 4096 || ret64 < 8u + 16u * count) return st::INFO_LENGTH_MISMATCH;
            const u32 hdr64 = 8u + 16u * count;
            const u32 hdr32 = 4u + 8u * count;
            const u32 payload_len = ret64 - hdr64;
            const u32 need32 = hdr32 + payload_len;
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, need32);
            if (!buf || len < need32) return st::BUFFER_TOO_SMALL;
            if (!is_writable_mem32(buf, need32)) return st::ACCESS_VIOLATION;
            if (payload_len) {
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf + hdr32)),
                            tmp.data() + hdr64, payload_len);
            }
            write_u32(buf + 0, count);
            for (u32 i = 0; i < count; ++i) {
                const u64 ptr64 = rd_u64(8u + 16u * i);
                const u32 attr = rd_u32(8u + 16u * i + 8u);
                const u32 ptr32 = (ptr64 >= base64 + hdr64 && ptr64 < base64 + ret64)
                                      ? static_cast<u32>(buf + hdr32 + (ptr64 - (base64 + hdr64)))
                                      : 0u;
                write_u32(buf + 4u + 8u * i, ptr32);
                write_u32(buf + 4u + 8u * i + 4u, attr);
            }
            return st::SUCCESS;
        }

        return call_nt64(name, {
            tok,
            cls,
            buf,
            len,
            ret_ptr,
        });
    }
    if (std::strcmp(name, "NtDuplicateObject") == 0) {
        const u32 h_ptr = arg32(r, sp, 3);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            expand_handle(arg32(r, sp, 2)),
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }

    // -- Time / Thread / Process / Misc --
    if (std::strcmp(name, "NtQuerySystemTime") == 0 ||
        std::strcmp(name, "NtAllocateLocallyUniqueId") == 0) {
        return call_nt64(name, {arg32(r, sp, 0)});
    }
    if (std::strcmp(name, "NtQueryDefaultLocale") == 0 ||
        std::strcmp(name, "NtSetDefaultLocale") == 0) {
        return call_nt64(name, {arg32(r, sp, 0), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtQueryDefaultUILanguage") == 0 ||
        std::strcmp(name, "NtQueryInstallUILanguage") == 0 ||
        std::strcmp(name, "NtSetDefaultUILanguage") == 0) {
        return call_nt64(name, {arg32(r, sp, 0)});
    }
    if (std::strcmp(name, "NtYieldExecution") == 0) {
        return call_nt64(name, {});
    }
    if (std::strcmp(name, "NtQueryInformationThread") == 0) {
        const u32 cls = arg32(r, sp, 1);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret_ptr = arg32(r, sp, 4);
        if (cls == 0) {  // ThreadBasicInformation32 (28 bytes)
            struct Tbi32 { u32 ExitStatus, Teb, Pid, Tid, Affinity; i32 Priority, BasePriority; };
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, sizeof(Tbi32));
            if (len < sizeof(Tbi32) || !is_writable_mem32(buf, sizeof(Tbi32))) return st::INFO_LENGTH_MISMATCH;
            const u32 h32 = arg32(r, sp, 0);
            std::shared_ptr<Thread> th_obj;
            if (h32 != 0xFFFFFFFEu) {
                auto o = handles().get(h32);
                if (!o) return st::INVALID_HANDLE;
                if (o->type != ObjType::Thread) return st::OBJECT_TYPE_MISMATCH;
                th_obj = std::static_pointer_cast<Thread>(o);
            }
            Thread* th = th_obj ? th_obj.get() : t_self;
            u32 exit_st = st::PENDING;
            u32 teb32 = st.teb32;
            u32 pid32 = static_cast<u32>(process().pid ? process().pid : static_cast<u64>(getpid()) * 8u);
            u32 tid32 = static_cast<u32>(static_cast<u64>(gettid()) * 8u + 4u);
            i32 base_prio = 8;
            {
                std::lock_guard lk(wait_mutex());
                exit_st = th ? (th->exited ? th->exit_status : (th->remote ? th->remote->status() : st::PENDING)) : st::PENDING;
                teb32 = (th && th->teb) ? static_cast<u32>(th->teb) : ((th == t_self || !th) ? st.teb32 : 0u);
                pid32 = static_cast<u32>((th && th->remote) ? th->remote->pid : (process().pid ? process().pid : static_cast<u64>(getpid()) * 8u));
                tid32 = static_cast<u32>((th && th->tid) ? th->tid : static_cast<u64>(gettid()) * 8u + 4u);
                base_prio = th ? (8 + th->priority) : 8;
            }
            Tbi32 tbi{exit_st, teb32, pid32, tid32, 1, base_prio, base_prio};
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), &tbi, sizeof(tbi));
            return st::SUCCESS;
        }
        if (cls == 1) {  // ThreadTimes (32 bytes, identical 32/64)
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 32);
            if (len < 32 || !is_writable_mem32(buf, 32)) return st::INFO_LENGTH_MISMATCH;
            u64 times[4] = {0, 0, 10000, 10000};
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), times, sizeof(times));
            return st::SUCCESS;
        }
        if (cls == 9) {  // ThreadQuerySetWin32StartAddress (4 bytes)
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            if (len < 4 || !is_writable_mem32(buf, 4)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, static_cast<u32>(process().image_base));
            return st::SUCCESS;
        }
        if (cls == 0x0C || cls == 0x10 || cls == 0x12 || cls == 0x14) {
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            if (len < 4 || !is_writable_mem32(buf, 4)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, (cls == 0x0C && wp81_live_threads() <= 1) ? 1u : 0u);
            return st::SUCCESS;
        }
        if (cls == 0x11) {
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 1);
            if (len < 1 || !is_writable_mem32(buf, 1)) return st::INFO_LENGTH_MISMATCH;
            *reinterpret_cast<u8*>(static_cast<uintptr_t>(buf)) = 0;
            return st::SUCCESS;
        }
        if (cls == 0x18) {  // ThreadPagePriority (4 bytes)
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            if (len < 4 || !is_writable_mem32(buf, 4)) return st::INFO_LENGTH_MISMATCH;
            write_u32(buf, t_self ? t_self->page_priority : 5u);
            return st::SUCCESS;
        }
        return st::INVALID_INFO_CLASS;
    }
    if (std::strcmp(name, "NtSetInformationThread") == 0) {
        const u32 cls = arg32(r, sp, 1);
        const u32 in = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        if (cls == 5) {  // ThreadImpersonationToken
            if (len != 4 || !is_valid_mem32(in, 4)) return st::INFO_LENGTH_MISMATCH;
            auto* tok64 = scratch.alloc<u64>(1);
            if (!tok64) return st::NO_MEMORY;
            const u32 h32 = read_u32(in);
            *tok64 = h32 ? expand_handle(h32) : 0;
            return call_nt64(name, {expand_handle(arg32(r, sp, 0)), 5, reinterpret_cast<u64>(tok64), 8});
        }
        if (cls == 3 || cls == 0x16 || cls == 0x18 || cls == 0x19) {
            return call_nt64(name, {expand_handle(arg32(r, sp, 0)), cls, in, len});
        }
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtSetInformationProcess") == 0) {
        const u32 cls = arg32(r, sp, 1);
        const u32 in = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        if (cls == 0x29) {  // ProcessThreadStackAllocation32: {u32 ReserveSize, u32 ZeroBits, u32 StackBaseOut}
            if ((len != 12 && len != 20) || !is_writable_mem32(in, len)) return st::INFO_LENGTH_MISMATCH;
            const u32 off = len - 12;
            u64 base = 0, sz = read_u32(in + off);
            VmPlacement where{};
            where.highest = kWp81MaxUserAddress - 1;
            NTSTATUS s = AddressSpace::get().allocate(base, sz, MEM_RESERVE, PAGE_READWRITE, where);
            if (nt_success(s)) write_u32(in + off + 8, static_cast<u32>(base));
            return s;
        }
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtCreateSymbolicLinkObject") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            widen_ustr(arg32(r, sp, 3)),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtOpenMutant") == 0 ||
        std::strcmp(name, "NtOpenSemaphore") == 0 ||
        std::strcmp(name, "NtCreateKeyedEvent") == 0 ||
        std::strcmp(name, "NtOpenKeyedEvent") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtWaitForKeyedEvent") == 0 || std::strcmp(name, "NtReleaseKeyedEvent") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
        });
    }
    if (std::strcmp(name, "NtWaitForAlertByThreadId") == 0) {
        return call_nt64(name, {arg32(r, sp, 0), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtAlertThreadByThreadId") == 0) {
        return call_nt64(name, {arg32(r, sp, 0)});
    }
    if (std::strcmp(name, "NtCreateWaitCompletionPacket") == 0 ||
        std::strcmp(name, "NtCreateIoCompletion") == 0 ||
        std::strcmp(name, "NtOpenIoCompletion") == 0 ||
        std::strcmp(name, "NtCreateTimer") == 0 ||
        std::strcmp(name, "NtOpenTimer") == 0 ||
        std::strcmp(name, "NtCreateTimer2") == 0 ||
        std::strcmp(name, "NtCreateIRTimer") == 0 ||
        std::strcmp(name, "NtOpenSession") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtAllocateReserveObject") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            widen_oa(arg32(r, sp, 1)),
            arg32(r, sp, 2),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtAssociateWaitCompletionPacket") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            expand_handle(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
        });
    }
    if (std::strcmp(name, "NtCancelWaitCompletionPacket") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtSetIoCompletion") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2), arg32(r, sp, 3), arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtSetIoCompletionEx") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)), expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2), arg32(r, sp, 3), arg32(r, sp, 4), arg32(r, sp, 5),
        });
    }
    if (std::strcmp(name, "NtSetTimer") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2),
            arg32(r, sp, 3), arg32(r, sp, 4), arg32(r, sp, 5), arg32(r, sp, 6),
        });
    }
    if (std::strcmp(name, "NtSetTimerEx") == 0) {
        const u64 h = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 info32 = arg32(r, sp, 2);
        const u32 len32 = arg32(r, sp, 3);
        if (cls != 0) return st::INVALID_INFO_CLASS;
        if (len32 < 0x20 || !info32 || !is_valid_mem32(info32, 0x20)) return st::INFO_LENGTH_MISMATCH;
        auto* info64 = scratch.alloc<u8>(0x30);
        if (!info64) return st::NO_MEMORY;
        std::memset(info64, 0, 0x30);
        // 32-bit TIMER_SET_COALESCABLE_TIMER_INFO (0x20) -> 64-bit (0x30):
        // +0x00 DueTime(8), +0x08 ApcRoutine(4->8@0x08), +0x0C ApcContext(4->8@0x10),
        // +0x10 WakeContext(4->8@0x18), +0x14 Period(4@0x20), +0x18 TolerableDelay(4@0x24),
        // +0x1C PreviousState(4->8@0x28)
        std::memcpy(info64 + 0x00, reinterpret_cast<const void*>(static_cast<uintptr_t>(info32)), 8);
        const u64 apc = read_u32(info32 + 0x08);
        const u64 ctx = read_u32(info32 + 0x0C);
        const u64 wake = read_u32(info32 + 0x10);
        const u32 period = read_u32(info32 + 0x14);
        const u32 delay = read_u32(info32 + 0x18);
        const u64 prev = read_u32(info32 + 0x1C);
        std::memcpy(info64 + 0x08, &apc, 8);
        std::memcpy(info64 + 0x10, &ctx, 8);
        std::memcpy(info64 + 0x18, &wake, 8);
        std::memcpy(info64 + 0x20, &period, 4);
        std::memcpy(info64 + 0x24, &delay, 4);
        std::memcpy(info64 + 0x28, &prev, 8);
        return call_nt64(name, {h, 0, reinterpret_cast<u64>(info64), 0x30});
    }
    if (std::strcmp(name, "NtSetTimer2") == 0) {
        const u32 due32 = arg32(r, sp, 1);
        u64 due_arg = due32;
        if (due32 && is_valid_mem32(due32, 8)) {
            i64 due = 0;
            std::memcpy(&due, reinterpret_cast<const void*>(static_cast<uintptr_t>(due32)), 8);
            // Positive value well below FILETIME epoch (~1.34e17) is an absolute InterruptTime.
            if (due > 0 && due < 10000000000000000ll) {
                i64 delta = due - static_cast<i64>(interrupt_time_100ns());
                if (delta < 10000) delta = 10000;  // >= 1ms floor prevents 0ms timer spin
                auto* due64 = scratch.alloc<i64>(1);
                if (due64) {
                    *due64 = -delta;
                    due_arg = reinterpret_cast<u64>(due64);
                }
            }
        }
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), due_arg, arg32(r, sp, 2), arg32(r, sp, 3)});
    }
    if (std::strcmp(name, "NtCancelTimer") == 0 || std::strcmp(name, "NtCancelTimer2") == 0 ||
        std::strcmp(name, "NtSetIRTimer") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2), arg32(r, sp, 3)});
    }
    if (std::strcmp(name, "NtQueryTimer") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2), arg32(r, sp, 3), arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtRemoveIoCompletion") == 0) {
        auto* key64 = scratch.alloc<u64>(1);
        auto* apc64 = scratch.alloc<u64>(1);
        auto* iosb64 = scratch.alloc<u64>(2);
        if (!key64 || !apc64 || !iosb64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            reinterpret_cast<u64>(key64),
            reinterpret_cast<u64>(apc64),
            reinterpret_cast<u64>(iosb64),
            arg32(r, sp, 4),
        });
        if (s == st::SUCCESS) {
            const u32 kp = arg32(r, sp, 1), ap = arg32(r, sp, 2), ip = arg32(r, sp, 3);
            if (kp && is_writable_mem32(kp, 4)) write_u32(kp, static_cast<u32>(*key64));
            if (ap && is_writable_mem32(ap, 4)) write_u32(ap, static_cast<u32>(*apc64));
            if (ip && is_writable_mem32(ip, 8)) {
                write_u32(ip, static_cast<u32>(iosb64[0]));
                write_u32(ip + 4, static_cast<u32>(iosb64[1]));
            }
        }
        return s;
    }
    if (std::strcmp(name, "NtRemoveIoCompletionEx") == 0) {
        const u32 out32 = arg32(r, sp, 1);
        const u32 count = std::min<u32>(std::max<u32>(1, arg32(r, sp, 2)), 64u);
        const u32 removed_ptr = arg32(r, sp, 3);
        auto* out64 = scratch.alloc<u64>(count * 4);
        auto* rem = scratch.alloc<u32>(1);
        if (!out64 || !rem) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            reinterpret_cast<u64>(out64),
            count,
            reinterpret_cast<u64>(rem),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
        if (s == st::SUCCESS) {
            const u32 n = std::min(*rem, count);
            for (u32 i = 0; i < n; ++i) {
                const u32 dst = out32 + i * 16;
                if (is_writable_mem32(dst, 16)) {
                    write_u32(dst + 0, static_cast<u32>(out64[i * 4 + 0]));
                    write_u32(dst + 4, static_cast<u32>(out64[i * 4 + 1]));
                    write_u32(dst + 8, static_cast<u32>(out64[i * 4 + 2]));
                    write_u32(dst + 12, static_cast<u32>(out64[i * 4 + 3]));
                }
            }
            if (removed_ptr && is_writable_mem32(removed_ptr, 4)) write_u32(removed_ptr, n);
        }
        return s;
    }
    if (std::strcmp(name, "NtCreateWorkerFactory") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        *h64 = 0;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            expand_handle(arg32(r, sp, 3)),
            expand_handle(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
        });
        if (nt_success(s) && h_ptr && is_writable_mem32(h_ptr, 4)) {
            write_u32(h_ptr, static_cast<u32>(*h64));
        }
        return s;
    }
    if (std::strcmp(name, "NtSetInformationWorkerFactory") == 0) {
        const u64 wf = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 info = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        if (cls == 10) {  // WorkerFactoryStackInformation: {u32 reserve, u32 commit} -> u64[2]
            if (len != 8 || !info || !is_valid_mem32(info, 8)) return st::INFO_LENGTH_MISMATCH;
            auto* info64 = scratch.alloc<u64>(2);
            if (!info64) return st::NO_MEMORY;
            info64[0] = read_u32(info + 0);
            info64[1] = read_u32(info + 4);
            return call_nt64(name, {wf, 10, reinterpret_cast<u64>(info64), 16});
        }
        return call_nt64(name, {wf, cls, info, len});
    }
    if (std::strcmp(name, "NtQueryInformationWorkerFactory") == 0) {
        const u64 wf = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret_ptr = arg32(r, sp, 4);
        if (cls == 7) {  // WorkerFactoryBasicInformation
            constexpr u32 kSize32 = 0x60;
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, kSize32);
            if (len < 0x58 || !buf || !is_writable_mem32(buf, std::min(len, kSize32))) {
                return st::INFO_LENGTH_MISMATCH;
            }
            auto* tmp = scratch.alloc<u8>(0x78);
            auto* ret64 = scratch.alloc<u32>(1);
            if (!tmp || !ret64) return st::NO_MEMORY;
            std::memset(tmp, 0, 0x78);
            *ret64 = 0;
            NTSTATUS s = call_nt64(name, {wf, 7, reinterpret_cast<u64>(tmp), 0x78, reinterpret_cast<u64>(ret64)});
            if (!nt_success(s)) return s;
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), 0, std::min(len, kSize32));
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), tmp, 0x38);
            auto rd64 = [&](u32 off) -> u32 {
                u64 v = 0;
                std::memcpy(&v, tmp + off, 8);
                return static_cast<u32>(v);
            };
            auto rd32 = [&](u32 off) -> u32 {
                u32 v = 0;
                std::memcpy(&v, tmp + off, 4);
                return v;
            };
            write_u32(buf + 0x40, rd64(0x48));  // StartRoutine
            write_u32(buf + 0x44, rd64(0x50));  // StartParameter
            write_u32(buf + 0x48, rd64(0x58));  // ProcessId
            write_u32(buf + 0x4C, rd64(0x60));  // StackReserve
            write_u32(buf + 0x50, rd64(0x68));  // StackCommit
            write_u32(buf + 0x54, rd32(0x70));  // LastThreadCreationStatus
            return st::SUCCESS;
        }
        return st::INVALID_INFO_CLASS;
    }
    if (std::strcmp(name, "NtWaitForWorkViaWorkerFactory") == 0) {
        const u64 wf = expand_handle(arg32(r, sp, 0));
        const u32 out32 = arg32(r, sp, 1);
        const u32 count = std::min<u32>(std::max<u32>(1, arg32(r, sp, 2)), 64u);
        const u32 ret_ptr = arg32(r, sp, 3);
        const u32 def32 = arg32(r, sp, 4);
        u64 def64_addr = 0;
        if (def32 && is_valid_mem32(def32, 16)) {
            auto* def64 = scratch.alloc<u8>(24);
            if (!def64) return st::NO_MEMORY;
            std::memset(def64, 0, 24);
            const u64 msg = static_cast<u64>(read_u32(def32 + 0x00));
            const u64 port = expand_handle(read_u32(def32 + 0x04));
            const u32 msg_flags = read_u32(def32 + 0x08) | 0x80000000u;  // kFrom32
            const u32 flags = read_u32(def32 + 0x0C);
            if (g_verbose >= 1 && (flags & 1u) && msg && is_valid_mem32(static_cast<u32>(msg), 0x18)) {
                static std::atomic<u32> s_wf_def_logs{0};
                if (s_wf_def_logs.fetch_add(1, std::memory_order_relaxed) < 20) {
                    const u32 m32 = static_cast<u32>(msg);
                    u16 dlen = 0, type = 0;
                    std::memcpy(&dlen, reinterpret_cast<const void*>(static_cast<uintptr_t>(m32 + 0)), 2);
                    std::memcpy(&type, reinterpret_cast<const void*>(static_cast<uintptr_t>(m32 + 4)), 2);
                    const u32 mid = read_u32(m32 + 16);
                    const u32 nwords = std::min<u32>(12, dlen / 4);
                    char words[160]{};
                    size_t pos = 0;
                    for (u32 i = 0; i < nwords && is_valid_mem32(m32 + 0x18 + i * 4, 4) && pos + 10 < sizeof(words); ++i) {
                        pos += static_cast<size_t>(std::snprintf(words + pos, sizeof(words) - pos, "%s%08x",
                                                                 i ? " " : "", read_u32(m32 + 0x18 + i * 4)));
                    }
                    std::fprintf(stderr, "<%d> [wp81-wf-def] port=0x%x flags=0x%x dlen=%u type=0x%x id=%u words=%s\n",
                                 static_cast<int>(getpid()), static_cast<u32>(port), msg_flags, dlen, type, mid, words);
                    std::fflush(stderr);
                }
            }
            std::memcpy(def64 + 0x00, &msg, 8);
            std::memcpy(def64 + 0x08, &port, 8);
            std::memcpy(def64 + 0x10, &msg_flags, 4);
            std::memcpy(def64 + 0x14, &flags, 4);
            def64_addr = reinterpret_cast<u64>(def64);
        }
        auto* out64 = scratch.alloc<u64>(count * 4);
        auto* rem = scratch.alloc<u32>(1);
        if (!out64 || !rem) return st::NO_MEMORY;
        *rem = 0;
        NTSTATUS s = call_nt64(name, {
            wf,
            reinterpret_cast<u64>(out64),
            count,
            reinterpret_cast<u64>(rem),
            def64_addr,
        });
        if (s == st::SUCCESS) {
            const u32 n = std::min(*rem, count);
            for (u32 i = 0; i < n; ++i) {
                const u32 dst = out32 + i * 16;
                if (is_writable_mem32(dst, 16)) {
                    write_u32(dst + 0, static_cast<u32>(out64[i * 4 + 0]));
                    write_u32(dst + 4, static_cast<u32>(out64[i * 4 + 1]));
                    write_u32(dst + 8, static_cast<u32>(out64[i * 4 + 2]));
                    write_u32(dst + 12, static_cast<u32>(out64[i * 4 + 3]));
                }
            }
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, n);
        }
        return s;
    }
    if (std::strcmp(name, "NtReleaseWorkerFactoryWorker") == 0 ||
        std::strcmp(name, "NtWorkerFactoryWorkerReady") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtShutdownWorkerFactory") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtNotifyChangeSession") == 0) {
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtCreateThreadEx") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        const u32 start = arg32(r, sp, 4);
        const u32 param = arg32(r, sp, 5);
        const u32 flags = arg32(r, sp, 6);
        const u32 stack_res = arg32(r, sp, 9);
        const u32 al32 = arg32(r, sp, 10);
        u64 h = 0;
        u32 tid32 = 0, teb32 = 0;
        NTSTATUS s = spawn_arm32_thread(start, param, stack_res, flags, &h, &tid32, &teb32);
        if (nt_success(s)) {
            if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(h));
            if (al32 && is_valid_mem32(al32, 4)) {
                const u32 total = read_u32(al32);
                if (total >= 20 && total <= 0x1000 && is_valid_mem32(al32, total)) {
                    const u32 pid32 = static_cast<u32>(process().pid ? process().pid : static_cast<u64>(getpid()) * 8u);
                    for (u32 off = 4; off + 16 <= total; off += 16) {
                        const u32 attr = read_u32(al32 + off + 0);
                        const u32 sz = read_u32(al32 + off + 4);
                        const u32 val = read_u32(al32 + off + 8);
                        const u32 rlp = read_u32(al32 + off + 12);
                        if (attr == 0x10003u && sz >= 8 && val && is_writable_mem32(val, 8)) {
                            write_u32(val + 0, pid32);
                            write_u32(val + 4, tid32);
                            if (rlp && is_writable_mem32(rlp, 4)) write_u32(rlp, 8u);
                        } else if (attr == 0x10004u && sz >= 4 && val && is_writable_mem32(val, 4)) {
                            write_u32(val, teb32);
                            if (rlp && is_writable_mem32(rlp, 4)) write_u32(rlp, 4u);
                        }
                    }
                }
            }
        }
        return s;
    }
    // Shared 32<->64 LPC/ALPC helpers.
    constexpr u32 kLpc32Header = 0x18;
    constexpr u32 kLpc64Header = 0x28;
    constexpr u32 kAlpcFrom32 = 0x80000000u;

    auto read_ustr32_str = [&](u32 us_addr) -> std::u16string {
        if (!us_addr || !is_valid_mem32(us_addr, sizeof(UnicodeString32))) return {};
        UnicodeString32 us{};
        std::memcpy(&us, reinterpret_cast<const void*>(static_cast<uintptr_t>(us_addr)), sizeof(us));
        if (!us.Buffer || !us.Length || (us.Length & 1u) || !is_valid_mem32(us.Buffer, us.Length)) return {};
        return std::u16string(reinterpret_cast<const char16_t*>(static_cast<uintptr_t>(us.Buffer)), us.Length / 2);
    };

    auto widen_port_attrs = [&](u32 pa32) -> u64 {
        if (!pa32 || !is_valid_mem32(pa32, 0x2C)) return 0;
        // ALPC_PORT_ATTRIBUTES (32-bit: 0x2C bytes) -> 64-bit (0x48 bytes):
        // +0x00 Flags(u32), +0x04 SecurityQos(12B), +0x10 MaxMessageLength(u32->u64),
        // +0x14 MemoryBandwidth(u32->u64), +0x18 MaxPoolUsage(u32->u64), +0x1C MaxSectionSize(u32->u64),
        // +0x20 MaxViewSize(u32->u64), +0x24 MaxTotalSectionSize(u32->u64), +0x28 DupObjectTypes(u32), +0x2C Reserved(u32)
        auto* pa64 = scratch.alloc<u8>(0x48);
        if (!pa64) return 0;
        std::memcpy(pa64, reinterpret_cast<const void*>(static_cast<uintptr_t>(pa32)), 16);
        auto put64 = [&](u32 off, u64 v) { std::memcpy(pa64 + off, &v, 8); };
        auto put32 = [&](u32 off, u32 v) { std::memcpy(pa64 + off, &v, 4); };
        put64(0x10, read_u32(pa32 + 0x10));
        put64(0x18, read_u32(pa32 + 0x14));
        put64(0x20, read_u32(pa32 + 0x18));
        put64(0x28, read_u32(pa32 + 0x1C));
        put64(0x30, read_u32(pa32 + 0x20));
        put64(0x38, read_u32(pa32 + 0x24));
        put32(0x40, read_u32(pa32 + 0x28));
        put32(0x44, is_valid_mem32(pa32 + 0x2C, 4) ? read_u32(pa32 + 0x2C) : 0);
        return reinterpret_cast<u64>(pa64);
    };

    auto widen_lpc_msg = [&](u32 guest, u32 max_cap = 0x10000u) -> u8* {
        if (!guest || !is_valid_mem32(guest, kLpc32Header)) return nullptr;
        u16 data_length = 0, total_length = 0;
        std::memcpy(&data_length, reinterpret_cast<const void*>(static_cast<uintptr_t>(guest)), 2);
        std::memcpy(&total_length, reinterpret_cast<const void*>(static_cast<uintptr_t>(guest + 2)), 2);
        const u32 capacity = std::min<u32>(max_cap, std::max<u32>(kLpc32Header, total_length));
        if (!is_valid_mem32(guest, capacity)) return nullptr;
        const u32 payload = capacity - kLpc32Header;
        auto* native = scratch.alloc<u8>(kLpc64Header + payload);
        if (!native) return nullptr;
        std::memcpy(native, reinterpret_cast<const void*>(static_cast<uintptr_t>(guest)), 8);
        const u16 total64 = static_cast<u16>(std::min<u32>(0xFFFFu, kLpc64Header + payload));
        const u16 dlen = static_cast<u16>(std::min<u32>(payload, data_length));
        std::memcpy(native + 0, &dlen, 2);
        std::memcpy(native + 2, &total64, 2);
        const u64 pid64 = read_u32(guest + 8);
        const u64 tid64 = read_u32(guest + 12);
        const u64 msg_id64 = read_u32(guest + 16);
        const u64 cb_id64 = read_u32(guest + 20);
        std::memcpy(native + 8, &pid64, 8);
        std::memcpy(native + 16, &tid64, 8);
        std::memcpy(native + 0x18, &msg_id64, 8);
        std::memcpy(native + 0x20, &cb_id64, 8);
        if (payload) {
            std::memcpy(native + kLpc64Header,
                        reinterpret_cast<const void*>(static_cast<uintptr_t>(guest + kLpc32Header)), payload);
        }
        return native;
    };

    auto narrow_lpc_msg = [&](u32 guest, const u8* native, u32 capacity) {
        if (!guest || !native || capacity < kLpc32Header || !is_writable_mem32(guest, kLpc32Header)) return;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(guest)), native, 8);
        u64 pid64 = 0, tid64 = 0, msg_id64 = 0, cb_id64 = 0;
        std::memcpy(&pid64, native + 8, 8);
        std::memcpy(&tid64, native + 16, 8);
        std::memcpy(&msg_id64, native + 0x18, 8);
        std::memcpy(&cb_id64, native + 0x20, 8);
        write_u32(guest + 8, static_cast<u32>(pid64));
        write_u32(guest + 12, static_cast<u32>(tid64));
        write_u32(guest + 16, static_cast<u32>(msg_id64));
        write_u32(guest + 20, static_cast<u32>(cb_id64));
        u16 total64 = 0, dlen64 = 0;
        std::memcpy(&dlen64, native + 0, 2);
        std::memcpy(&total64, native + 2, 2);
        u32 payload = total64 >= kLpc64Header ? static_cast<u32>(total64 - kLpc64Header) : 0u;
        payload = std::min<u32>(payload, capacity - kLpc32Header);
        if (payload && is_writable_mem32(guest + kLpc32Header, payload)) {
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(guest + kLpc32Header)),
                        native + kLpc64Header, payload);
        } else if (payload) {
            payload = 0;
        }
        const u16 dlen32 = static_cast<u16>(std::min<u32>(payload, dlen64));
        const u16 total32 = static_cast<u16>(kLpc32Header + payload);
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(guest + 0)), &dlen32, 2);
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(guest + 2)), &total32, 2);
    };

    if (std::strcmp(name, "NtCreatePort") == 0 || std::strcmp(name, "NtCreateWaitablePort") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            widen_oa(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtConnectPort") == 0 || std::strcmp(name, "NtSecureConnectPort") == 0) {
        const bool is_sec = std::strcmp(name, "NtSecureConnectPort") == 0;
        const u32 h_ptr = arg32(r, sp, 0);
        const std::u16string port_name = read_ustr32_str(arg32(r, sp, 1));
        if (g_verbose >= 1) {
            std::fprintf(stderr, "[wp81] %s name=\"%s\"\n", name, narrow(port_name).c_str());
            std::fflush(stderr);
        }
        const u32 max_msg_ptr = arg32(r, sp, is_sec ? 6 : 5);
        const u32 info_ptr = arg32(r, sp, is_sec ? 7 : 6);
        const u32 info_len_ptr = arg32(r, sp, is_sec ? 8 : 7);

        // Stand-in for standalone --wp81-probe of Win32 binaries (WININIT/SERVICES) when CSRSS isn't running.
        const std::u16string upper = upcase(port_name);
        const bool is_csr_api = (upper == u"\\WINDOWS\\APIPORT" ||
                                 upper == u"\\SESSIONS\\0\\WINDOWS\\APIPORT" ||
                                 upper == u"\\SESSIONS\\1\\WINDOWS\\APIPORT");
        if (is_csr_api && wp81_has_api_port_standin()) {
            ke::Guard g;
            if (!ke::find_name(port_name)) {
                auto p = std::make_shared<PortObject>(nullptr);
                p->kind = "wp81_csr";
                const u32 client_view32 = arg32(r, sp, 3);
                const u32 server_view32 = arg32(r, sp, 4);
                if (client_view32 && is_writable_mem32(client_view32, 0x18)) {
                    const u32 sec_h = read_u32(client_view32 + 0x04);
                    const u32 sec_off = read_u32(client_view32 + 0x08);
                    const u32 view_sz = read_u32(client_view32 + 0x0C);
                    auto sec_obj = handles().get(expand_handle(sec_h));
                    if (!sec_obj || sec_obj->type != ObjType::Section) return st::INVALID_HANDLE;
                    auto sec = std::static_pointer_cast<Section>(sec_obj);
                    u64 sz = view_sz ? static_cast<u64>(view_sz) : sec->size;
                    u64 base = 0;
                    NTSTATUS ms = AddressSpace::get().map_view(base, sz, MEM_MAPPED, PAGE_READWRITE,
                                                               sec->fd, sec_off, true, sec, 0x7FFFFFFFull);
                    if (!nt_success(ms)) return ms;
                    write_u32(client_view32 + 0x0C, static_cast<u32>(sz));
                    write_u32(client_view32 + 0x10, static_cast<u32>(base));
                    write_u32(client_view32 + 0x14, static_cast<u32>(base));
                }
                if (server_view32 && is_writable_mem32(server_view32, 0x0C)) {
                    write_u32(server_view32 + 0x04, 0);
                    write_u32(server_view32 + 0x08, 0);
                }
                if (max_msg_ptr && is_writable_mem32(max_msg_ptr, 4)) write_u32(max_msg_ptr, 0x3B8u);
                if (info_ptr && info_len_ptr && is_valid_mem32(info_len_ptr, 4)) {
                    const u32 ilen = read_u32(info_len_ptr);
                    if (ilen && is_writable_mem32(info_ptr, ilen)) {
                        std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(info_ptr)), 0, ilen);
                        if (ilen >= 0x0C) {
                            write_u32(info_ptr + 0x00, wp81_csr_server_base());
                            write_u32(info_ptr + 0x04, wp81_csr_static_data());
                            write_u32(info_ptr + 0x08, 0);
                        }
                        if (ilen >= 0x20) write_u32(info_ptr + 0x1C, 0x1F0u);
                    }
                }
                if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(handles().insert(p, 0x1F0001u)));
                return st::SUCCESS;
            }
        }
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtConnectPort", {
            reinterpret_cast<u64>(h64),
            widen_ustr(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            0,  // ClientView (shared views handled in CSR stand-in path)
            0,  // ServerView
            max_msg_ptr,
            info_ptr,
            info_len_ptr,
        });
        if (nt_success(s) && max_msg_ptr && is_writable_mem32(max_msg_ptr, 4)) {
            if (upper == u"\\SECURITY\\WXAPIPORT" && read_u32(max_msg_ptr) == 0x50u) {
                write_u32(max_msg_ptr, 0x40u);
            }
            if (upper == u"\\SERMCOMMANDPORT" || upper == u"\\POWERPORT" || read_u32(max_msg_ptr) == 0) {
                write_u32(max_msg_ptr, 0x100u);
            }
        }
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtListenPort") == 0) {
        const u32 recv32 = arg32(r, sp, 1);
        auto* recv64 = scratch.alloc<u8>(0xFFFF);
        if (!recv64) return st::NO_MEMORY;
        const u32 cap = std::clamp<u32>(alpc_max_message(expand_handle(arg32(r, sp, 0))), kLpc32Header, 0x4000u);
        NTSTATUS s = call_nt64(name, {expand_handle(arg32(r, sp, 0)), reinterpret_cast<u64>(recv64)});
        if (nt_success(s)) narrow_lpc_msg(recv32, recv64, cap);
        return s;
    }
    if (std::strcmp(name, "NtAcceptConnectPort") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        u8* req64 = widen_lpc_msg(arg32(r, sp, 2));
        if (!req64) return st::ACCESS_VIOLATION;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            reinterpret_cast<u64>(req64),
            arg32(r, sp, 3),
            0,
            0,
        });
        if (nt_success(s) && h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtCompleteConnectPort") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtReplyPort") == 0 || std::strcmp(name, "NtRequestPort") == 0) {
        u8* msg64 = widen_lpc_msg(arg32(r, sp, 1));
        if (!msg64) return st::ACCESS_VIOLATION;
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), reinterpret_cast<u64>(msg64)});
    }
    if (std::strcmp(name, "NtRequestWaitReplyPort") == 0) {
        const u64 port = expand_handle(arg32(r, sp, 0));
        const u32 req32 = arg32(r, sp, 1);
        const u32 rep32 = arg32(r, sp, 2);
        if (auto po = handles().get(port); po && po->kind && std::strcmp(po->kind, "wp81_csr") == 0) {
            if (!req32 || !is_valid_mem32(req32, 0x24)) return st::ACCESS_VIOLATION;
            u16 total = 0;
            std::memcpy(&total, reinterpret_cast<const void*>(static_cast<uintptr_t>(req32 + 2)), 2);
            const u32 copy_len = std::max<u32>(0x24u, std::min<u32>(total, 0x1000u));
            const u32 api_num = read_u32(req32 + 0x1C);
            if (rep32 && is_writable_mem32(rep32, copy_len)) {
                if (rep32 != req32 && is_valid_mem32(req32, copy_len)) {
                    std::memmove(reinterpret_cast<void*>(static_cast<uintptr_t>(rep32)),
                                 reinterpret_cast<const void*>(static_cast<uintptr_t>(req32)), copy_len);
                }
                const u16 lpc_reply = 2;
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(rep32 + 4)), &lpc_reply, 2);
                write_u32(rep32 + 0x20, 0);
            }
            PN_INFO("[wp81-csr] api 0x%08x (stand-in reply OK)", api_num);
            return st::SUCCESS;
        }
        u8* req64 = widen_lpc_msg(req32);
        auto* rep64 = scratch.alloc<u8>(0xFFFF);
        if (!req64 || !rep64) return st::ACCESS_VIOLATION;
        const u32 cap = std::clamp<u32>(alpc_max_message(port), kLpc32Header, 0x4000u);
        NTSTATUS s = call_nt64(name, {port, reinterpret_cast<u64>(req64), reinterpret_cast<u64>(rep64)});
        if (nt_success(s)) narrow_lpc_msg(rep32, rep64, cap);
        return s;
    }
    if (std::strcmp(name, "NtImpersonateClientOfPort") == 0 || std::strcmp(name, "NtAlpcImpersonateClientOfPort") == 0) {
        u8* msg64 = arg32(r, sp, 1) ? widen_lpc_msg(arg32(r, sp, 1)) : nullptr;
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), reinterpret_cast<u64>(msg64), arg32(r, sp, 2)});
    }
    if (std::strcmp(name, "NtAlpcCreatePort") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            widen_oa(arg32(r, sp, 1)),
            widen_port_attrs(arg32(r, sp, 2)),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        if (nt_success(s)) {
            static std::atomic<bool> s_reported{false};
            if (!s_reported.exchange(true)) {
                notify_boot_status("SMSS.EXE LIVE", "CREATED \\SMAPIPORT (ALPC)");
            }
        }
        return s;
    }
    if (std::strcmp(name, "NtAlpcDisconnectPort") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtAlpcCancelMessage") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1) | 4u, arg32(r, sp, 2)});
    }
    if (std::strcmp(name, "NtAlpcSetInformation") == 0) {
        const u64 port = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 info32 = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        if (cls == 2) {  // AlpcAssociateCompletionPortInformation: 32-bit {u32 Key, u32 Port} -> 64-bit {u64 Key, u64 Port}
            if (len < 8 || !info32 || !is_valid_mem32(info32, 8)) return st::INFO_LENGTH_MISMATCH;
            auto* info64 = scratch.alloc<u64>(2);
            if (!info64) return st::NO_MEMORY;
            info64[0] = read_u32(info32);
            info64[1] = expand_handle(read_u32(info32 + 4));
            NTSTATUS s = call_nt64(name, {port, cls, reinterpret_cast<u64>(info64), 16});
            if (nt_success(s)) {
                static std::atomic<bool> s_reported{false};
                if (!s_reported.exchange(true)) {
                    notify_boot_status("WP8.1 SMSS.EXE LIVE", "9 KNOWNDLLS MAPPED - SMAPIPORT ACTIVE");
                }
            }
            return s;
        }
        return call_nt64(name, {port, cls, info32, len});
    }
    if (std::strcmp(name, "NtAlpcQueryInformation") == 0) {
        const u64 port = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 info32 = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret32 = arg32(r, sp, 4);
        if (cls == 0) {  // AlpcBasicInformation: 32-bit 0x0C bytes {Flags, SequenceNo, PortContext} vs 64-bit 0x10
            if (ret32 && is_writable_mem32(ret32, 4)) write_u32(ret32, 0x0Cu);
            if (len < 0x0Cu || !is_writable_mem32(info32, 0x0Cu)) return st::INFO_LENGTH_MISMATCH;
            auto* tmp64 = scratch.alloc<u8>(0x10);
            auto* ret64 = scratch.alloc<u32>(1);
            if (!tmp64 || !ret64) return st::NO_MEMORY;
            NTSTATUS s = call_nt64(name, {port, 0, reinterpret_cast<u64>(tmp64), 0x10, reinterpret_cast<u64>(ret64)});
            if (nt_success(s)) {
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(info32)), tmp64, 8);
                u64 ctx64 = 0;
                std::memcpy(&ctx64, tmp64 + 8, 8);
                write_u32(info32 + 8, static_cast<u32>(ctx64));
            }
            return s;
        }
        return call_nt64(name, {port, cls, info32, len, ret32});
    }
    if (std::strcmp(name, "NtAlpcQueryInformationMessage") == 0) {
        u8* msg64 = widen_lpc_msg(arg32(r, sp, 1));
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)), reinterpret_cast<u64>(msg64),
            arg32(r, sp, 2), arg32(r, sp, 3), arg32(r, sp, 4), arg32(r, sp, 5),
        });
    }
    if (std::strcmp(name, "NtAlpcConnectPort") == 0 || std::strcmp(name, "NtAlpcConnectPortEx") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        const u32 len_ptr32 = arg32(r, sp, 7);
        auto* h64 = scratch.alloc<u64>(1);
        auto* len64 = scratch.alloc<u64>(1);
        if (!h64 || !len64) return st::NO_MEMORY;
        if (len_ptr32 && is_valid_mem32(len_ptr32, 4)) *len64 = read_u32(len_ptr32);
        const bool is_ex = std::strcmp(name, "NtAlpcConnectPortEx") == 0;
        const bool log_conn = g_verbose >= 1 &&
                              (st.syscalls <= 2500 || g_post_loadkey_trace.load(std::memory_order_relaxed) > 0);
        std::u16string pname;
        if (g_verbose >= 1) {
            if (is_ex) {
                const u32 oa32 = arg32(r, sp, 1);
                if (oa32 && is_valid_mem32(oa32, sizeof(ObjectAttributes32))) {
                    pname = read_ustr32_str(read_u32(oa32 + 8));
                }
            } else {
                pname = read_ustr32_str(arg32(r, sp, 1));
            }
        }
        if (g_verbose >= 1 && !pname.empty() && narrow(pname).find("WindowsShutdown") != std::string::npos) {
            static std::atomic<bool> s_dumped_shutdown{false};
            if (!s_dumped_shutdown.exchange(true, std::memory_order_relaxed)) {
                PN_INFO("[wp81-shutdown-dump] dumping last %u syscalls before %s", g_sys_ring_count, narrow(pname).c_str());
                dump_sys_ring();
            }
        }
        const u32 flags = arg32(r, sp, 4) | kAlpcFrom32;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            is_ex ? widen_oa(arg32(r, sp, 1)) : widen_ustr(arg32(r, sp, 1)),
            widen_oa(arg32(r, sp, 2)),
            widen_port_attrs(arg32(r, sp, 3)),
            flags,
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            len_ptr32 ? reinterpret_cast<u64>(len64) : 0,
            arg32(r, sp, 8),
            arg32(r, sp, 9),
            arg32(r, sp, 10),
        });
        if (len_ptr32 && is_writable_mem32(len_ptr32, 4)) write_u32(len_ptr32, static_cast<u32>(*len64));
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        if (log_conn) {
            PN_INFO("[wp81-alpc-conn] %s name=\"%s\" -> 0x%08x (h=0x%x)",
                    name, narrow(pname).c_str(), s, static_cast<u32>(*h64));
        }
        return s;
    }
    if (std::strcmp(name, "NtAlpcAcceptConnectPort") == 0) {
        return call_nt64(name, {
            arg32(r, sp, 0),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2) | kAlpcFrom32,
            widen_oa(arg32(r, sp, 3)),
            widen_port_attrs(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
        });
    }
    if (std::strcmp(name, "NtAlpcSendWaitReceivePort") == 0) {
        const u64 port = expand_handle(arg32(r, sp, 0));
        const u32 send32 = arg32(r, sp, 2);
        const u32 recv32 = arg32(r, sp, 4);
        const u32 len_ptr32 = arg32(r, sp, 5);
        if (auto po = handles().get(port); po && po->kind && std::strcmp(po->kind, "wp81_csr") == 0) {
            u32 copy_len = 0x24u;
            u32 api_num = 0;
            if (send32 && is_valid_mem32(send32, 0x24)) {
                u16 total = 0;
                std::memcpy(&total, reinterpret_cast<const void*>(static_cast<uintptr_t>(send32 + 2)), 2);
                copy_len = std::max<u32>(0x24u, std::min<u32>(total, 0x1000u));
                api_num = read_u32(send32 + 0x1C);
            }
            if (recv32 && is_writable_mem32(recv32, copy_len)) {
                if (send32 && recv32 != send32 && is_valid_mem32(send32, copy_len)) {
                    std::memmove(reinterpret_cast<void*>(static_cast<uintptr_t>(recv32)),
                                 reinterpret_cast<const void*>(static_cast<uintptr_t>(send32)), copy_len);
                }
                const u16 lpc_reply = 2;
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(recv32 + 4)), &lpc_reply, 2);
                write_u32(recv32 + 0x20, 0);
            }
            if (len_ptr32 && is_writable_mem32(len_ptr32, 4)) write_u32(len_ptr32, copy_len);
            PN_INFO("[wp81-csr] alpc api 0x%08x (stand-in reply OK)", api_num);
            return st::SUCCESS;
        }
        auto* len64 = scratch.alloc<u64>(1);
        if (!len64) return st::NO_MEMORY;
        if (len_ptr32 && is_valid_mem32(len_ptr32, 4)) *len64 = read_u32(len_ptr32);
        const bool post_load = g_verbose >= 1 && g_post_loadkey_trace.load(std::memory_order_relaxed) > 0;
        u32 send_snap[16]{};
        u32 send_nwords = 0;
        if (post_load && send32 && (arg32(r, sp, 1) & 0x20000u) && is_valid_mem32(send32, 0x18)) {
            u16 sdlen = 0;
            std::memcpy(&sdlen, reinterpret_cast<const void*>(static_cast<uintptr_t>(send32 + 0)), 2);
            send_nwords = std::min<u32>(16u, sdlen / 4u);
            for (u32 i = 0; i < send_nwords && is_valid_mem32(send32 + 0x18 + i * 4, 4); ++i) {
                send_snap[i] = read_u32(send32 + 0x18 + i * 4);
            }
        }
        NTSTATUS s = call_nt64(name, {
            port,
            arg32(r, sp, 1) | kAlpcFrom32,
            send32,
            arg32(r, sp, 3),
            recv32,
            len_ptr32 ? reinterpret_cast<u64>(len64) : 0,
            arg32(r, sp, 6),
            arg32(r, sp, 7),
        });
        if (len_ptr32 && is_writable_mem32(len_ptr32, 4)) write_u32(len_ptr32, static_cast<u32>(*len64));
        if (g_verbose >= 1 && nt_success(s) && recv32 && (arg32(r, sp, 1) & 0x20000u) && is_valid_mem32(recv32, 0x18)) {
            static std::atomic<u32> s_rpc_rep_logs{0};
            if (post_load || s_rpc_rep_logs.fetch_add(1, std::memory_order_relaxed) < 40) {
                u16 dlen = 0, type = 0;
                std::memcpy(&dlen, reinterpret_cast<const void*>(static_cast<uintptr_t>(recv32 + 0)), 2);
                std::memcpy(&type, reinterpret_cast<const void*>(static_cast<uintptr_t>(recv32 + 4)), 2);
                const u32 mid = read_u32(recv32 + 16);
                const u32 nwords = std::min<u32>(12, dlen / 4);
                char words[160]{};
                size_t pos = 0;
                for (u32 i = 0; i < nwords && is_valid_mem32(recv32 + 0x18 + i * 4, 4) && pos + 10 < sizeof(words); ++i) {
                    pos += static_cast<size_t>(std::snprintf(words + pos, sizeof(words) - pos, "%s%08x",
                                                             i ? " " : "", read_u32(recv32 + 0x18 + i * 4)));
                }
                if (post_load && send_nwords > 0) {
                    char swords[200]{};
                    size_t spos = 0;
                    for (u32 i = 0; i < send_nwords && spos + 10 < sizeof(swords); ++i) {
                        spos += static_cast<size_t>(std::snprintf(swords + spos, sizeof(swords) - spos, "%s%08x",
                                                                  i ? " " : "", send_snap[i]));
                    }
                    if (dlen > 48u) {
                        const u32 total_words = dlen / 4u;
                        const u32 tail_start = total_words > 12u ? total_words - 12u : 0u;
                        char twords[160]{};
                        size_t tpos = 0;
                        for (u32 i = tail_start; i < total_words && is_valid_mem32(recv32 + 0x18 + i * 4, 4) && tpos + 10 < sizeof(twords); ++i) {
                            tpos += static_cast<size_t>(std::snprintf(twords + tpos, sizeof(twords) - tpos, "%s%08x",
                                                                      i > tail_start ? " " : "", read_u32(recv32 + 0x18 + i * 4)));
                        }
                        std::fprintf(stderr, "<%d> [wp81-rpc-rep] port=0x%x dlen=%u type=0x%x id=%u words=%s tail=%s send=%s\n",
                                     static_cast<int>(getpid()), static_cast<u32>(port), dlen, type, mid, words, twords, swords);
                    } else {
                        std::fprintf(stderr, "<%d> [wp81-rpc-rep] port=0x%x dlen=%u type=0x%x id=%u words=%s send=%s\n",
                                     static_cast<int>(getpid()), static_cast<u32>(port), dlen, type, mid, words, swords);
                    }
                } else {
                    std::fprintf(stderr, "<%d> [wp81-rpc-rep] port=0x%x dlen=%u type=0x%x id=%u words=%s\n",
                                 static_cast<int>(getpid()), static_cast<u32>(port), dlen, type, mid, words);
                }
                std::fflush(stderr);
            }
        }
        return s;
    }
    if (std::strcmp(name, "NtAlpcCreatePortSection") == 0) {
        const u32 out_sec32 = arg32(r, sp, 4);
        const u32 out_sz32 = arg32(r, sp, 5);
        auto* sec64 = scratch.alloc<u64>(1);
        auto* sz64 = scratch.alloc<u64>(1);
        if (!sec64 || !sz64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            expand_handle(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            reinterpret_cast<u64>(sec64),
            reinterpret_cast<u64>(sz64),
        });
        if (nt_success(s)) {
            if (out_sec32 && is_writable_mem32(out_sec32, 4)) write_u32(out_sec32, static_cast<u32>(*sec64));
            if (out_sz32 && is_writable_mem32(out_sz32, 4)) write_u32(out_sz32, static_cast<u32>(*sz64));
        }
        return s;
    }
    if (std::strcmp(name, "NtAlpcCreateSectionView") == 0) {
        // Pure-ARM32 WP8.1 processes cannot address kSessionBase (0x3000000000).
        // Returning STATUS_NOT_SUPPORTED cleanly forces inline ALPC messages instead of truncating pointers.
        return st::NOT_SUPPORTED;
    }
    if (std::strcmp(name, "NtAlpcDeleteSectionView") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2)});
    }
    if (std::strcmp(name, "NtAlpcCreateResourceReserve") == 0) {
        const u32 id32 = arg32(r, sp, 3);
        auto* id64 = scratch.alloc<u64>(1);
        if (!id64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2), reinterpret_cast<u64>(id64),
        });
        if (nt_success(s) && id32 && is_writable_mem32(id32, 4)) write_u32(id32, static_cast<u32>(*id64));
        return s;
    }
    if (std::strcmp(name, "NtAlpcCreateSecurityContext") == 0) {
        const u32 attr32 = arg32(r, sp, 2);
        if (!attr32 || !is_writable_mem32(attr32, 0x0C)) return st::ACCESS_VIOLATION;
        auto* attr64 = scratch.alloc<u64>(3);
        if (!attr64) return st::NO_MEMORY;
        attr64[0] = read_u32(attr32 + 0);
        attr64[1] = read_u32(attr32 + 4);
        attr64[2] = read_u32(attr32 + 8);
        NTSTATUS s = call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), reinterpret_cast<u64>(attr64)});
        if (nt_success(s)) write_u32(attr32 + 8, static_cast<u32>(attr64[2]));
        return s;
    }
    if (std::strcmp(name, "NtAlpcOpenSenderProcess") == 0 || std::strcmp(name, "NtAlpcOpenSenderThread") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3) | kAlpcFrom32,
            arg32(r, sp, 4),
            widen_oa(arg32(r, sp, 5)),
        });
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtReplyWaitReceivePort") == 0 || std::strcmp(name, "NtReplyWaitReceivePortEx") == 0) {
        const u64 port = expand_handle(arg32(r, sp, 0));
        const u32 context32 = arg32(r, sp, 1);
        const u32 reply32 = arg32(r, sp, 2);
        const u32 receive32 = arg32(r, sp, 3);
        const bool is_ex = std::strcmp(name, "NtReplyWaitReceivePortEx") == 0;
        const u32 timeout32 = is_ex ? arg32(r, sp, 4) : 0;
        if (timeout32 && !is_valid_mem32(timeout32, 8)) return st::ACCESS_VIOLATION;
        auto* context64 = scratch.alloc<u64>(1);
        if (!context64) return st::NO_MEMORY;
        u8* reply64 = nullptr;
        if (reply32) {
            reply64 = widen_lpc_msg(reply32);
            if (!reply64) return st::ACCESS_VIOLATION;
        }
        u8* receive64 = nullptr;
        u32 receive_capacity = 0;
        if (receive32) {
            if (!is_writable_mem32(receive32, kLpc32Header)) return st::ACCESS_VIOLATION;
            const u32 max_msg = alpc_max_message(port);
            receive_capacity = max_msg ? std::clamp<u32>(max_msg, kLpc32Header, 0x4000u) : 0x400u;
            receive64 = scratch.alloc<u8>(0xFFFF);
            if (!receive64) return st::NO_MEMORY;
        }
        NTSTATUS s = call_nt64(name, {
            port,
            context32 ? reinterpret_cast<u64>(context64) : 0,
            reinterpret_cast<u64>(reply64),
            reinterpret_cast<u64>(receive64),
            timeout32,
        });
        if (nt_success(s)) {
            if (context32 && is_writable_mem32(context32, 4)) write_u32(context32, static_cast<u32>(*context64));
            if (receive32 && receive64) narrow_lpc_msg(receive32, receive64, receive_capacity);
        }
        return s;
    }
    if (std::strcmp(name, "NtCreateProcessEx") == 0 || std::strcmp(name, "NtCreateProcess") == 0) {
        PN_INFO("[wp81-spawn] %s(parent=0x%x section=0x%x flags=0x%x)",
                name, arg32(r, sp, 3), arg32(r, sp, 5), arg32(r, sp, 4));
        if (g_verbose >= 1) {
            std::fprintf(stderr, "[wp81-spawn] %s(parent=0x%x section=0x%x flags=0x%x)\n",
                         name, arg32(r, sp, 3), arg32(r, sp, 5), arg32(r, sp, 4));
            std::fflush(stderr);
        }
        return st::NOT_IMPLEMENTED;
    }
    if (std::strcmp(name, "NtOpenThreadToken") == 0) {
        const u32 h_ptr = arg32(r, sp, 3);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2), reinterpret_cast<u64>(h64)});
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtOpenThreadTokenEx") == 0) {
        const u32 h_ptr = arg32(r, sp, 4);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2), arg32(r, sp, 3), reinterpret_cast<u64>(h64)});
        if (h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtAdjustPrivilegesToken") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
    }
    if (std::strcmp(name, "NtAccessCheck") == 0) {
        const u32 sd32 = arg32(r, sp, 0);
        const u32 tok32 = arg32(r, sp, 1);
        const u32 des32 = arg32(r, sp, 2);
        const u32 map32 = arg32(r, sp, 3);
        const u32 granted32 = arg32(r, sp, 6);
        const u32 astat32 = arg32(r, sp, 7);
        NTSTATUS s = call_nt64(name, {
            widen_sd(sd32),
            expand_handle(tok32),
            des32,
            map32,
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            granted32,
            astat32,
        });
        if (g_verbose >= 1) {
            static std::atomic<u32> s_ac_logs{0};
            if (s_ac_logs.fetch_add(1, std::memory_order_relaxed) < 30) {
                u16 sd_ctl = 0;
                if (sd32 && is_valid_mem32(sd32 + 2, 2)) {
                    std::memcpy(&sd_ctl, reinterpret_cast<const void*>(static_cast<uintptr_t>(sd32 + 2)), 2);
                }
                u32 gm0 = 0, gm1 = 0, gm2 = 0, gm3 = 0;
                if (map32 && is_valid_mem32(map32, 16)) {
                    gm0 = read_u32(map32 + 0);
                    gm1 = read_u32(map32 + 4);
                    gm2 = read_u32(map32 + 8);
                    gm3 = read_u32(map32 + 12);
                }
                const u32 granted = (granted32 && is_valid_mem32(granted32, 4)) ? read_u32(granted32) : 0;
                const u32 astat = (astat32 && is_valid_mem32(astat32, 4)) ? read_u32(astat32) : 0;
                std::fprintf(stderr, "<%d> [wp81-ac] NtAccessCheck(sd=0x%08x ctl=0x%04x tok=0x%08x des=0x%08x gm=%x/%x/%x/%x) -> s=0x%08x granted=0x%08x astat=0x%08x\n",
                             static_cast<int>(getpid()), sd32, sd_ctl, tok32, des32, gm0, gm1, gm2, gm3, s, granted, astat);
                std::fflush(stderr);
            }
        }
        return s;
    }
    if (std::strcmp(name, "NtAccessCheckByType") == 0) {
        return call_nt64(name, {
            widen_sd(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            expand_handle(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
            arg32(r, sp, 10),
        });
    }
    if (std::strcmp(name, "NtAccessCheckAndAuditAlarm") == 0) {
        return call_nt64(name, {
            widen_ustr(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            widen_ustr(arg32(r, sp, 2)),
            widen_ustr(arg32(r, sp, 3)),
            widen_sd(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
            arg32(r, sp, 10),
        });
    }
    if (std::strcmp(name, "NtAccessCheckByTypeAndAuditAlarm") == 0) {
        return call_nt64(name, {
            widen_ustr(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            widen_ustr(arg32(r, sp, 2)),
            widen_ustr(arg32(r, sp, 3)),
            widen_sd(arg32(r, sp, 4)),
            arg32(r, sp, 5),
            arg32(r, sp, 6),
            arg32(r, sp, 7),
            arg32(r, sp, 8),
            arg32(r, sp, 9),
            arg32(r, sp, 10),
            arg32(r, sp, 11),
            arg32(r, sp, 12),
            arg32(r, sp, 13),
            arg32(r, sp, 14),
            arg32(r, sp, 15),
        });
    }
    if (std::strcmp(name, "NtPrivilegeCheck") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
        });
    }
    if (std::strcmp(name, "NtQuerySecurityObject") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtSetSecurityObject") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            widen_sd(arg32(r, sp, 2)),
        });
    }
    if (std::strcmp(name, "NtQueryLicenseValue") == 0) {
        return call_nt64(name, {
            widen_ustr(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtSetUuidSeed") == 0) {
        return call_nt64(name, {arg32(r, sp, 0)});
    }
    if (std::strcmp(name, "NtAddAtomEx") == 0) {
        return call_nt64(name, {
            arg32(r, sp, 0),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
        });
    }
    if (std::strcmp(name, "NtDeleteValueKey") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), widen_ustr(arg32(r, sp, 1))});
    }
    if (std::strcmp(name, "NtLoadKey") == 0) {
        NTSTATUS s = call_nt64(name, {widen_oa(arg32(r, sp, 0)), widen_oa(arg32(r, sp, 1))});
        if (nt_success(s) && g_verbose >= 1) g_post_loadkey_trace.store(400u, std::memory_order_relaxed);
        return s;
    }
    if (std::strcmp(name, "NtLoadKey2") == 0) {
        NTSTATUS s = call_nt64(name, {widen_oa(arg32(r, sp, 0)), widen_oa(arg32(r, sp, 1)), arg32(r, sp, 2)});
        if (nt_success(s) && g_verbose >= 1) g_post_loadkey_trace.store(400u, std::memory_order_relaxed);
        return s;
    }
    if (std::strcmp(name, "NtLoadKeyEx") == 0) {
        const u32 h_ptr = arg32(r, sp, 6);
        u64* h64 = h_ptr ? scratch.alloc<u64>(1) : nullptr;
        if (h_ptr && !h64) return st::NO_MEMORY;
        if (h64) *h64 = 0;
        NTSTATUS s = call_nt64(name, {
            widen_oa(arg32(r, sp, 0)), widen_oa(arg32(r, sp, 1)), arg32(r, sp, 2),
            expand_handle(arg32(r, sp, 3)), expand_handle(arg32(r, sp, 4)), arg32(r, sp, 5),
            reinterpret_cast<u64>(h64), narrow_iosb(arg32(r, sp, 7)),
        });
        if (nt_success(s) && h_ptr && h64 && is_writable_mem32(h_ptr, 4)) {
            write_u32(h_ptr, static_cast<u32>(*h64));
        }
        if (nt_success(s) && g_verbose >= 1) g_post_loadkey_trace.store(400u, std::memory_order_relaxed);
        return s;
    }
    if (std::strcmp(name, "NtUnloadKey") == 0) {
        return call_nt64(name, {widen_oa(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtUnloadKey2") == 0) {
        return call_nt64(name, {widen_oa(arg32(r, sp, 0)), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtUnloadKeyEx") == 0) {
        return call_nt64(name, {widen_oa(arg32(r, sp, 0)), expand_handle(arg32(r, sp, 1))});
    }
    if (std::strcmp(name, "NtLoadDriver") == 0 || std::strcmp(name, "NtUnloadDriver") == 0) {
        return call_nt64(name, {widen_ustr(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtCreateUserProcess") == 0) {
        const u32 p_out = arg32(r, sp, 0);
        const u32 t_out = arg32(r, sp, 1);
        const u32 paccess = arg32(r, sp, 2);
        const u32 taccess = arg32(r, sp, 3);
        const u32 pflags = arg32(r, sp, 6);
        const u32 tflags = arg32(r, sp, 7);
        const u32 pp_addr = arg32(r, sp, 8);
        const u32 ci_addr = arg32(r, sp, 9);
        const u32 al_addr = arg32(r, sp, 10);
        NTSTATUS s = spawn_wp81_child(paccess, taccess, pflags, tflags, pp_addr, ci_addr, al_addr, p_out, t_out);
        if (g_verbose >= 1) {
            std::fprintf(stderr, "[wp81-spawn] NtCreateUserProcess -> 0x%08x\n", s);
            std::fflush(stderr);
        }
        return s;
    }
    if (std::strcmp(name, "NtFlushBuffersFile") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), narrow_iosb(arg32(r, sp, 1))});
    }
    if (std::strcmp(name, "NtFlushVirtualMemory") == 0) {
        const u32 h = arg32(r, sp, 0);
        const u32 base_ptr = arg32(r, sp, 1);
        const u32 size_ptr = arg32(r, sp, 2);
        const u32 iosb_ptr = arg32(r, sp, 3);
        if (!is_writable_mem32(base_ptr, 4) || !is_writable_mem32(size_ptr, 4)) return st::ACCESS_VIOLATION;
        u64 base = read_u32(base_ptr);
        u64 size = read_u32(size_ptr);
        u64 iosb64[2] = {};
        const NTSTATUS s = call_nt64("NtFlushVirtualMemory", {
            expand_handle(h),
            reinterpret_cast<u64>(&base),
            reinterpret_cast<u64>(&size),
            iosb_ptr ? reinterpret_cast<u64>(iosb64) : 0,
        });
        if (nt_success(s)) {
            write_u32(base_ptr, static_cast<u32>(base));
            write_u32(size_ptr, static_cast<u32>(size));
        }
        if (iosb_ptr && is_writable_mem32(iosb_ptr, 8)) {
            write_u32(iosb_ptr + 0, static_cast<u32>(iosb64[0]));
            write_u32(iosb_ptr + 4, static_cast<u32>(iosb64[1]));
        }
        return s;
    }
    if (std::strcmp(name, "NtAllocateUuids") == 0) {
        return call_nt64("NtAllocateUuids", {
            arg32(r, sp, 0),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
        });
    }
    if (std::strcmp(name, "NtFlushBuffersFileEx") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            narrow_iosb(arg32(r, sp, 4)),
        });
    }
    if (std::strcmp(name, "NtCancelIoFile") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), narrow_iosb(arg32(r, sp, 1))});
    }
    if (std::strcmp(name, "NtCancelIoFileEx") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            narrow_iosb(arg32(r, sp, 2)),
        });
    }
    if (std::strcmp(name, "NtQueryBootOptions") == 0) {
        return call_nt64(name, {arg32(r, sp, 0), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtIsProcessInJob") == 0) {
        const u32 proc_h = arg32(r, sp, 0);
        const u32 job_h = arg32(r, sp, 1);
        return call_nt64(name, {expand_handle(proc_h), job_h ? expand_handle(job_h) : 0});
    }
    if (std::strcmp(name, "NtQueryVolumeInformationFile") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            narrow_iosb(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
        });
    }
    if (std::strcmp(name, "NtSetWnfProcessNotificationEvent") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtDuplicateToken") == 0) {
        const u32 h_ptr = arg32(r, sp, 5);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtDuplicateToken", {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            reinterpret_cast<u64>(h64),
        });
        if (nt_success(s) && h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    auto widen_ptr_u64 = [&](u32 p32) -> u64 {
        if (!p32 || !is_valid_mem32(p32, 4)) return 0;
        u64* p64 = scratch.alloc<u64>(1);
        if (!p64) return 0;
        *p64 = static_cast<u64>(read_u32(p32));
        return reinterpret_cast<u64>(p64);
    };
    auto widen_sid_and_attrs = [&](u32 arr32, u32 count) -> u64 {
        if (!arr32 || count == 0 || count > 256 || !is_valid_mem32(arr32, count * 8u)) return 0;
        u64* out = scratch.alloc<u64>(static_cast<size_t>(count) * 2u);
        if (!out) return 0;
        for (u32 i = 0; i < count; ++i) {
            out[i * 2u] = read_u32(arr32 + i * 8u);
            out[i * 2u + 1u] = read_u32(arr32 + i * 8u + 4u);
        }
        return reinterpret_cast<u64>(out);
    };
    auto widen_token_groups = [&](u32 tg32) -> u64 {
        if (!tg32 || !is_valid_mem32(tg32, 4)) return 0;
        const u32 count = read_u32(tg32);
        if (count > 256 || (count > 0 && !is_valid_mem32(tg32 + 4u, count * 8u))) return 0;
        u64* out = scratch.alloc<u64>(1u + static_cast<size_t>(count) * 2u);
        if (!out) return 0;
        out[0] = count;
        for (u32 i = 0; i < count; ++i) {
            out[1u + i * 2u] = read_u32(tg32 + 4u + i * 8u);
            out[1u + i * 2u + 1u] = read_u32(tg32 + 4u + i * 8u + 4u);
        }
        return reinterpret_cast<u64>(out);
    };
    if (std::strcmp(name, "NtSetInformationToken") == 0) {
        const u64 h = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 in32 = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        if (cls == 4 || cls == 5 || cls == 6) {  // TokenOwner, TokenPrimaryGroup, TokenDefaultDacl
            if (len < 4 || !is_valid_mem32(in32, 4)) return st::INFO_LENGTH_MISMATCH;
            u64* p64 = scratch.alloc<u64>(1);
            if (!p64) return st::NO_MEMORY;
            *p64 = read_u32(in32);
            return call_nt64(name, {h, cls, reinterpret_cast<u64>(p64), 8});
        }
        if (cls == 25) {  // TokenIntegrityLevel
            if (len < 8 || !is_valid_mem32(in32, 8)) return st::INFO_LENGTH_MISMATCH;
            const u64 sa64 = widen_sid_and_attrs(in32, 1);
            if (!sa64) return st::NO_MEMORY;
            return call_nt64(name, {h, cls, sa64, 16});
        }
        return call_nt64(name, {h, cls, static_cast<u64>(in32), len});
    }
    if (std::strcmp(name, "NtCreateToken") == 0 || std::strcmp(name, "NtCreateTokenEx") == 0) {
        const bool is_ex = std::strcmp(name, "NtCreateTokenEx") == 0;
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        const u32 user32 = arg32(r, sp, 6);
        const u64 user64 = user32 ? widen_sid_and_attrs(user32, 1) : 0;
        const u32 groups32 = arg32(r, sp, 7);
        const u64 groups64 = groups32 ? widen_token_groups(groups32) : 0;
        const u32 rest = is_ex ? 13u : 9u;
        const u64 owner64 = widen_ptr_u64(arg32(r, sp, rest));
        const u64 pgrp64 = widen_ptr_u64(arg32(r, sp, rest + 1u));
        const u64 dacl64 = widen_ptr_u64(arg32(r, sp, rest + 2u));
        const u64 src64 = static_cast<u64>(arg32(r, sp, rest + 3u));
        NTSTATUS s;
        if (is_ex) {
            s = call_nt64(name, {
                reinterpret_cast<u64>(h64),
                arg32(r, sp, 1),
                widen_oa(arg32(r, sp, 2)),
                arg32(r, sp, 3),
                arg32(r, sp, 4),
                arg32(r, sp, 5),
                user64,
                groups64,
                arg32(r, sp, 8),
                arg32(r, sp, 9),
                arg32(r, sp, 10),
                arg32(r, sp, 11),
                arg32(r, sp, 12),
                owner64,
                pgrp64,
                dacl64,
                src64,
            });
        } else {
            s = call_nt64(name, {
                reinterpret_cast<u64>(h64),
                arg32(r, sp, 1),
                widen_oa(arg32(r, sp, 2)),
                arg32(r, sp, 3),
                arg32(r, sp, 4),
                arg32(r, sp, 5),
                user64,
                groups64,
                arg32(r, sp, 8),
                owner64,
                pgrp64,
                dacl64,
                src64,
            });
        }
        if (nt_success(s) && h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtCreateLowBoxToken") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        const u32 cap_count = arg32(r, sp, 5);
        const u64 caps64 = cap_count ? widen_sid_and_attrs(arg32(r, sp, 6), cap_count) : 0;
        const u32 h_count = arg32(r, sp, 7);
        const u32 h_arr32 = arg32(r, sp, 8);
        u64* handles64 = nullptr;
        if (h_count > 0) {
            if (h_count > 256 || !is_valid_mem32(h_arr32, h_count * 4u)) return st::INVALID_PARAMETER;
            handles64 = scratch.alloc<u64>(h_count);
            if (!handles64) return st::NO_MEMORY;
            for (u32 i = 0; i < h_count; ++i) {
                handles64[i] = expand_handle(read_u32(h_arr32 + i * 4u));
            }
        }
        NTSTATUS s = call_nt64(name, {
            reinterpret_cast<u64>(h64),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
            widen_oa(arg32(r, sp, 3)),
            arg32(r, sp, 4),
            cap_count,
            caps64,
            h_count,
            reinterpret_cast<u64>(handles64),
        });
        if (nt_success(s) && h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtFilterToken") == 0) {
        const u32 h_ptr = arg32(r, sp, 5);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            widen_token_groups(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            widen_token_groups(arg32(r, sp, 4)),
            reinterpret_cast<u64>(h64),
        });
        if (nt_success(s) && h_ptr && is_writable_mem32(h_ptr, 4)) write_u32(h_ptr, static_cast<u32>(*h64));
        return s;
    }
    if (std::strcmp(name, "NtAdjustGroupsToken") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 1) ? 0ull : widen_token_groups(arg32(r, sp, 2)),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
    }
    if (std::strcmp(name, "NtImpersonateAnonymousToken") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0))});
    }
    if (std::strcmp(name, "NtImpersonateThread") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
        });
    }
    if (std::strcmp(name, "NtCompareTokens") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            expand_handle(arg32(r, sp, 1)),
            arg32(r, sp, 2),
        });
    }
    if (std::strcmp(name, "NtQuerySecurityAttributesToken") == 0) {
        const u32 count = arg32(r, sp, 2);
        const u32 buf = arg32(r, sp, 3);
        const u32 len = arg32(r, sp, 4);
        const u32 ret_ptr = arg32(r, sp, 5);
        if (count > 0) return 0xC0000225u;  // STATUS_NOT_FOUND
        if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 12u);
        if (len < 12u || !is_writable_mem32(buf, 12u)) return st::BUFFER_TOO_SMALL;
        const u16 ver = 1, res = 0;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf + 0)), &ver, 2);
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf + 2)), &res, 2);
        write_u32(buf + 4, 0u);
        write_u32(buf + 8, 0u);
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtQueryInformationJobObject") == 0) {
        const u64 job_h = expand_handle(arg32(r, sp, 0));
        const u32 cls = arg32(r, sp, 1);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret_ptr = arg32(r, sp, 4);
        if (job_h == 0 && (!process().cell || !process().cell->job)) return st::ACCESS_DENIED;
        if (cls == 2 || cls == 9) {  // BasicLimit (0x30/0x40) / ExtendedLimit (0x70/0x90)
            const u32 sz64 = (cls == 2) ? 0x40u : 0x90u;
            auto* tmp = scratch.alloc<u8>(sz64);
            auto* r64 = scratch.alloc<u32>(1);
            if (!tmp || !r64) return st::NO_MEMORY;
            std::memset(tmp, 0, sz64);
            NTSTATUS s = call_nt64(name, {job_h, cls, reinterpret_cast<u64>(tmp), sz64, reinterpret_cast<u64>(r64)});
            if (nt_success(s) && buf && len && is_writable_mem32(buf, len)) {
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), tmp, std::min<u32>(len, sz64));
                if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, len);
            }
            return s;
        }
        return call_nt64(name, {job_h, cls, buf, len, ret_ptr});
    }
    if (std::strcmp(name, "NtTraceControl") == 0) {
        return call_nt64("NtTraceControl", {
            arg32(r, sp, 0) | 0x80000000u,
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
    }
    if (std::strcmp(name, "NtTraceEvent") == 0) {
        return call_nt64("NtTraceEvent", {
            arg32(r, sp, 0),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
        });
    }
    if (std::strcmp(name, "NtQueryWnfStateData") == 0 ||
        std::strcmp(name, "NtQueryWnfStateNameInformation") == 0 ||
        std::strcmp(name, "NtSubscribeWnfStateChange") == 0 ||
        std::strcmp(name, "NtUnsubscribeWnfStateChange") == 0 ||
        std::strcmp(name, "NtGetCompleteWnfStateSubscription") == 0 ||
        std::strcmp(name, "NtCreateWnfStateName") == 0 ||
        std::strcmp(name, "NtDeleteWnfStateName") == 0 ||
        std::strcmp(name, "NtDeleteWnfStateData") == 0 ||
        std::strcmp(name, "NtUpdateWnfStateData") == 0) {
        const u32 a0 = arg32(r, sp, 0), a1 = arg32(r, sp, 1), a2 = arg32(r, sp, 2),
                  a3 = arg32(r, sp, 3), a4 = arg32(r, sp, 4), a5 = arg32(r, sp, 5), a6 = arg32(r, sp, 6);
        const NTSTATUS s = call_nt64(name, {a0, a1, a2, a3, a4, a5, a6});
        const bool is_q = std::strcmp(name, "NtQueryWnfStateData") == 0;
        const bool is_sub = std::strcmp(name, "NtSubscribeWnfStateChange") == 0;
        if ((is_q || is_sub) && a0 && is_valid_mem32(a0, 8)) {
            u64 state_id = 0;
            std::memcpy(&state_id, reinterpret_cast<const void*>(static_cast<uintptr_t>(a0)), 8);
            static std::mutex s_wnf_mu;
            static std::unordered_set<u64> s_wnf_seen;
            bool should_log = false;
            {
                std::lock_guard<std::mutex> lk(s_wnf_mu);
                if (s_wnf_seen.size() < 32 && s_wnf_seen.insert(state_id ^ (is_q ? 1ull : 0ull)).second) {
                    should_log = true;
                }
            }
            if (should_log) {
                const u32 stamp = (is_q && a3 && is_valid_mem32(a3, 4)) ? read_u32(a3) : 0;
                const u32 len = (is_q && a5 && is_valid_mem32(a5, 4)) ? read_u32(a5) : 0;
                PN_INFO("[wp81-wnf] %s state=0x%016llx -> 0x%08x (stamp=%u len=%u)",
                        is_q ? "Q" : "Sub", static_cast<unsigned long long>(state_id), s, stamp, len);
            }
        }
        return s;
    }
    if (std::strcmp(name, "NtRaiseHardError") == 0) {
        const u32 status_code = arg32(r, sp, 0);
        const u32 nparams = arg32(r, sp, 1);
        const u32 params = arg32(r, sp, 3);
        PN_INFO("[wp81] NtRaiseHardError(status=0x%08x lr=0x%08x nparams=%u params=0x%08x)",
                status_code, st.lr_at_syscall, nparams, params);
        dump_sys_ring();
        return st::SUCCESS;
    }
    if (std::strcmp(name, "NtContinue") == 0) {
        const u32 ctx32 = arg32(r, sp, 0);
        // ARM CONTEXT: ContextFlags(0x00), R0..R12(0x04..0x34), Sp(0x38), Lr(0x3C), Pc(0x40), Cpsr(0x44)
        if (ctx32 && is_valid_mem32(ctx32, 0x48)) {
            const auto* p = reinterpret_cast<const u32*>(static_cast<uintptr_t>(ctx32));
            for (int i = 0; i < 13; ++i) st.r[i] = p[1 + i];
            st.r[13] = p[14];
            st.r[14] = p[15];
            st.r[15] = p[16];
            st.cpsr = p[17];
            st.context_replaced = true;
            {
                static std::atomic<bool> s_reported{false};
                if (!s_reported.exchange(true)) {
                    notify_boot_status("SMSS.EXE RUNNING", "LDRINITIALIZETHUNK COMPLETE -> SMSS.EXE");
                }
            }
            return st.r[0];
        }
        return st::ACCESS_VIOLATION;
    }

    handled = false;
    return st::NOT_IMPLEMENTED;
}

}  // namespace

bool active() { return g_active.load(std::memory_order_relaxed); }
void set_active(bool on) { g_active.store(on, std::memory_order_relaxed); }
u32 last_guest_pc() { return g_last_guest_pc.load(std::memory_order_relaxed); }
u32 last_ssn() { return g_last_ssn.load(std::memory_order_relaxed); }
void set_last_guest_pc(u32 pc) { g_last_guest_pc.store(pc, std::memory_order_relaxed); }
void set_last_ssn(u32 ssn) { g_last_ssn.store(ssn, std::memory_order_relaxed); }

void set_status_hook(StatusHook fn) { g_status_hook.store(fn, std::memory_order_release); }
void notify_boot_status(const char* headline, const char* line) {
    StatusHook fn = g_status_hook.load(std::memory_order_acquire);
    if (fn && headline && line) fn(headline, line);
}

void bind_manual_syscall32(u32 ssn, const char* name) {
    if (ssn >= 0x4000 || !name) return;
    std::lock_guard<std::mutex> lk(g_table_mu);
    g_names.emplace_back(name);
    g_table[ssn].name = g_names.back().c_str();
    g_table[ssn].fn = find_syscall_handler(name);
}

int bind_syscalls_arm32(u64 image_base, const char* image_name) {
    std::lock_guard<std::mutex> lk(g_table_mu);
    int total = 0;
    int bound = 0;
    const bool is_ntdll = image_name && ::strcasecmp(image_name, "ntdll.dll") == 0;
    pe_exports(image_base, [&](const char* name, u64 va) {
        if (!name || (is_ntdll && (name[0] != 'N' || name[1] != 't'))) return;
        u32 ssn = 0;
        if (!decode_thumb2_syscall_stub(va, ssn)) return;
        if (ssn >= 0x4000) return;
        ++total;
        if (!g_table[ssn].name) {
            g_names.emplace_back(name);
            g_table[ssn].name = g_names.back().c_str();
            Handler h = find_syscall_handler(name);
            g_table[ssn].fn = h;
            if (h) ++bound;
        }
    });
    PN_INFO("[wp81] %s: scanned %d ARM32 Thumb-2 syscall stubs (%d mapped to PocketNT handlers)", image_name, total, bound);
    return total;
}

const char* syscall32_name(u32 ssn) {
    return (ssn < 0x4000 && g_table[ssn].name) ? g_table[ssn].name : "unknown";
}

u64 syscall32_count() { return g_total_syscalls.load(std::memory_order_relaxed); }

u32 missing_syscall32_count() {
    u32 missing = 0;
    for (u32 i = 0; i < 0x4000; ++i) {
        if (g_table[i].missing_logged.load(std::memory_order_relaxed)) ++missing;
    }
    return missing;
}

void dump_syscall32_summary() {
    struct Entry { u32 ssn; const char* name; u64 hits; bool missing; };
    std::vector<Entry> seen;
    for (u32 i = 0; i < 0x4000; ++i) {
        u64 h = g_table[i].hits.load(std::memory_order_relaxed);
        if (h > 0) seen.push_back({i, g_table[i].name ? g_table[i].name : "?", h, g_table[i].missing_logged.load(std::memory_order_relaxed)});
    }
    std::sort(seen.begin(), seen.end(), [](const Entry& a, const Entry& b) { return a.hits > b.hits; });
    PN_INFO("[wp81] syscall summary: %llu total, %zu distinct, %u missing",
            static_cast<unsigned long long>(g_total_syscalls.load()), seen.size(), missing_syscall32_count());
    for (size_t i = 0; i < std::min<size_t>(seen.size(), 40); ++i) {
        PN_INFO("  ssn=0x%04x %-36s hits=%llu%s", seen[i].ssn, seen[i].name,
                static_cast<unsigned long long>(seen[i].hits), seen[i].missing ? " [MISSING]" : "");
    }
}

u32 dispatch_syscall32(u32 ssn, u32* r, u32 sp, Arm32State& st) {
    g_total_syscalls.fetch_add(1, std::memory_order_relaxed);
    set_last_ssn(ssn);
    set_last_guest_pc(st.r[15]);
    ++st.syscalls;
    if (ssn >= 0x4000) {
        PN_INFO("[wp81-missing] ssn=0x%04x name=out-of-range lr=0x%08x", ssn, st.lr_at_syscall);
        if (g_verbose >= 1) {
            std::fprintf(stderr, "[wp81-missing] ssn=0x%04x name=out-of-range lr=0x%08x\n", ssn, st.lr_at_syscall);
            std::fflush(stderr);
        }
        return st::INVALID_SYSTEM_SERVICE;
    }
    Slot32& slot = g_table[ssn];
    slot.hits.fetch_add(1, std::memory_order_relaxed);
    const char* name = slot.name ? slot.name : "unknown";
    const u32 r0_in = r[0], r1_in = r[1], r2_in = r[2], r3_in = r[3];

    if ((ssn & 0xF000u) == 0x1000u) {
        bool handled = false;
        NTSTATUS s = dispatch_win32k32(ssn, name, r, sp, st, handled);
        if (handled) {
            record_sys_ring(st.syscalls, ssn, name, st.lr_at_syscall, r0_in, r1_in, r2_in, r3_in, s);
            if (s == st::INVALID_INFO_CLASS || s == st::NOT_IMPLEMENTED) {
                static std::atomic<u32> s_err_logs{0};
                if (s_err_logs.fetch_add(1, std::memory_order_relaxed) < 64u) {
                    PN_INFO("[wp81-err #%llu] ssn=0x%04x %s lr=0x%08x (r0=%08x r1=%08x r2=%08x r3=%08x) -> 0x%08x",
                            static_cast<unsigned long long>(st.syscalls), ssn, name, st.lr_at_syscall,
                            r0_in, r1_in, r2_in, r3_in, s);
                }
            }
            if (g_verbose >= 1 && st.syscalls <= 2500) {
                std::fprintf(stderr, "[wp81-sys #%llu] ssn=0x%04x %s(r0=%08x r1=%08x r2=%08x r3=%08x) -> 0x%08x\n",
                             static_cast<unsigned long long>(st.syscalls), ssn, name, r0_in, r1_in, r2_in, r3_in, s);
                std::fflush(stderr);
            }
            return s;
        }
    }

    if (slot.name) {
        bool handled = false;
        NTSTATUS s = handle_known_wp81(slot.name, r, sp, st, handled);
        if (handled) {
            record_sys_ring(st.syscalls, ssn, name, st.lr_at_syscall, r0_in, r1_in, r2_in, r3_in, s);
            const bool benign_remote_proto =
                s == st::INVALID_PARAMETER &&
                std::strcmp(name, "NtQueryInformationFile") == 0 &&
                (is_valid_mem32(sp, 4) ? read_u32(sp) : 0u) == 55u;
            const bool interesting_err =
                !benign_remote_proto &&
                (s == st::INVALID_INFO_CLASS || s == st::NOT_IMPLEMENTED ||
                 s == st::ACCESS_DENIED || s == st::PRIVILEGE_NOT_HELD ||
                 s == st::BAD_IMPERSONATION_LEVEL || s == st::BAD_TOKEN_TYPE ||
                 s == st::INVALID_PARAMETER ||
                 (!nt_success(s) && s != st::BUFFER_TOO_SMALL && s != st::OBJECT_NAME_NOT_FOUND && s != st::NO_TOKEN &&
                  (std::strcmp(name, "NtFilterToken") == 0 ||
                   std::strcmp(name, "NtDuplicateToken") == 0 ||
                   std::strcmp(name, "NtSetInformationToken") == 0 ||
                   std::strcmp(name, "NtLoadKey") == 0 ||
                   std::strcmp(name, "NtLoadKey2") == 0 ||
                   std::strcmp(name, "NtLoadKeyEx") == 0)));
            if (interesting_err) {
                static std::atomic<u32> s_err_logs{0};
                if (s_err_logs.fetch_add(1, std::memory_order_relaxed) < 128u) {
                    PN_INFO("[wp81-err #%llu] ssn=0x%04x %s lr=0x%08x (r0=%08x r1=%08x r2=%08x r3=%08x) -> 0x%08x",
                            static_cast<unsigned long long>(st.syscalls), ssn, name, st.lr_at_syscall,
                            r0_in, r1_in, r2_in, r3_in, s);
                }
            }
            if (g_verbose >= 1 && g_post_loadkey_trace.load(std::memory_order_relaxed) > 0) {
                const bool is_open_or_create_file =
                    std::strcmp(name, "NtOpenFile") == 0 || std::strcmp(name, "NtCreateFile") == 0;
                const bool is_open_key =
                    std::strcmp(name, "NtOpenKey") == 0 || std::strcmp(name, "NtOpenKeyEx") == 0;
                const bool is_ioctl =
                    std::strcmp(name, "NtDeviceIoControlFile") == 0 || std::strcmp(name, "NtFsControlFile") == 0;
                const bool is_keep =
                    (std::strcmp(name, "NtCreateFile") == 0 && s != 0xC0000035u) ||
                    (std::strcmp(name, "NtOpenFile") == 0 && s != 0u) ||
                    (is_open_key && !nt_success(s)) ||
                    std::strcmp(name, "NtCreateKey") == 0 ||
                    std::strcmp(name, "NtFlushKey") == 0 ||
                    std::strcmp(name, "NtFlushBuffersFile") == 0 ||
                    std::strcmp(name, "NtFlushBuffersFileEx") == 0 ||
                    is_ioctl ||
                    std::strcmp(name, "NtSetValueKey") == 0 ||
                    std::strcmp(name, "NtLoadKey") == 0 ||
                    std::strcmp(name, "NtLoadKey2") == 0 ||
                    std::strcmp(name, "NtLoadKeyEx") == 0 ||
                    std::strcmp(name, "NtUnloadKey") == 0 ||
                    std::strcmp(name, "NtUnloadKey2") == 0 ||
                    std::strcmp(name, "NtUnloadKeyEx") == 0 ||
                    std::strcmp(name, "NtAlpcConnectPort") == 0 ||
                    std::strcmp(name, "NtAlpcConnectPortEx") == 0 ||
                    std::strcmp(name, "NtAlpcSendWaitReceivePort") == 0 ||
                    std::strcmp(name, "NtQueryAttributesFile") == 0 ||
                    std::strcmp(name, "NtQueryFullAttributesFile") == 0;
                if (is_keep) {
                    u32 rem = g_post_loadkey_trace.load(std::memory_order_relaxed);
                    while (rem > 0 && !g_post_loadkey_trace.compare_exchange_weak(rem, rem - 1, std::memory_order_relaxed)) {}
                    if (rem > 0) {
                        if (is_open_or_create_file || is_open_key || std::strcmp(name, "NtCreateKey") == 0) {
                            const std::string path = oa32_path_narrow(r2_in);
                            PN_INFO("[wp81-postload #%llu] ssn=0x%04x %s lr=0x%08x (r0=%08x r1=%08x r2=%08x r3=%08x) path=\"%s\" -> 0x%08x",
                                    static_cast<unsigned long long>(st.syscalls), ssn, name, st.lr_at_syscall,
                                    r0_in, r1_in, r2_in, r3_in, path.c_str(), s);
                        } else if (std::strcmp(name, "NtQueryAttributesFile") == 0 ||
                                   std::strcmp(name, "NtQueryFullAttributesFile") == 0) {
                            const std::string path = oa32_path_narrow(r0_in);
                            PN_INFO("[wp81-postload #%llu] ssn=0x%04x %s lr=0x%08x path=\"%s\" -> 0x%08x",
                                    static_cast<unsigned long long>(st.syscalls), ssn, name, st.lr_at_syscall,
                                    path.c_str(), s);
                        } else if (is_ioctl) {
                            const u32 ioctl = is_valid_mem32(sp + 4u, 4) ? read_u32(sp + 4u) : 0u;
                            PN_INFO("[wp81-postload #%llu] ssn=0x%04x %s lr=0x%08x (r0=%08x ioctl=0x%08x) -> 0x%08x",
                                    static_cast<unsigned long long>(st.syscalls), ssn, name, st.lr_at_syscall,
                                    r0_in, ioctl, s);
                        } else {
                            PN_INFO("[wp81-postload #%llu] ssn=0x%04x %s lr=0x%08x (r0=%08x r1=%08x r2=%08x r3=%08x) -> 0x%08x",
                                    static_cast<unsigned long long>(st.syscalls), ssn, name, st.lr_at_syscall,
                                    r0_in, r1_in, r2_in, r3_in, s);
                        }
                    }
                }
            }
            if (g_verbose >= 1 && st.syscalls <= 2500) {
                std::fprintf(stderr, "[wp81-sys #%llu] ssn=0x%04x %s(r0=%08x r1=%08x r2=%08x r3=%08x) -> 0x%08x\n",
                             static_cast<unsigned long long>(st.syscalls), ssn, name, r0_in, r1_in, r2_in, r3_in, s);
                std::fflush(stderr);
            }
            return s;
        }
    }

    record_sys_ring(st.syscalls, ssn, name, st.lr_at_syscall, r0_in, r1_in, r2_in, r3_in, st::NOT_IMPLEMENTED);
    if (!slot.missing_logged.exchange(true)) {
        PN_INFO("[wp81-missing] ssn=0x%04x name=%s lr=0x%08x r0=%08x r1=%08x r2=%08x r3=%08x",
                ssn, name, st.lr_at_syscall, r[0], r[1], r[2], r[3]);
        if (g_verbose >= 1) {
            std::fprintf(stderr, "[wp81-missing] ssn=0x%04x name=%s lr=0x%08x r0=%08x r1=%08x r2=%08x r3=%08x\n",
                         ssn, name, st.lr_at_syscall, r[0], r[1], r[2], r[3]);
            std::fflush(stderr);
        }
    }
    return st::NOT_IMPLEMENTED;
}

}  // namespace pn::wp81
