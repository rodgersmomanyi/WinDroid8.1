// WP8.1 ARM32 NT 6.3 entry points: --wp81-selftest, --wp81-probe, and --wp81-boot.
#include "wp81.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../fs.hpp"
#include "../log.hpp"
#include "../vm.hpp"

namespace pn::wp81 {

namespace {

// Small helper to emit verified Thumb-2 instructions into a guest executable page.
struct Thumb2Emitter {
    std::vector<u16> code;
    std::vector<u32> literals;
    std::vector<std::pair<size_t, size_t>> lit_fixups;  // (code_index, literal_index)

    void h16(u16 v) { code.push_back(v); }
    void h32(u16 hi, u16 lo) {
        code.push_back(hi);
        code.push_back(lo);
    }
    void mov_r12_imm(u8 imm) { h32(0xF04Fu, static_cast<u16>(0x0C00u | imm)); }
    void movs_imm(u8 rd, u8 imm) { h16(static_cast<u16>(0x2000u | (rd << 8) | imm)); }
    void svc1() { h16(0xDF01u); }
    void mrc_tpidrurw_r4() { h32(0xEE1Du, 0x4F50u); }  // MRC p15, 0, r4, c13, c0, 2
    void ldr_rd_r0_off(u8 rd, u8 word_off) { h16(static_cast<u16>(0x6800u | (word_off << 6) | rd)); }
    void ldr_literal(u8 rd, u32 val) {
        const size_t lit_idx = literals.size();
        literals.push_back(val);
        lit_fixups.push_back({code.size(), lit_idx});
        h16(static_cast<u16>(0x4800u | (rd << 8)));
    }
    void pad_align4() {
        if ((code.size() & 1) != 0) h16(0xBF00u);  // NOP
    }
    std::vector<u8> finalize(u32 base_addr) {
        pad_align4();
        const size_t lit_start_bytes = code.size() * 2;
        for (const auto& [ci, li] : lit_fixups) {
            const u32 pc_aligned = (base_addr + static_cast<u32>(ci * 2) + 4u) & ~3u;
            const u32 target = base_addr + static_cast<u32>(lit_start_bytes + li * 4);
            const u32 imm8 = (target - pc_aligned) >> 2;
            code[ci] = static_cast<u16>((code[ci] & 0xFF00u) | (imm8 & 0xFFu));
        }
        std::vector<u8> out(lit_start_bytes + literals.size() * 4, 0);
        std::memcpy(out.data(), code.data(), lit_start_bytes);
        if (!literals.empty()) {
            std::memcpy(out.data() + lit_start_bytes, literals.data(), literals.size() * 4);
        }
        return out;
    }
};

}  // namespace

int run_selftest() {
    set_active(true);
    AddressSpace::get().init();

    // Register synthetic NT 6.3 SSNs for the self-test.
    constexpr u32 kSsnQpc = 0x31;
    constexpr u32 kSsnAlloc = 0x18;
    constexpr u32 kSsnTerm = 0x2C;
    bind_manual_syscall32(kSsnQpc, "NtQueryPerformanceCounter");
    bind_manual_syscall32(kSsnAlloc, "NtAllocateVirtualMemory");
    bind_manual_syscall32(kSsnTerm, "NtTerminateProcess");

    NTSTATUS s = setup_wp81_kusd(kDefaultBuild);
    if (!nt_success(s)) {
        std::printf("{\"status\":\"fail\",\"stage\":\"kusd\",\"ntstatus\":\"0x%08x\"}\n", s);
        return 1;
    }

    ImageInfo dummy_img{};
    dummy_img.subsystem = 2;
    dummy_img.subsystem_major = 6;
    dummy_img.subsystem_minor = 3;
    u32 peb32 = 0, teb32 = 0, stack_top = 0;
    s = setup_peb_teb_32(0x00400000u, dummy_img, kDefaultBuild,
                         u"\\??\\C:\\Windows\\System32\\selftest.exe",
                         u"selftest.exe",
                         peb32, teb32, stack_top);
    if (!nt_success(s)) {
        std::printf("{\"status\":\"fail\",\"stage\":\"peb_teb\",\"ntstatus\":\"0x%08x\"}\n", s);
        return 1;
    }

    u32 code_base = 0;
    s = alloc_guest32(code_base, 0x2000, PAGE_EXECUTE_READWRITE);
    if (!nt_success(s)) {
        std::printf("{\"status\":\"fail\",\"stage\":\"code_alloc\",\"ntstatus\":\"0x%08x\"}\n", s);
        return 1;
    }
    const u32 data_base = code_base + 0x1000;
    const u32 qpc_out = data_base + 0x00;
    const u32 qpc_freq = data_base + 0x08;
    const u32 alloc_base_ptr = data_base + 0x10;
    const u32 alloc_size_ptr = data_base + 0x14;
    const u32 zero_ptr = data_base + 0x18;
    *reinterpret_cast<u32*>(static_cast<uintptr_t>(alloc_base_ptr)) = 0;
    *reinterpret_cast<u32*>(static_cast<uintptr_t>(alloc_size_ptr)) = 0x4000;
    *reinterpret_cast<u32*>(static_cast<uintptr_t>(zero_ptr)) = 0;

    // Emit Thumb-2 self-test program:
    //   1. MRC TPIDRURW -> r4 (verifies TEB32 coprocessor register)
    //   2. LDR r5 = KUSD.NtMajorVersion (6), LDR r6 = KUSD.NtMinorVersion (3)
    //   3. NtQueryPerformanceCounter(&qpc_out, &qpc_freq) -> r7 = status
    //   4. NtAllocateVirtualMemory(-1, &alloc_base, 0, &alloc_size, MEM_RESERVE|MEM_COMMIT, PAGE_READWRITE) -> r8 = status
    //   5. NtTerminateProcess(-1, 0)
    Thumb2Emitter em;
    em.mrc_tpidrurw_r4();
    em.ldr_literal(0, kKusdAddress + 0x26C);
    em.ldr_rd_r0_off(5, 0);  // r5 = 6
    em.ldr_rd_r0_off(6, 1);  // r6 = 3
    em.ldr_literal(0, qpc_out);
    em.ldr_literal(1, qpc_freq);
    em.mov_r12_imm(kSsnQpc);
    em.svc1();
    // Save QPC status in r7: MOV r7, r0 (0x4607)
    em.h16(0x4607u);
    // Prepare stack args for NtAllocateVirtualMemory: [sp+0]=0x3000 (MEM_RESERVE|MEM_COMMIT), [sp+4]=0x04 (PAGE_READWRITE)
    em.ldr_literal(0, 0x3000u);
    em.movs_imm(1, 0x04);
    em.h16(0xB403u);  // PUSH {r0, r1} -> [sp]=r0=0x3000, [sp+4]=r1=0x04
    em.ldr_literal(0, 0xFFFFFFFFu);
    em.ldr_literal(1, alloc_base_ptr);
    em.movs_imm(2, 0);
    em.ldr_literal(3, alloc_size_ptr);
    em.mov_r12_imm(kSsnAlloc);
    em.svc1();
    // Save alloc status in r8: MOV r8, r0 (0x4680)
    em.h16(0x4680u);
    // NtTerminateProcess(-1, 0)
    em.ldr_literal(0, 0xFFFFFFFFu);
    em.movs_imm(1, 0);
    em.mov_r12_imm(kSsnTerm);
    em.svc1();
    em.h16(0xE7FEu);  // B .

    const auto bytes = em.finalize(code_base);
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(code_base)), bytes.data(), bytes.size());

    Arm32State st{};
    st.r[13] = stack_top;
    st.r[15] = code_base | 1u;  // Thumb
    st.tpidrurw = teb32;
    st.peb32 = peb32;
    st.teb32 = teb32;

    const int rc = run_arm32_loop(st, 16);
    u64 qpc_val = 0, freq_val = 0;
    std::memcpy(&qpc_val, reinterpret_cast<const void*>(static_cast<uintptr_t>(qpc_out)), 8);
    std::memcpy(&freq_val, reinterpret_cast<const void*>(static_cast<uintptr_t>(qpc_freq)), 8);
    const u32 got_alloc = *reinterpret_cast<u32*>(static_cast<uintptr_t>(alloc_base_ptr));

    const bool teb_ok = (st.r[4] == teb32);
    const bool kusd_ok = (st.r[5] == kNtMajorWp81 && st.r[6] == kNtMinorWp81);
    const bool qpc_ok = (st.r[7] == 0 && qpc_val > 0 && freq_val == 10'000'000ull);
    const bool alloc_ok = (st.r[8] == 0 && got_alloc >= 0x10000u && got_alloc < kWp81MaxUserAddress);
    const bool exit_ok = (rc == 0 && st.terminated && st.exit_status == 0);
    const bool pass = teb_ok && kusd_ok && qpc_ok && alloc_ok && exit_ok;

    std::printf(
        "{\"status\":\"%s\",\"arch\":\"ARMNT-Thumb2\",\"nt_version\":\"%u.%u.%u\","
        "\"teb32\":\"0x%08x\",\"teb_ok\":%s,\"kusd_ok\":%s,"
        "\"qpc_value\":%llu,\"qpc_ok\":%s,\"alloc_base\":\"0x%08x\",\"alloc_ok\":%s,"
        "\"syscalls\":%llu,\"exit_status\":%u,\"faults\":%llu}\n",
        pass ? "pass" : "fail",
        kNtMajorWp81, kNtMinorWp81, kDefaultBuild,
        teb32, teb_ok ? "true" : "false", kusd_ok ? "true" : "false",
        static_cast<unsigned long long>(qpc_val), qpc_ok ? "true" : "false",
        got_alloc, alloc_ok ? "true" : "false",
        static_cast<unsigned long long>(st.syscalls),
        st.exit_status,
        static_cast<unsigned long long>(st.faults));
    return pass ? 0 : 1;
}

int probe_pe(const std::string& root_dir, const std::string& pe_path, const std::vector<std::string>& args) {
    set_active(true);
    AddressSpace::get().init();
    RootInfo info = detect_root(root_dir);
    const u32 build = info.build ? info.build : kDefaultBuild;
    setup_wp81_kusd(build);

    if (!info.ntdll_path.empty()) {
        u32 ntdll_base = 0;
        ImageInfo ntdll_img{};
        if (nt_success(map_pe32_armnt(info.ntdll_path, ntdll_base, ntdll_img))) {
            bind_syscalls_arm32(ntdll_base, "ntdll.dll");
        }
    }

    u32 exe_base = 0;
    ImageInfo exe_img{};
    NTSTATUS s = map_pe32_armnt(pe_path, exe_base, exe_img);
    if (!nt_success(s)) {
        PN_INFO("[wp81] probe failed to map %s: 0x%08x", pe_path.c_str(), s);
        return 1;
    }

    std::u16string img_w = widen(pe_path);
    std::u16string cmd_w = img_w;
    for (const auto& a : args) {
        cmd_w += u" ";
        cmd_w += widen(a);
    }

    u32 peb32 = 0, teb32 = 0, stack_top = 0;
    s = setup_peb_teb_32(exe_base, exe_img, build, img_w, cmd_w, peb32, teb32, stack_top);
    if (!nt_success(s)) {
        PN_INFO("[wp81] failed to initialize PEB32/TEB32: 0x%08x", s);
        return 1;
    }

    Arm32State st{};
    st.r[0] = peb32;
    st.r[13] = stack_top;
    st.r[15] = (exe_base + exe_img.entry_rva) | 1u;
    st.tpidrurw = teb32;
    st.peb32 = peb32;
    st.teb32 = teb32;

    PN_INFO("[wp81] probing %s entry=0x%08x (NT %u.%u.%u)", pe_path.c_str(), st.r[15], kNtMajorWp81, kNtMinorWp81, build);
    const int rc = run_arm32_loop(st, 5000);
    dump_syscall32_summary();
    return rc;
}

[[noreturn]] void boot_wp81(const std::string& root_dir, const BootSpec& /*spec*/) {
    set_active(true);
    AddressSpace::get().init();
    RootInfo info = detect_root(root_dir);
    PN_INFO("[wp81] Windows Phone 8.1 ARM32 NT 6.3 boot: root=%s machine=0x%04x os=%u.%u build=%u",
            root_dir.c_str(), info.machine, info.os_major, info.os_minor, info.build);
    if (!info.is_wp81) {
        PN_INFO("[wp81] ERROR: root does not contain a WP8.1 ARM32 (NT 6.3, 0x01C4) ntdll.dll.");
        PN_INFO("[wp81] Import a Lumia WP8.1 .ffu via WinDroid8.1 Kernel Console -> Extract MainOS.");
        _exit(10);
    }

    const std::string smss_candidates[] = {
        root_dir + "/Windows/System32/smss.exe",
        root_dir + "/windows/system32/smss.exe",
    };
    std::string smss_path;
    for (const auto& c : smss_candidates) {
        if (::access(c.c_str(), R_OK) == 0) {
            smss_path = c;
            break;
        }
    }
    if (smss_path.empty()) {
        PN_INFO("[wp81] ERROR: smss.exe not found under %s/Windows/System32/", root_dir.c_str());
        _exit(11);
    }

    const int rc = probe_pe(root_dir, smss_path, {});
    _exit(rc);
}

}  // namespace pn::wp81
