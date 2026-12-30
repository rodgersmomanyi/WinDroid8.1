// Thumb-2 ARMNT (WP8.1 NT 6.3) syscall stub scanner and 32->64 syscall dispatcher.
#include "wp81.hpp"

#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "../image.hpp"
#include "../log.hpp"
#include "../syscall.hpp"
#include "../thread.hpp"
#include "../vm.hpp"

namespace pn::wp81 {

namespace {

std::atomic<bool> g_active{false};
std::atomic<u64> g_total_syscalls{0};
std::atomic<u32> g_last_guest_pc{0};
std::atomic<u32> g_last_ssn{0xFFFFFFFFu};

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
    static constexpr size_t kSize = 0x10000;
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
        const u32 base_ptr = arg32(r, sp, 1);
        const u32 size_ptr = arg32(r, sp, 3);
        const u32 alloc_type = arg32(r, sp, 4);
        const u32 prot = arg32(r, sp, 5);
        if (!is_writable_mem32(base_ptr, 4) || !is_writable_mem32(size_ptr, 4)) return st::ACCESS_VIOLATION;
        u64 base = read_u32(base_ptr);
        u64 size = read_u32(size_ptr);
        if (size == 0) return st::INVALID_PARAMETER;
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
        const u32 base_ptr = arg32(r, sp, 1);
        const u32 size_ptr = arg32(r, sp, 2);
        const u32 free_type = arg32(r, sp, 3);
        if (!is_writable_mem32(base_ptr, 4) || !is_writable_mem32(size_ptr, 4)) return st::ACCESS_VIOLATION;
        u64 base = read_u32(base_ptr);
        u64 size = read_u32(size_ptr);
        NTSTATUS s = AddressSpace::get().free(base, size, free_type);
        if (nt_success(s)) {
            write_u32(base_ptr, static_cast<u32>(base));
            write_u32(size_ptr, static_cast<u32>(size));
        }
        return s;
    }

    if (std::strcmp(name, "NtProtectVirtualMemory") == 0) {
        const u32 base_ptr = arg32(r, sp, 1);
        const u32 size_ptr = arg32(r, sp, 2);
        const u32 new_prot = arg32(r, sp, 3);
        const u32 old_ptr = arg32(r, sp, 4);
        if (!is_writable_mem32(base_ptr, 4) || !is_writable_mem32(size_ptr, 4)) return st::ACCESS_VIOLATION;
        u64 base = read_u32(base_ptr);
        u64 size = read_u32(size_ptr);
        u32 old_prot = 0;
        NTSTATUS s = AddressSpace::get().protect(base, size, new_prot, old_prot);
        if (nt_success(s)) {
            write_u32(base_ptr, static_cast<u32>(base));
            write_u32(size_ptr, static_cast<u32>(size));
            if (old_ptr && is_writable_mem32(old_ptr, 4)) write_u32(old_ptr, old_prot);
        }
        return s;
    }

    if (std::strcmp(name, "NtQueryVirtualMemory") == 0) {
        const u32 addr = arg32(r, sp, 1);
        const u32 cls = arg32(r, sp, 2);
        const u32 buf = arg32(r, sp, 3);
        const u32 len = arg32(r, sp, 4);
        const u32 ret_ptr = arg32(r, sp, 5);
        if (cls != 0) return st::INVALID_INFO_CLASS;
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
        if (!AddressSpace::get().query(addr, mi)) return st::INVALID_ADDRESS;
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

    if (std::strcmp(name, "NtFlushInstructionCache") == 0) {
        return st::SUCCESS;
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

    if (std::strcmp(name, "NtTerminateProcess") == 0 || std::strcmp(name, "NtTerminateThread") == 0) {
        st.terminated = true;
        st.exit_status = arg32(r, sp, 1);
        PN_INFO("[wp81] %s(status=0x%08x)", name, st.exit_status);
        return st::SUCCESS;
    }

    if (std::strcmp(name, "NtQuerySystemInformation") == 0) {
        const u32 cls = arg32(r, sp, 0);
        const u32 buf = arg32(r, sp, 1);
        const u32 len = arg32(r, sp, 2);
        const u32 ret_ptr = arg32(r, sp, 3);
        if (cls == 0) {  // SystemBasicInformation (32-bit, 0x2C bytes)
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
        return st::INVALID_INFO_CLASS;
    }

    if (std::strcmp(name, "NtQueryInformationProcess") == 0) {
        const u32 cls = arg32(r, sp, 1);
        const u32 buf = arg32(r, sp, 2);
        const u32 len = arg32(r, sp, 3);
        const u32 ret_ptr = arg32(r, sp, 4);
        if (cls == 0 && len >= 24 && is_writable_mem32(buf, 24)) {  // ProcessBasicInformation32
            u32 pbi[6] = {0, st.peb32, 1, 0, static_cast<u32>(getpid()), 4};
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf)), pbi, sizeof(pbi));
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 24);
            return st::SUCCESS;
        }
        if (cls == 0x1A && len >= 4 && is_writable_mem32(buf, 4)) {  // ProcessWow64Information = 0 on native ARM32
            write_u32(buf, 0);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            return st::SUCCESS;
        }
        if (cls == 0x07 && len >= 4 && is_writable_mem32(buf, 4)) {  // ProcessDebugPort = 0
            write_u32(buf, 0);
            if (ret_ptr && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, 4);
            return st::SUCCESS;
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
        a64->SecurityDescriptor = static_cast<u64>(a32.SecurityDescriptor);
        a64->SecurityQualityOfService = static_cast<u64>(a32.SecurityQualityOfService);
        return reinterpret_cast<u64>(a64);
    };

    auto narrow_iosb = [](u32 iosb32_addr) -> u64 {
        return iosb32_addr ? (static_cast<u64>(iosb32_addr) | kNarrowBlock) : 0;
    };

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
        return s;
    }
    if (std::strcmp(name, "NtOpenFile") == 0) {
        const u32 h_ptr = arg32(r, sp, 0);
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtOpenFile", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
            narrow_iosb(arg32(r, sp, 3)),
            arg32(r, sp, 4),
            arg32(r, sp, 5),
        });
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
    if (std::strcmp(name, "NtQueryInformationFile") == 0 || std::strcmp(name, "NtSetInformationFile") == 0) {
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
    if (std::strcmp(name, "NtDeviceIoControlFile") == 0 || std::strcmp(name, "NtFsControlFile") == 0) {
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
        auto* h64 = scratch.alloc<u64>(1);
        if (!h64) return st::NO_MEMORY;
        NTSTATUS s = call_nt64("NtOpenSection", {
            reinterpret_cast<u64>(h64),
            arg32(r, sp, 1),
            widen_oa(arg32(r, sp, 2)),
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
        return s;
    }
    if (std::strcmp(name, "NtUnmapViewOfSection") == 0) {
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1)});
    }
    if (std::strcmp(name, "NtQuerySection") == 0) {
        const u32 ret_ptr = arg32(r, sp, 4);
        auto* ret64 = scratch.alloc<u64>(1);
        NTSTATUS s = call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            ret_ptr && ret64 ? reinterpret_cast<u64>(ret64) : 0,
        });
        if (ret_ptr && ret64 && is_writable_mem32(ret_ptr, 4)) write_u32(ret_ptr, static_cast<u32>(*ret64));
        return s;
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
        return call_nt64(name, {expand_handle(arg32(r, sp, 0)), arg32(r, sp, 1), arg32(r, sp, 2)});
    }
    if (std::strcmp(name, "NtWaitForMultipleObjects") == 0) {
        const u32 count = arg32(r, sp, 0);
        const u32 arr32 = arg32(r, sp, 1);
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
        std::strcmp(name, "NtOpenSymbolicLinkObject") == 0) {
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
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            arg32(r, sp, 4),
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
    if (std::strcmp(name, "NtQuerySystemTime") == 0) {
        return call_nt64(name, {arg32(r, sp, 0)});
    }
    if (std::strcmp(name, "NtYieldExecution") == 0) {
        return call_nt64(name, {});
    }
    if (std::strcmp(name, "NtSetInformationThread") == 0 || std::strcmp(name, "NtQueryInformationThread") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
            std::strcmp(name, "NtQueryInformationThread") == 0 ? arg32(r, sp, 4) : 0,
        });
    }
    if (std::strcmp(name, "NtSetInformationProcess") == 0) {
        return call_nt64(name, {
            expand_handle(arg32(r, sp, 0)),
            arg32(r, sp, 1),
            arg32(r, sp, 2),
            arg32(r, sp, 3),
        });
    }
    if (std::strcmp(name, "NtRaiseHardError") == 0) {
        const u32 status_code = arg32(r, sp, 0);
        PN_INFO("[wp81] NtRaiseHardError(status=0x%08x)", status_code);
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
    pe_exports(image_base, [&](const char* name, u64 va) {
        if (!name || (name[0] != 'N' || name[1] != 't')) return;
        u32 ssn = 0;
        if (!decode_thumb2_syscall_stub(va, ssn)) return;
        if (ssn >= 0x4000) return;
        ++total;
        g_names.emplace_back(name);
        g_table[ssn].name = g_names.back().c_str();
        Handler h = find_syscall_handler(name);
        g_table[ssn].fn = h;
        if (h) ++bound;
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

    if (slot.name) {
        bool handled = false;
        NTSTATUS s = handle_known_wp81(slot.name, r, sp, st, handled);
        if (handled) {
            if (g_verbose >= 1 && st.syscalls <= 200) {
                std::fprintf(stderr, "[wp81-sys #%llu] ssn=0x%04x %s(r0=%08x r1=%08x r2=%08x r3=%08x) -> 0x%08x\n",
                             static_cast<unsigned long long>(st.syscalls), ssn, name, r[0], r[1], r[2], r[3], s);
                std::fflush(stderr);
            }
            return s;
        }
    }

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
