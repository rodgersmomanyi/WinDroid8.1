// Standalone pure-ARM32 (Thumb-2) Dynarmic execution engine for Windows Phone 8.1 (NT 6.3).
#include "wp81.hpp"

#include <asm/hwcap.h>
#include <sys/auxv.h>
#include <time.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>

#include <dynarmic/interface/A32/a32.h>
#include <dynarmic/interface/A32/config.h>
#include <dynarmic/interface/A32/coprocessor.h>
#include <dynarmic/interface/exclusive_monitor.h>

#include "../log.hpp"
#include "../vm.hpp"

namespace pn::wp81 {

namespace jit = Dynarmic::A32;
using Dynarmic::HaltReason;

namespace {

constexpr size_t kWp81CodeCache = 64u << 20;
Dynarmic::ExclusiveMonitor g_exclusive_monitor{64};
std::atomic<u32> g_next_cpu_id{0};
std::atomic<bool> g_stop_requested{false};
std::atomic<u64> g_jit_cache_gen{1};

struct Cp15Wp81 final : jit::Coprocessor {
    using CR = jit::CoprocReg;
    u32 tpidrurw = 0;  // Guest TEB32
    u32 tpidruro = 0;

    static u64 barrier(void*, u32, u32) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return 0;
    }
    static u64 cycles(void*, u32, u32) {
        u64 v = 0;
        asm volatile("mrs %0, cntvct_el0" : "=r"(v));
        return v;
    }

    std::optional<Callback> CompileInternalOperation(bool, unsigned, CR, CR, CR, unsigned) override {
        return std::nullopt;
    }
    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned op1, CR n, CR m, unsigned op2) override {
        if (!two && !op1 && n == CR::C7 && ((m == CR::C10 && (op2 == 4 || op2 == 5)) || (m == CR::C5 && op2 == 4)))
            return Callback{barrier, std::nullopt};
        if (!two && !op1 && n == CR::C13 && m == CR::C0 && op2 == 2) return &tpidrurw;
        return {};
    }
    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned, CR) override { return {}; }
    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned op1, CR n, CR m, unsigned op2) override {
        if (!two && !op1 && n == CR::C13 && m == CR::C0 && op2 == 2) return &tpidrurw;
        if (!two && !op1 && n == CR::C13 && m == CR::C0 && op2 == 3) return &tpidruro;
        if (!two && !op1 && n == CR::C9 && m == CR::C13 && !op2) return Callback{cycles, std::nullopt};
        return {};
    }
    CallbackOrAccessTwoWords CompileGetTwoWords(bool two, unsigned op, CR m) override {
        if (!two && !op && m == CR::C9) return Callback{cycles, std::nullopt};
        return {};
    }
    std::optional<Callback> CompileLoadWords(bool, bool, CR, std::optional<u8>) override { return std::nullopt; }
    std::optional<Callback> CompileStoreWords(bool, bool, CR, std::optional<u8>) override { return std::nullopt; }
};

struct Memory32 final : jit::UserCallbacks {
    Arm32State* st = nullptr;
    jit::Jit* cpu = nullptr;
    bool svc_pending = false;
    u32 svc_imm = 0;
    bool faulted = false;
    bool udf_syscall = false;

    bool check_read(u32 addr, u32 len) {
        if (addr >= kWp81MaxUserAddress || static_cast<u64>(addr) + len > kWp81MaxUserAddress ||
            !AddressSpace::get().readable(addr, len)) {
            if (!faulted) {
                faulted = true;
                st->faults++;
                st->fault_reason = "read access violation";
                st->fault_addr = addr;
                st->fault_pc = cpu ? cpu->Regs()[15] : 0;
                if (cpu) cpu->HaltExecution(HaltReason::UserDefined2);
            }
            return false;
        }
        return true;
    }

    bool check_write(u32 addr, u32 len) {
        if (addr >= kWp81MaxUserAddress || static_cast<u64>(addr) + len > kWp81MaxUserAddress ||
            !AddressSpace::get().writable(addr, len)) {
            if (!faulted) {
                faulted = true;
                st->faults++;
                st->fault_reason = "write access violation";
                st->fault_addr = addr;
                st->fault_pc = cpu ? cpu->Regs()[15] : 0;
                if (cpu) cpu->HaltExecution(HaltReason::UserDefined2);
            }
            return false;
        }
        return true;
    }

    std::optional<u32> MemoryReadCode(u32 vaddr) override {
        if (vaddr >= kWp81MaxUserAddress || !AddressSpace::get().readable(vaddr, 4)) return std::nullopt;
        u32 v = 0;
        std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(vaddr)), 4);
        return v;
    }

    u8 MemoryRead8(u32 vaddr) override {
        if (!check_read(vaddr, 1)) return 0;
        return *reinterpret_cast<const u8*>(static_cast<uintptr_t>(vaddr));
    }
    u16 MemoryRead16(u32 vaddr) override {
        if (!check_read(vaddr, 2)) return 0;
        u16 v = 0;
        std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(vaddr)), 2);
        return v;
    }
    u32 MemoryRead32(u32 vaddr) override {
        if (!check_read(vaddr, 4)) return 0;
        u32 v = 0;
        std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(vaddr)), 4);
        return v;
    }
    u64 MemoryRead64(u32 vaddr) override {
        if (!check_read(vaddr, 8)) return 0;
        u64 v = 0;
        std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(vaddr)), 8);
        return v;
    }

    void MemoryWrite8(u32 vaddr, u8 value) override {
        if (!check_write(vaddr, 1)) return;
        *reinterpret_cast<u8*>(static_cast<uintptr_t>(vaddr)) = value;
    }
    void MemoryWrite16(u32 vaddr, u16 value) override {
        if (!check_write(vaddr, 2)) return;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(vaddr)), &value, 2);
    }
    void MemoryWrite32(u32 vaddr, u32 value) override {
        if (!check_write(vaddr, 4)) return;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(vaddr)), &value, 4);
    }
    void MemoryWrite64(u32 vaddr, u64 value) override {
        if (!check_write(vaddr, 8)) return;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(vaddr)), &value, 8);
    }

    bool MemoryWriteExclusive8(u32 vaddr, u8 value, u8 expected) override {
        if (!check_write(vaddr, 1)) return false;
        auto* p = reinterpret_cast<u8*>(static_cast<uintptr_t>(vaddr));
        return __atomic_compare_exchange_n(p, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    bool MemoryWriteExclusive16(u32 vaddr, u16 value, u16 expected) override {
        if (!check_write(vaddr, 2)) return false;
        auto* p = reinterpret_cast<u16*>(static_cast<uintptr_t>(vaddr));
        return __atomic_compare_exchange_n(p, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    bool MemoryWriteExclusive32(u32 vaddr, u32 value, u32 expected) override {
        if (!check_write(vaddr, 4)) return false;
        auto* p = reinterpret_cast<u32*>(static_cast<uintptr_t>(vaddr));
        return __atomic_compare_exchange_n(p, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    bool MemoryWriteExclusive64(u32 vaddr, u64 value, u64 expected) override {
        if (!check_write(vaddr, 8)) return false;
        auto* p = reinterpret_cast<u64*>(static_cast<uintptr_t>(vaddr));
        return __atomic_compare_exchange_n(p, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }

    void InterpreterFallback(u32 pc, size_t) override {
        faulted = true;
        st->faults++;
        st->fault_reason = "interpreter fallback";
        st->fault_addr = pc;
        st->fault_pc = pc;
        if (cpu) cpu->HaltExecution(HaltReason::UserDefined2);
    }

    void CallSVC(u32 swi) override {
        svc_pending = true;
        svc_imm = swi;
        if (cpu) cpu->HaltExecution(HaltReason::UserDefined1);
    }

    void ExceptionRaised(u32 pc, jit::Exception e) override {
        const auto kind = static_cast<jit::Exception>(static_cast<u32>(e) & 0xFF);
        if (kind == jit::Exception::UndefinedInstruction && AddressSpace::get().readable(pc, 2)) {
            u16 hw = 0;
            std::memcpy(&hw, reinterpret_cast<const void*>(static_cast<uintptr_t>(pc)), 2);
            if (hw == 0xDEF8) {  // Thumb-2 NT syscall UDF #0xF8
                udf_syscall = true;
                svc_pending = true;
                svc_imm = 1;
                if (cpu) cpu->HaltExecution(HaltReason::UserDefined1);
                return;
            }
            if (hw == 0xDEFA) {  // __rdpmccntr64
                const u64 cyc = Cp15Wp81::cycles(nullptr, 0, 0);
                cpu->Regs()[0] = static_cast<u32>(cyc);
                cpu->Regs()[1] = static_cast<u32>(cyc >> 32);
                cpu->Regs()[15] = pc + 2;
                return;
            }
            if (hw == 0xDEFD && cpu) {  // Debug print: r0=text, r1=len, r12=1
                const u32 r0 = cpu->Regs()[0];
                const u32 r1 = cpu->Regs()[1] & 0xFFFFu;
                if (cpu->Regs()[12] == 1 && r1 > 0 && AddressSpace::get().readable(r0, r1)) {
                    std::string text(reinterpret_cast<const char*>(static_cast<uintptr_t>(r0)), r1);
                    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
                    PN_INFO("[wp81-debug] %s", text.c_str());
                }
                cpu->Regs()[0] = 0;
                cpu->Regs()[15] = pc + 4;
                return;
            }
        }
        faulted = true;
        st->faults++;
        st->fault_addr = pc;
        st->fault_pc = pc;
        st->fault_reason = (kind == jit::Exception::NoExecuteFault) ? "no-execute fault"
                         : (kind == jit::Exception::Breakpoint) ? "breakpoint"
                         : "undefined instruction";
        if (cpu) cpu->HaltExecution(HaltReason::UserDefined2);
    }

    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return ~0ull >> 1; }
};

void dump_regs(const Arm32State& st) {
    PN_INFO("[wp81] pc=%08x lr=%08x sp=%08x cpsr=%08x teb32=%08x",
            st.r[15], st.r[14], st.r[13], st.cpsr, st.tpidrurw);
    PN_INFO("[wp81] r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x",
            st.r[0], st.r[1], st.r[2], st.r[3], st.r[4], st.r[5], st.r[6], st.r[7]);
    PN_INFO("[wp81] r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x",
            st.r[8], st.r[9], st.r[10], st.r[11], st.r[12]);
}

thread_local jit::Jit* t_active_cpu = nullptr;
thread_local Memory32* t_active_mem = nullptr;
thread_local Cp15Wp81* t_active_cp15 = nullptr;

struct ActiveEngineGuard {
    jit::Jit* prev_cpu = nullptr;
    Memory32* prev_mem = nullptr;
    Cp15Wp81* prev_cp15 = nullptr;
    ActiveEngineGuard(jit::Jit* cpu, Memory32* mem, Cp15Wp81* cp15)
        : prev_cpu(t_active_cpu), prev_mem(t_active_mem), prev_cp15(t_active_cp15) {
        t_active_cpu = cpu;
        t_active_mem = mem;
        t_active_cp15 = cp15;
    }
    ~ActiveEngineGuard() {
        t_active_cpu = prev_cpu;
        t_active_mem = prev_mem;
        t_active_cp15 = prev_cp15;
    }
};

u32 ensure_cb_trampoline() {
    static std::mutex mu;
    static u32 tramp = 0;
    std::lock_guard<std::mutex> lk(mu);
    if (!tramp) {
        u32 base = 0;
        if (nt_success(alloc_guest32(base, 4096u, PAGE_EXECUTE_READWRITE))) {
            const u16 svc_fc = 0xDFFCu;  // Thumb-1: svc #0xFC
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(base)), &svc_fc, sizeof(svc_fc));
            tramp = base;
        }
    }
    return tramp;
}

}  // namespace

void invalidate_jit_cache() { g_jit_cache_gen.fetch_add(1, std::memory_order_release); }
u64 jit_cache_generation() { return g_jit_cache_gen.load(std::memory_order_acquire); }
void request_stop() { g_stop_requested.store(true, std::memory_order_relaxed); }
void clear_stop() { g_stop_requested.store(false, std::memory_order_relaxed); }
bool stop_requested() { return g_stop_requested.load(std::memory_order_relaxed); }

u32 call_arm32_callback(Arm32State& st, u32 fn_addr, u32 a0, u32 a1, u32 a2, u32 a3) {
    jit::Jit* cpu = t_active_cpu;
    Memory32* mem = t_active_mem;
    Cp15Wp81* cp15 = t_active_cp15;
    if (!cpu || !mem || !fn_addr) return 0u;
    const u32 tramp = ensure_cb_trampoline();
    if (!tramp) return 0u;

    const auto saved_regs = cpu->Regs();
    const auto saved_ext = cpu->ExtRegs();
    const u32 saved_cpsr = cpu->Cpsr();
    const u32 saved_fpscr = cpu->Fpscr();
    const Arm32State saved_st = st;
    const bool saved_faulted = mem->faulted;
    const bool saved_svc_pending = mem->svc_pending;
    const bool saved_udf_syscall = mem->udf_syscall;
    const u32 saved_svc_imm = mem->svc_imm;
    const u32 saved_tpidrurw = cp15 ? cp15->tpidrurw : st.tpidrurw;

    cpu->Regs()[0] = a0;
    cpu->Regs()[1] = a1;
    cpu->Regs()[2] = a2;
    cpu->Regs()[3] = a3;
    cpu->Regs()[13] = (saved_regs[13] - 16u) & ~7u;
    cpu->Regs()[14] = tramp | 1u;
    cpu->Regs()[15] = fn_addr & ~1u;
    cpu->SetCpsr((saved_cpsr & 0xFE0FFC20u) | ((fn_addr & 1u) ? 0x30u : 0x10u));
    cpu->ClearExclusiveState();
    mem->faulted = false;

    u32 ret = 0u;
    u64 local_cache_gen = g_jit_cache_gen.load(std::memory_order_acquire);
    while (!st.terminated && !mem->faulted && !stop_requested()) {
        const u64 cur_gen = g_jit_cache_gen.load(std::memory_order_acquire);
        if (cur_gen != local_cache_gen) {
            cpu->ClearCache();
            local_cache_gen = cur_gen;
        }
        mem->svc_pending = false;
        mem->udf_syscall = false;
        set_last_guest_pc(cpu->Regs()[15]);
        HaltReason hr = cpu->Run();
        cpu->ClearHalt(hr);

        for (int i = 0; i < 16; ++i) st.r[i] = cpu->Regs()[i];
        set_last_guest_pc(st.r[15]);
        st.cpsr = cpu->Cpsr();
        st.fpscr = cpu->Fpscr();
        if (cp15) st.tpidrurw = cp15->tpidrurw;

        if (mem->faulted) {
            PN_INFO("[wp81-cb] fault in callback fn=0x%08x: %s at addr=%08x pc=%08x",
                    fn_addr, st.fault_reason.c_str(), st.fault_addr, st.fault_pc);
            break;
        }
        if (mem->svc_pending) {
            if (mem->svc_imm == 0xFCu) {
                ret = cpu->Regs()[0];
                break;
            }
            if (mem->udf_syscall) cpu->Regs()[15] = st.r[15] + 2;
            st.lr_at_syscall = st.r[14];
            if (mem->svc_imm == 1 || mem->udf_syscall) {
                const u32 ssn = st.r[12];
                const u32 result = dispatch_syscall32(ssn, st.r, st.r[13], st);
                if (st.context_replaced) {
                    st.context_replaced = false;
                    for (int i = 0; i < 15; ++i) cpu->Regs()[i] = st.r[i];
                    cpu->Regs()[15] = st.r[15] & ~1u;
                    cpu->SetCpsr((st.cpsr & 0xFE0FFC20u) | ((st.r[15] & 1u) ? 0x30u : 0x10u));
                } else {
                    st.r[0] = result;
                    cpu->Regs()[0] = result;
                }
            } else {
                const u32 result = dispatch_syscall32(mem->svc_imm, st.r, st.r[13], st);
                st.r[0] = result;
                cpu->Regs()[0] = result;
            }
        }
    }

    const bool cb_terminated = st.terminated;
    const bool cb_proc_terminated = st.process_terminated;
    const u32 cb_exit_status = st.exit_status;
    const u64 cb_syscalls = st.syscalls;

    cpu->Regs() = saved_regs;
    cpu->ExtRegs() = saved_ext;
    cpu->SetCpsr(saved_cpsr);
    cpu->SetFpscr(saved_fpscr);
    cpu->ClearExclusiveState();
    if (cp15) cp15->tpidrurw = saved_tpidrurw;

    st = saved_st;
    st.syscalls = cb_syscalls;
    if (cb_terminated) {
        st.terminated = true;
        st.process_terminated = cb_proc_terminated;
        st.exit_status = cb_exit_status;
    }
    mem->faulted = cb_terminated ? mem->faulted : saved_faulted;
    mem->svc_pending = saved_svc_pending;
    mem->udf_syscall = saved_udf_syscall;
    mem->svc_imm = saved_svc_imm;
    return ret;
}

int run_arm32_loop(Arm32State& st, u64 max_syscalls) {
    Memory32 mem{};
    mem.st = &st;
    auto cp15 = std::make_shared<Cp15Wp81>();
    cp15->tpidrurw = st.tpidrurw;
    cp15->tpidruro = st.tpidruro;

    jit::UserConfig cfg{};
    cfg.callbacks = &mem;
    cfg.coprocessors[15] = cp15;
    cfg.global_monitor = &g_exclusive_monitor;
    cfg.processor_id = g_next_cpu_id.fetch_add(1, std::memory_order_relaxed) % 64u;
    cfg.arch_version = jit::ArchVersion::v8;
    cfg.define_unpredictable_behaviour = true;
    cfg.always_little_endian = true;
    cfg.enable_cycle_counting = false;
    cfg.code_cache_size = kWp81CodeCache;
    cfg.fastmem_pointer = std::nullopt;  // Use explicit Memory32 callbacks with safe bounds checking.
    cfg.check_halt_on_memory_access = true;
    cfg.inline_windows_cp15 = false;
    const u64 has = getauxval(AT_HWCAP);
    cfg.host = {
        !!(has & HWCAP_CRC32),
        !!(has & HWCAP_AES),
        !!(has & HWCAP_PMULL),
        !!(has & HWCAP_SHA1),
        !!(has & HWCAP_SHA2),
    };

    jit::Jit cpu(cfg);
    mem.cpu = &cpu;
    ActiveEngineGuard guard(&cpu, &mem, cp15.get());
    for (int i = 0; i < 15; ++i) cpu.Regs()[i] = st.r[i];
    cpu.Regs()[15] = st.r[15] & ~1u;
    cpu.SetCpsr((st.cpsr & 0xFE0FFC20u) | 0x30u);  // USR + Thumb
    cpu.SetFpscr(st.fpscr);
    cpu.ClearExclusiveState();

    u64 local_cache_gen = g_jit_cache_gen.load(std::memory_order_acquire);
    while (!st.terminated && !mem.faulted && !stop_requested()) {
        const u64 cur_gen = g_jit_cache_gen.load(std::memory_order_acquire);
        if (cur_gen != local_cache_gen) {
            cpu.ClearCache();
            local_cache_gen = cur_gen;
        }
        mem.svc_pending = false;
        mem.udf_syscall = false;
        set_last_guest_pc(cpu.Regs()[15]);
        HaltReason hr = cpu.Run();
        cpu.ClearHalt(hr);

        for (int i = 0; i < 16; ++i) st.r[i] = cpu.Regs()[i];
        set_last_guest_pc(st.r[15]);
        st.cpsr = cpu.Cpsr();
        st.fpscr = cpu.Fpscr();
        st.tpidrurw = cp15->tpidrurw;

        if (mem.faulted) {
            PN_INFO("[wp81] fault: %s at addr=%08x pc=%08x", st.fault_reason.c_str(), st.fault_addr, st.fault_pc);
            dump_regs(st);
            return 1;
        }
        if (mem.svc_pending) {
            if (mem.udf_syscall) cpu.Regs()[15] = st.r[15] + 2;
            st.lr_at_syscall = st.r[14];
            if (mem.svc_imm == 1 || mem.udf_syscall) {
                const u32 ssn = st.r[12];
                const u32 result = dispatch_syscall32(ssn, st.r, st.r[13], st);
                if (st.context_replaced) {
                    st.context_replaced = false;
                    for (int i = 0; i < 15; ++i) cpu.Regs()[i] = st.r[i];
                    cpu.Regs()[15] = st.r[15] & ~1u;
                    cpu.SetCpsr((st.cpsr & 0xFE0FFC20u) | ((st.r[15] & 1u) ? 0x30u : 0x10u));
                } else {
                    st.r[0] = result;
                    cpu.Regs()[0] = result;
                }
                if (max_syscalls > 0 && st.syscalls >= max_syscalls) {
                    PN_INFO("[wp81] reached max_syscalls=%llu", static_cast<unsigned long long>(max_syscalls));
                    return 2;
                }
            } else if (mem.svc_imm == 0xFE) {
                PN_INFO("[wp81] debug breakpoint SVC #0xFE at pc=%08x", st.r[15]);
                dump_regs(st);
                return 3;
            } else if (mem.svc_imm == 0xFF) {
                PN_INFO("[wp81] fastfail SVC #0xFF code=%u at pc=%08x", st.r[0], st.r[15]);
                dump_regs(st);
                return 4;
            } else {
                const u32 result = dispatch_syscall32(mem.svc_imm, st.r, st.r[13], st);
                st.r[0] = result;
                cpu.Regs()[0] = result;
            }
        }
    }

    return st.terminated ? 0 : 1;
}

}  // namespace pn::wp81
