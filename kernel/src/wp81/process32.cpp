// WP8.1 ARM32 (NT 6.3, IMAGE_FILE_MACHINE_ARMNT) PE32 loader, relocations, KUSD, and PEB32/TEB32 setup.
#include "wp81.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <linux/memfd.h>
#include <sys/mman.h>
#include <sys/syscall.h>

#include "../boot.hpp"
#include "../fs.hpp"
#include "../image.hpp"
#include "../ke.hpp"
#include "../log.hpp"
#include "../object.hpp"
#include "../thread.hpp"
#include "../vm.hpp"

namespace pn::wp81 {

namespace {

u32 round_up(u32 v, u32 align) { return (v + align - 1) & ~(align - 1); }

bool pread_all(int fd, void* dst, size_t len, off_t off) {
    auto* p = static_cast<u8*>(dst);
    while (len > 0) {
        ssize_t n = ::pread(fd, p, len, off);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
        off += n;
    }
    return true;
}

// Applies IMAGE_REL_BASED_HIGHLOW (3) and IMAGE_REL_BASED_THUMB_MOV32 (7) relocations.
void apply_relocations_arm32(u8* base, u32 size_of_image, u32 reloc_rva, u32 reloc_size, i32 delta) {
    if (!delta || !reloc_rva || !reloc_size) return;
    if (static_cast<u64>(reloc_rva) + reloc_size > size_of_image) return;
    u32 off = 0;
    while (off + 8 <= reloc_size) {
        u32 page_rva = 0, block_size = 0;
        std::memcpy(&page_rva, base + reloc_rva + off, 4);
        std::memcpy(&block_size, base + reloc_rva + off + 4, 4);
        if (block_size < 8 || off + block_size > reloc_size) break;
        const u32 count = (block_size - 8) / 2;
        for (u32 i = 0; i < count; ++i) {
            u16 entry = 0;
            std::memcpy(&entry, base + reloc_rva + off + 8 + i * 2, 2);
            const u16 type = entry >> 12;
            const u32 target_rva = page_rva + (entry & 0x0FFFu);
            if (type == 0) continue;  // ABSOLUTE
            if (type == 3 && target_rva + 4 <= size_of_image) {  // HIGHLOW
                u32 val = 0;
                std::memcpy(&val, base + target_rva, 4);
                val = static_cast<u32>(static_cast<i64>(val) + delta);
                std::memcpy(base + target_rva, &val, 4);
            } else if (type == 7 && target_rva + 8 <= size_of_image) {  // THUMB_MOV32 (MOVW + MOVT pair)
                u16 h0 = 0, h1 = 0, h2 = 0, h3 = 0;
                std::memcpy(&h0, base + target_rva + 0, 2);
                std::memcpy(&h1, base + target_rva + 2, 2);
                std::memcpy(&h2, base + target_rva + 4, 2);
                std::memcpy(&h3, base + target_rva + 6, 2);
                auto dec = [](u16 a, u16 b) -> u32 {
                    return ((u32(a & 0xFu)) << 12) | ((u32(a >> 10) & 1u) << 11) | ((u32(b >> 12) & 7u) << 8) | (b & 0xFFu);
                };
                auto enc = [](u16& a, u16& b, u32 imm) {
                    a = static_cast<u16>((a & 0xFBF0u) | ((imm >> 12) & 0xFu) | (((imm >> 11) & 1u) << 10));
                    b = static_cast<u16>((b & 0x8F00u) | (((imm >> 8) & 7u) << 12) | (imm & 0xFFu));
                };
                const u32 lo = dec(h0, h1);
                const u32 hi = dec(h2, h3);
                const u32 full = static_cast<u32>(static_cast<i64>((hi << 16) | lo) + delta);
                enc(h0, h1, full & 0xFFFFu);
                enc(h2, h3, (full >> 16) & 0xFFFFu);
                std::memcpy(base + target_rva + 0, &h0, 2);
                std::memcpy(base + target_rva + 2, &h1, 2);
                std::memcpy(base + target_rva + 4, &h2, 2);
                std::memcpy(base + target_rva + 6, &h3, 2);
            }
        }
        off += block_size;
    }
}

u32 write_ustring32(u32 buf_addr, u32 str_addr, const std::u16string& s) {
    UnicodeString32 us{};
    us.Length = static_cast<u16>(s.size() * 2);
    us.MaximumLength = static_cast<u16>((s.size() + 1) * 2);
    us.Buffer = str_addr;
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(buf_addr)), &us, sizeof(us));
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(str_addr)), s.data(), s.size() * 2);
    u16 nul = 0;
    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(str_addr + static_cast<u32>(s.size() * 2))), &nul, 2);
    return us.MaximumLength;
}

std::string find_child_icase(const std::string& dir, const char* name) {
    DIR* d = ::opendir(dir.c_str());
    if (!d) return {};
    std::string found;
    while (dirent* ent = ::readdir(d)) {
        if (::strcasecmp(ent->d_name, name) == 0) {
            found = dir + "/" + ent->d_name;
            break;
        }
    }
    ::closedir(d);
    return found;
}

}  // namespace

std::string find_sys32_file_icase(const std::string& root_dir, const char* filename) {
    const std::string win_dir = find_child_icase(root_dir, "Windows");
    if (win_dir.empty()) return {};
    const std::string sys32_dir = find_child_icase(win_dir, "System32");
    if (sys32_dir.empty()) return {};
    return find_child_icase(sys32_dir, filename);
}

RootInfo detect_root(const std::string& root_dir) {
    RootInfo info{};
    info.ntdll_path = find_sys32_file_icase(root_dir, "ntdll.dll");
    if (info.ntdll_path.empty()) return info;
    int fd = ::open(info.ntdll_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return info;

    ImageInfo img{};
    NTSTATUS s = read_image_info(fd, img);
    ::close(fd);
    if (!nt_success(s)) return info;

    info.machine = img.machine;
    info.os_major = img.os_major;
    info.os_minor = img.os_minor;
    info.build = pe_build_number(info.ntdll_path);
    if (img.machine == IMAGE_FILE_MACHINE_ARMNT && img.os_major == 6 && img.os_minor == 3) {
        info.is_wp81 = true;
    } else if (img.machine == IMAGE_FILE_MACHINE_ARMNT && info.build >= 9600 && info.build < 10240) {
        info.is_wp81 = true;
    }
    return info;
}

NTSTATUS alloc_guest32(u32& base, u32 size, u32 prot) {
    u64 b = base;
    u64 sz = round_up(size, 4096u);
    VmPlacement where{};
    where.highest = kWp81MaxUserAddress - 1;
    NTSTATUS s = AddressSpace::get().allocate(b, sz, MEM_RESERVE | MEM_COMMIT, prot, where);
    if (nt_success(s)) base = static_cast<u32>(b);
    return s;
}

static void put_ksystem_time32(u8* at, u64 v) {
    // Readers retry until High1Time == High2Time.
    auto* p = reinterpret_cast<volatile u32*>(at);
    p[2] = static_cast<u32>(v >> 32);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    p[0] = static_cast<u32>(v);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    p[1] = static_cast<u32>(v >> 32);
}

static void update_wp81_kusd_clocks(u8* kusd) {
    const u64 it = interrupt_time_100ns();
    const u64 st = system_time_100ns();
    const u64 ticks = it / 156250ull;
    put_ksystem_time32(kusd + 0x008, it);     // InterruptTime
    put_ksystem_time32(kusd + 0x014, st);     // SystemTime
    put_ksystem_time32(kusd + 0x320, ticks);  // TickCount (KSYSTEM_TIME)
    *reinterpret_cast<volatile u32*>(kusd + 0x000) = static_cast<u32>(ticks);  // TickCountLowDeprecated
}

NTSTATUS setup_wp81_kusd(u32 build) {
    u64 base = kKusdAddress;
    u64 sz = 4096;
    VmPlacement where{};
    where.highest = kWp81MaxUserAddress - 1;
    MemInfo mi{};
    if (!AddressSpace::get().query(kKusdAddress, mi) || mi.State != MEM_COMMIT) {
        NTSTATUS s = AddressSpace::get().allocate(base, sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, where);
        if (!nt_success(s)) return s;
    }
    auto* kusd = reinterpret_cast<u8*>(static_cast<uintptr_t>(kKusdAddress));
    std::memset(kusd, 0, 4096);

    auto put32 = [&](u32 off, u32 v) { std::memcpy(kusd + off, &v, 4); };
    auto put16 = [&](u32 off, u16 v) { std::memcpy(kusd + off, &v, 2); };
    auto put64 = [&](u32 off, u64 v) { std::memcpy(kusd + off, &v, 8); };

    put32(0x004, 0x0FA00000u);  // TickCountMultiplier (15.625ms)
    update_wp81_kusd_clocks(kusd);
    put16(0x02C, IMAGE_FILE_MACHINE_ARMNT);  // ImageNumberLow
    put16(0x02E, IMAGE_FILE_MACHINE_ARMNT);  // ImageNumberHigh
    const std::u16string root = u"C:\\Windows";
    std::memcpy(kusd + 0x030, root.data(), root.size() * 2);
    put32(0x260, build ? build : kDefaultBuild);  // NtBuildNumber
    put32(0x264, 1u);   // NtProductWinNt
    kusd[0x268] = 1u;   // ProductTypeIsValid
    put16(0x26A, 5u);   // PROCESSOR_ARCHITECTURE_ARM
    put32(0x26C, kNtMajorWp81);  // NtMajorVersion = 6
    put32(0x270, kNtMinorWp81);  // NtMinorVersion = 3
    // ProcessorFeatures: floating point, ARM vFP32, NEON, ARMv7 divide
    kusd[0x274 + 18] = 1;  // PF_ARM_VFP_32_REGISTERS_AVAILABLE
    kusd[0x274 + 19] = 1;  // PF_ARM_NEON_INSTRUCTIONS_AVAILABLE
    kusd[0x274 + 24] = 1;  // PF_ARM_DIVIDE_INSTRUCTION_AVAILABLE
    put32(0x2D0, 0x10010u);  // SuiteMask: Terminal Server (0x10) | PhoneNT (0x10000)
    put32(0x2D8, 1u);        // ActiveConsoleId
    put32(0x2E8, 512u * 1024u);  // NumberOfPhysicalPages (2 GB)
    put64(0x300, 10'000'000ull); // QpcFrequency (10 MHz)
    put32(0x3C0, 1u);        // ActiveProcessorCount
    put32(0x3C4, 1u);        // ActiveGroupCount

    // Keep InterruptTime, SystemTime, and TickCount advancing in real time (fork-safe:
    // called after spawn_init forks the zygote in boot_wp81).
    static std::atomic<bool> s_kusd_clock_started{false};
    if (!s_kusd_clock_started.exchange(true)) {
        std::thread([]() {
            auto* k = reinterpret_cast<u8*>(static_cast<uintptr_t>(kKusdAddress));
            for (;;) {
                ::usleep(15625);
                update_wp81_kusd_clocks(k);
            }
        }).detach();
    }
    return st::SUCCESS;
}

NTSTATUS map_pe32_armnt(const std::string& host_path, u32& base_out, ImageInfo& info_out) {
    int fd = ::open(host_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return st::NO_SUCH_FILE;

    NTSTATUS s = read_image_info(fd, info_out);
    if (!nt_success(s)) {
        ::close(fd);
        return s;
    }
    if (info_out.machine != IMAGE_FILE_MACHINE_ARMNT) {
        ::close(fd);
        PN_INFO("[wp81] %s is not ARMNT (machine=0x%04x)", host_path.c_str(), info_out.machine);
        return st::INVALID_IMAGE_FORMAT;
    }

    const u32 img_size = round_up(info_out.size_of_image, 4096u);
    auto sec = std::make_shared<Section>();
    sec->image = true;
    sec->size = img_size;
    sec->prot = PAGE_EXECUTE_READWRITE;
    sec->img = info_out;
    sec->host_path = host_path;
    const std::u16string dos = host_to_dos(host_path);
    sec->nt_path = dos.empty() ? widen(host_path) : dos_to_nt(dos);

    u64 at = static_cast<u32>(info_out.image_base);
    if (at < 0x10000 || at + img_size > kWp81MaxUserAddress) at = 0;

    s = AddressSpace::get().map_view(at, img_size, MEM_IMAGE, PAGE_EXECUTE_READWRITE, -1, 0, false, sec, 0x7FFFFFFFull);
    if (!nt_success(s) && at != 0) {
        at = 0;
        s = AddressSpace::get().map_view(at, img_size, MEM_IMAGE, PAGE_EXECUTE_READWRITE, -1, 0, false, sec, 0x7FFFFFFFull);
    }
    if (!nt_success(s)) {
        ::close(fd);
        return s;
    }
    const u32 base = static_cast<u32>(at);

    auto* dst = reinterpret_cast<u8*>(static_cast<uintptr_t>(base));
    std::memset(dst, 0, img_size);
    if (!pread_all(fd, dst, std::min<u32>(info_out.size_of_headers, img_size), 0)) {
        ::close(fd);
        return st::IO_DEVICE_ERROR;
    }
    for (const auto& sec : info_out.sections) {
        if (!sec.raw_size || sec.va >= img_size) continue;
        const u32 to_read = std::min<u32>(sec.raw_size, img_size - sec.va);
        if (!pread_all(fd, dst + sec.va, to_read, sec.raw_off)) {
            ::close(fd);
            return st::IO_DEVICE_ERROR;
        }
    }
    ::close(fd);

    const i32 delta = static_cast<i32>(base) - static_cast<i32>(info_out.image_base);
    if (delta != 0) {
        apply_relocations_arm32(dst, img_size, info_out.reloc_rva, info_out.reloc_size, delta);
        // Update OptionalHeader.ImageBase in the mapped PE32 header so ntdll!LdrpInitializeProcess
        // does not relocate the image a second time!
        u32 pe_off = 0;
        std::memcpy(&pe_off, dst + 0x3C, 4);
        if (pe_off + 24 + 0x20 <= img_size) {
            std::memcpy(dst + pe_off + 24 + 0x1C, &base, 4);
        }
    }

    base_out = base;
    PN_INFO("[wp81] mapped ARMNT PE32 %s at 0x%08x (size=0x%x, entry=0x%08x, delta=%+d)",
            host_path.c_str(), base, img_size, base + info_out.entry_rva, delta);
    return st::SUCCESS;
}

static std::string g_wp81_root;

const std::string& wp81_root_dir() { return g_wp81_root; }
void set_wp81_root_dir(const std::string& root_dir) { g_wp81_root = root_dir; }

u32 load_file_guest32_ro(const std::string& path, u32* size_out) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat sb{};
    if (::fstat(fd, &sb) != 0 || sb.st_size <= 0) {
        ::close(fd);
        return 0;
    }
    u32 base = 0;
    const u32 sz = round_up(static_cast<u32>(sb.st_size), 4096u);
    if (!nt_success(alloc_guest32(base, sz, PAGE_READWRITE))) {
        ::close(fd);
        return 0;
    }
    pread_all(fd, reinterpret_cast<void*>(static_cast<uintptr_t>(base)), static_cast<size_t>(sb.st_size), 0);
    ::close(fd);
    u64 b = base, s = sz;
    u32 old = 0;
    AddressSpace::get().protect(b, s, PAGE_READONLY, old);
    if (size_out) *size_out = static_cast<u32>(sb.st_size);
    return base;
}

std::string find_sys32_file(const std::string& root_dir, const char* name) {
    return find_sys32_file_icase(root_dir, name);
}

namespace {

constexpr u32 kCsrSharedSize32 = 0x10000u;
constexpr u32 kCsrServerBase32 = 0x7E000000u;

std::atomic<bool> g_csr_api_standin{false};
std::atomic<u32> g_csr_server_base{0};
std::atomic<u32> g_csr_static_data{0};
std::shared_ptr<Section> g_csr_section;
std::once_flag g_csr_once;

}  // namespace

bool wp81_has_api_port_standin() { return g_csr_api_standin.load(std::memory_order_relaxed); }
u32 wp81_csr_server_base() { return g_csr_server_base.load(std::memory_order_relaxed); }
u32 wp81_csr_static_data() { return g_csr_static_data.load(std::memory_order_relaxed); }

void init_wp81_csr(u32 build, bool with_api_port_standin) {
    if (with_api_port_standin) g_csr_api_standin.store(true, std::memory_order_relaxed);
    std::call_once(g_csr_once, [build] {
        auto sec = std::make_shared<Section>();
        sec->size = kCsrSharedSize32;
        sec->prot = PAGE_READWRITE;
        sec->attrs = 0x08000000u;  // SEC_COMMIT
        sec->fd = static_cast<int>(::syscall(SYS_memfd_create, "wp81-csr-shared", MFD_CLOEXEC));
        if (sec->fd < 0 || ::ftruncate(sec->fd, static_cast<off_t>(kCsrSharedSize32)) != 0) {
            PN_INFO("[wp81-csr] failed to allocate SharedSection memfd");
            return;
        }
        void* mapped = ::mmap(nullptr, kCsrSharedSize32, PROT_READ | PROT_WRITE, MAP_SHARED, sec->fd, 0);
        if (mapped == MAP_FAILED) {
            PN_INFO("[wp81-csr] failed to mmap SharedSection");
            return;
        }
        auto* host = static_cast<u8*>(mapped);
        std::memset(host, 0, kCsrSharedSize32);

        u32 used = 0;
        auto alloc = [&](u32 n, u32 align = 8u) -> u32 {
            used = round_up(used, align);
            const u32 at = used;
            used += n;
            return at;
        };
        auto ustr32 = [&](u32 off, const std::u16string& s) {
            const u32 bytes = static_cast<u32>(s.size() * 2);
            const u32 at = alloc(bytes + 2, 2);
            if (at + bytes + 2 > kCsrSharedSize32) return;
            std::memcpy(host + at, s.data(), bytes);
            UnicodeString32 us{
                static_cast<u16>(bytes),
                static_cast<u16>(bytes + 2),
                kCsrServerBase32 + at,
            };
            std::memcpy(host + off, &us, sizeof(us));
        };
        auto put16 = [&](u32 off, u16 v) { std::memcpy(host + off, &v, 2); };
        auto put32 = [&](u32 off, u32 v) { std::memcpy(host + off, &v, 4); };

        // 32-bit PVOID ReadOnlyStaticServerData[16] (index 1 = basesrv).
        const u32 table = alloc(16u * 4u, 8u);
        const u32 base = alloc(0x1000u, 16u);
        ustr32(base + 0x00u, u"C:\\Windows");
        ustr32(base + 0x08u, u"C:\\Windows\\system32");
        ustr32(base + 0x10u, u"\\BaseNamedObjects");
        put16(base + 0x18u, kNtMajorWp81);
        put16(base + 0x1Au, kNtMinorWp81);
        put16(base + 0x1Cu, static_cast<u16>(build ? build : kDefaultBuild));
        put16(base + 0x1Eu, 0u);
        // NT 6.3 32-bit BASE_STATIC_SERVER_DATA.SysInfo (SYSTEM_BASIC_INFORMATION32 at +0x124..+0x14F),
        // verified from Lumia 930 kernelbase.dll!GlobalMemoryStatusEx (+0x12C PageSize, +0x140/0x144 user VA range).
        put32(base + 0x124u, 0u);              // Reserved
        put32(base + 0x128u, 156250u);         // TimerResolution (15.625 ms)
        put32(base + 0x12Cu, 4096u);           // PageSize
        put32(base + 0x130u, 512u * 1024u);    // NumberOfPhysicalPages (2 GB)
        put32(base + 0x134u, 1u);              // LowestPhysicalPageNumber
        put32(base + 0x138u, 512u * 1024u);    // HighestPhysicalPageNumber
        put32(base + 0x13Cu, 65536u);          // AllocationGranularity
        put32(base + 0x140u, 0x00010000u);     // MinimumUserModeAddress
        put32(base + 0x144u, 0x7FFEFFFFu);     // MaximumUserModeAddress
        put32(base + 0x148u, 1u);              // ActiveProcessorsAffinityMask
        put32(base + 0x14Cu, 1u);              // NumberOfProcessors
        // Empty INIFILE_MAPPING pointer table (32-bit).
        const u32 ini = alloc(0x20u, 16u);
        put32(base + 0x180u, kCsrServerBase32 + ini);
        // NT 6.3 32-bit BASE_STATIC_SERVER_DATA tail verified in Lumia 930 kernelbase.dll!BaseDllInitialize:
        // self-pointer at +0x930 is subtracted during client pointer relocation.
        put32(base + 0x920u, 0xFFFFFFFFu);  // TermsrvClientTimeZoneId
        ustr32(base + 0x928u, u"\\Sessions\\0\\AppContainerNamedObjects");
        put32(base + 0x930u, kCsrServerBase32 + base);
        ustr32(base + 0x934u, u"\\BaseNamedObjects");  // UserObjectsDirectory
        put32(table + 4u, kCsrServerBase32 + base);

        g_csr_section = sec;
        g_csr_server_base.store(kCsrServerBase32, std::memory_order_relaxed);
        g_csr_static_data.store(kCsrServerBase32 + table, std::memory_order_relaxed);

        // Publish in local namespace under session 0/1 and root \Windows\SharedSection so both
        // session-0 services (wininit/services) and session-1 apps find it.
        std::shared_ptr<Object> ex;
        for (const char16_t* path : {
                 u"\\Windows\\SharedSection",
                 u"\\Sessions\\0\\Windows\\SharedSection",
                 u"\\Sessions\\1\\Windows\\SharedSection",
             }) {
            Namespace::get().insert(path, sec, ex);
        }
        PN_INFO("[wp81-csr] initialized 32-bit SharedSection at server base 0x%08x (build=%u, standin=%d)",
                kCsrServerBase32, build ? build : kDefaultBuild, wp81_has_api_port_standin() ? 1 : 0);
    });
}

NTSTATUS setup_peb_teb_32(u32 image_base, const ImageInfo& img, u32 build,
                          const std::u16string& image_path, const std::u16string& cmdline,
                          u32& peb_out, u32& teb_out, u32& stack_top_out,
                          const std::string& root_dir,
                          const std::u16string& cwd_override,
                          const std::u16string& env_override,
                          u32 std_in, u32 std_out, u32 std_err, u32 console_h) {
    if (!root_dir.empty()) g_wp81_root = root_dir;

    u32 meta_base = 0;
    NTSTATUS s = alloc_guest32(meta_base, 0x4000, PAGE_READWRITE);
    if (!nt_success(s)) return s;

    const u32 peb_addr = meta_base;
    const u32 teb_addr = meta_base + 0x1000;

    // Allocate ProcessParameters in its own independent region so LdrpInitializeProcess can
    // copy it onto the process heap and call NtFreeVirtualMemory(MEM_RELEASE) on the original!
    // All embedded UNICODE_STRING buffers live inside [params_addr + 0x2B0, params_addr + Length)
    // so relative pointer rebasing during heap relocation lands inside the copied block.
    const u32 extra_bytes = static_cast<u32>(
        (image_path.size() + cmdline.size() + cwd_override.size() + 256u) * 2u);
    const u32 params_alloc = round_up(std::max<u32>(0x4000u, 0x400u + extra_bytes), 4096u);
    u32 params_addr = 0;
    s = alloc_guest32(params_addr, params_alloc, PAGE_READWRITE);
    if (!nt_success(s)) return s;

    const u32 env_alloc = round_up(std::max<u32>(0x1000u, static_cast<u32>((env_override.size() + 4u) * 2u)), 4096u);
    u32 env_addr = 0;
    s = alloc_guest32(env_addr, env_alloc, PAGE_READWRITE);
    if (!nt_success(s)) return s;

    u32 stack_base = 0;
    const u32 stack_size = 0x100000;  // 1 MB initial ARM32 stack
    s = alloc_guest32(stack_base, stack_size, PAGE_READWRITE);
    if (!nt_success(s)) return s;
    const u32 stack_top = (stack_base + stack_size - 0x100) & ~7u;

    auto put_u32 = [](u32 addr, u32 v) {
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 4);
    };
    auto put_u16 = [](u32 addr, u16 v) {
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 2);
    };

    auto* peb = reinterpret_cast<Peb32*>(static_cast<uintptr_t>(peb_addr));
    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(peb_addr)), 0, 0x1000);
    peb->Mutant = 0xFFFFFFFFu;
    peb->ImageBaseAddress = image_base;
    peb->ProcessParameters = params_addr;
    peb->NumberOfProcessors = 1;
    peb->CriticalSectionTimeout = -25920000000000LL;  // 30 days in 100ns units
    peb->OSMajorVersion = kNtMajorWp81;
    peb->OSMinorVersion = kNtMinorWp81;
    peb->OSBuildNumber = static_cast<u16>(build ? build : kDefaultBuild);
    peb->OSPlatformId = 2;  // VER_PLATFORM_WIN32_NT
    peb->ImageSubsystem = img.subsystem;
    peb->ImageSubsystemMajorVersion = img.subsystem_major;
    peb->ImageSubsystemMinorVersion = img.subsystem_minor;
    peb->HeapSegmentReserve = 0x100000;
    peb->HeapSegmentCommit = 0x2000;
    peb->HeapDeCommitTotalFreeThreshold = 0x10000;
    peb->HeapDeCommitFreeBlockThreshold = 0x1000;
    peb->MaximumNumberOfHeaps = 16;
    peb->ProcessHeaps = peb_addr + 0x800;
    put_u32(peb_addr + 0xC0, 1u);   // ActiveProcessAffinityMask
    put_u32(peb_addr + 0x1D4, 0u);  // SessionId = 0

    if (!root_dir.empty()) {
        const std::string apiset_path = find_sys32_file(root_dir, "apisetschema.dll");
        if (!apiset_path.empty()) {
            auto bytes = pe_section_bytes(apiset_path, ".apiset");
            if (!bytes.empty()) {
                u32 am = 0;
                if (nt_success(alloc_guest32(am, static_cast<u32>(bytes.size()), PAGE_READWRITE))) {
                    std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(am)), bytes.data(), bytes.size());
                    peb->ApiSetMap = am;
                    PN_INFO("[wp81] mapped ApiSetMap (%zu bytes) at 0x%08x", bytes.size(), am);
                }
            }
        }
        const std::string acp_path = find_sys32_file(root_dir, "C_1252.NLS");
        const std::string case_path = find_sys32_file(root_dir, "l_intl.nls");
        if (!acp_path.empty()) {
            const u32 acp = load_file_guest32_ro(acp_path);
            peb->AnsiCodePageData = acp;
            peb->OemCodePageData = acp;
        }
        if (!case_path.empty()) {
            peb->UnicodeCaseTableData = load_file_guest32_ro(case_path);
        }
    }

    auto* params = reinterpret_cast<RtlUserProcessParameters32*>(static_cast<uintptr_t>(params_addr));
    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(params_addr)), 0, params_alloc);
    params->Flags = 1;  // RTL_USER_PROCESS_PARAMETERS_NORMALIZED
    params->ConsoleHandle = console_h;
    params->StandardInput = std_in;
    params->StandardOutput = std_out;
    params->StandardError = std_err;

    std::u16string cur_dir = cwd_override.empty() ? u"C:\\Windows\\System32\\" : cwd_override;
    if (!cur_dir.empty() && cur_dir.back() != u'\\') cur_dir.push_back(u'\\');
    const std::u16string dll_path = u"C:\\Windows\\System32";
    const size_t slash = image_path.find_last_of(u"\\/");
    const std::u16string win_title = (slash == std::u16string::npos) ? image_path : image_path.substr(slash + 1);
    u32 sptr = params_addr + 0x2B0;
    write_ustring32(params_addr + offsetof(RtlUserProcessParameters32, CurrentDirectoryDosPath), sptr, cur_dir);
    sptr = (sptr + static_cast<u32>((cur_dir.size() + 2) * 2) + 7u) & ~7u;
    write_ustring32(params_addr + offsetof(RtlUserProcessParameters32, DllPath), sptr, dll_path);
    sptr = (sptr + static_cast<u32>((dll_path.size() + 2) * 2) + 7u) & ~7u;
    write_ustring32(params_addr + offsetof(RtlUserProcessParameters32, ImagePathName), sptr, image_path);
    sptr = (sptr + static_cast<u32>((image_path.size() + 2) * 2) + 7u) & ~7u;
    write_ustring32(params_addr + offsetof(RtlUserProcessParameters32, CommandLine), sptr, cmdline);
    sptr = (sptr + static_cast<u32>((cmdline.size() + 2) * 2) + 7u) & ~7u;
    write_ustring32(params_addr + offsetof(RtlUserProcessParameters32, WindowTitle), sptr, win_title);
    sptr = (sptr + static_cast<u32>((win_title.size() + 2) * 2) + 15u) & ~15u;
    const u32 params_total = sptr - params_addr;
    params->Length = params_total;
    params->MaximumLength = params_total;

    // Double-NUL-terminated UTF-16 initial environment block (independent allocation)
    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(env_addr)), 0, env_alloc);
    u32 eptr = env_addr;
    if (!env_override.empty()) {
        const u32 bytes = static_cast<u32>(env_override.size() * 2u);
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(eptr)), env_override.data(), bytes);
        eptr += bytes;
        if (env_override.size() < 2 || env_override[env_override.size() - 1] != 0 || env_override[env_override.size() - 2] != 0) {
            put_u16(eptr, 0);
            eptr += 2;
        }
    } else {
        static const char16_t* kEnvVars[] = {
            u"SystemRoot=C:\\Windows",
            u"SystemDrive=C:",
            u"windir=C:\\Windows",
            u"Path=C:\\Windows\\System32;C:\\Windows",
        };
        for (const char16_t* kv : kEnvVars) {
            size_t len = 0;
            while (kv[len]) ++len;
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(eptr)), kv, (len + 1) * 2);
            eptr += static_cast<u32>((len + 1) * 2);
        }
        put_u16(eptr, 0);
        eptr += 2;
    }
    params->Environment = env_addr;
    put_u32(params_addr + 0x290, eptr - env_addr);  // EnvironmentSize

    auto* teb = reinterpret_cast<Teb32*>(static_cast<uintptr_t>(teb_addr));
    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(teb_addr)), 0, 0x1000);
    teb->ExceptionList = 0xFFFFFFFFu;
    teb->StackBase = stack_base + stack_size;
    teb->StackLimit = stack_base;
    teb->Self = teb_addr;
    const u32 pid32 = static_cast<u32>(process().pid ? process().pid : static_cast<u64>(getpid()) * 8u);
    const u32 tid32 = static_cast<u32>(t_self && t_self->tid ? t_self->tid : static_cast<u64>(gettid()) * 8u + 4u);
    teb->ClientId.UniqueProcess = pid32;
    teb->ClientId.UniqueThread = tid32;
    teb->ProcessEnvironmentBlock = peb_addr;
    teb->CurrentLocale = 0x0409u;  // en-US
    // Leave TEB32+0x1A8 (ActivationContextStackPointer) as 0 (matching ntoskrnl!PspCreateThread).
    // WP8.1 ntdll!RtlFreeActivationContextStack unconditionally calls RtlFreeHeap(ProcessHeap, 0, ptr)
    // when this pointer is non-NULL on thread exit, which crashes with STATUS_HEAP_CORRUPTION (0xC0000374)
    // if pointed at inline TEB memory. LdrInitializeThunk allocates it from ProcessHeap when needed.
    put_u32(teb_addr + 0x1D4, 0x4D8u);  // GdiTebBatch
    put_u32(teb_addr + 0x6B4, pid32);   // RealClientId.UniqueProcess
    put_u32(teb_addr + 0x6B8, tid32);   // RealClientId.UniqueThread
    put_u16(teb_addr + 0xBF8 + 2, 261 * 2);  // StaticUnicodeString.MaximumLength
    put_u32(teb_addr + 0xBF8 + 4, teb_addr + 0xC00);  // StaticUnicodeString.Buffer
    put_u32(teb_addr + 0xE0C, stack_base);   // DeallocationStack

    peb_out = peb_addr;
    teb_out = teb_addr;
    stack_top_out = stack_top;
    return st::SUCCESS;
}

}  // namespace pn::wp81
