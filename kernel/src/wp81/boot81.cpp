// WP8.1 ARM32 NT 6.3 entry points: --wp81-selftest, --wp81-probe, and --wp81-boot.
#include "wp81.hpp"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/memfd.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <ucontext.h>
#include <vector>

#include "../boot.hpp"
#include "../budget.hpp"
#include "../deaths.hpp"
#include "../file.hpp"
#include "../fs.hpp"
#include "../ke.hpp"
#include "../log.hpp"
#include "../nt/accounts.hpp"
#include "../nt/power.hpp"
#include "../nt/protection.hpp"
#include "../nt/token.hpp"
#include "../object.hpp"
#include "../registry.hpp"
#include "../spawn.hpp"
#include "../syscall.hpp"
#include "../thread.hpp"
#include "../timezone.hpp"
#include "../vm.hpp"
#include "../win32k/host.hpp"
#include "../win32k/session.hpp"
#include "../win32k/window.hpp"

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

// ---- Minimal 5x7 uppercase/ASCII bitmap font for live WP8.1 boot diagnostics ----

const u8* glyph5x7(char c) {
    static const u8 kSpace[7] = {0, 0, 0, 0, 0, 0, 0};
    struct Entry { char ch; u8 rows[7]; };
    static const Entry kFont[] = {
        {'A', {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}}, {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
        {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}}, {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
        {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}}, {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
        {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}}, {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
        {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}}, {'J', {0x07,0x02,0x02,0x02,0x12,0x12,0x0C}},
        {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}}, {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
        {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}}, {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
        {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}}, {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
        {'Q', {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}}, {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
        {'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}}, {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
        {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}}, {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
        {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}}, {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
        {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}}, {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
        {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}}, {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
        {'2', {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}}, {'3', {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
        {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}}, {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
        {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}}, {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
        {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}}, {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
        {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}}, {',', {0x00,0x00,0x00,0x00,0x04,0x04,0x08}},
        {':', {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}}, {';', {0x00,0x0C,0x0C,0x00,0x0C,0x04,0x08}},
        {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}}, {'_', {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}},
        {'=', {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}}, {'+', {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}},
        {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}}, {'\\',{0x10,0x08,0x08,0x04,0x02,0x02,0x01}},
        {'(', {0x02,0x04,0x08,0x08,0x08,0x04,0x02}}, {')', {0x08,0x04,0x02,0x02,0x02,0x04,0x08}},
        {'[', {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}}, {']', {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}},
        {'!', {0x04,0x04,0x04,0x04,0x04,0x00,0x04}}, {'?', {0x0E,0x11,0x01,0x02,0x04,0x00,0x04}},
        {'#', {0x0A,0x0A,0x1F,0x0A,0x1F,0x0A,0x0A}}, {'%', {0x18,0x19,0x02,0x04,0x08,0x13,0x03}},
    };
    const char u = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const auto& e : kFont) {
        if (e.ch == u) return e.rows;
    }
    return kSpace;
}

// Lightweight live WP8.1 Native Boot Framebuffer Server speaking Link.kt's exact protocol.
// Shares PocketNT's kFrameFd (PNTF header + BGRX pixels) so scanout::flip() seamlessly takes
// over the Android Surface the instant MobileUI.exe / starthost.exe presents its first frame.
class BootDisplay {
public:
    struct FrameHeader {
        u32 magic, width, height, stride;
        std::atomic<u64> frames;
    };

    bool start(const std::string& socket_name, i32 w, i32 h) {
        if (socket_name.empty()) return false;
        w_ = w;
        h_ = h;
        stride_ = w * 4;
        memfd_ = win32k::kFrameFd;
        void* p = ::mmap(nullptr, win32k::kFrameSize, PROT_READ | PROT_WRITE, MAP_SHARED, memfd_, 0);
        if (p == MAP_FAILED) return false;
        mapped_ = static_cast<u8*>(p);
        hdr_ = reinterpret_cast<FrameHeader*>(mapped_);
        hdr_->magic = 0x46544E50u;  // 'PNTF'
        hdr_->width = static_cast<u32>(w_);
        hdr_->height = static_cast<u32>(h_);
        hdr_->stride = static_cast<u32>(stride_);
        hdr_->frames.store(0, std::memory_order_release);
        pixels_ = reinterpret_cast<u32*>(mapped_ + win32k::kFrameHeader);

        listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (listen_fd_ < 0) return false;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const size_t max_name = sizeof(addr.sun_path) - 2;
        const size_t n = std::min(socket_name.size(), max_name);
        addr.sun_path[0] = '\0';
        std::memcpy(addr.sun_path + 1, socket_name.data(), n);
        const socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + n);
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), len) != 0 || ::listen(listen_fd_, 2) != 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return false;
        }

        active_.store(true);
        render();
        thread_ = std::thread([this] { serve(); });
        flip_thread_ = std::thread([this] { watch_flips(); });
        return true;
    }

    void set_status(const std::string& headline, const std::vector<std::string>& lines) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            headline_ = headline;
            lines_ = lines;
        }
        if (compositor_live_.load(std::memory_order_acquire)) return;
        render();
        notify_dirty();
    }

    bool compositor_live() const { return compositor_live_.load(std::memory_order_acquire); }
    bool shutdown_requested() const { return shutdown_.load(); }

    void wait_until_shutdown() {
        while (!shutdown_.load()) ::usleep(100'000);
        send_line("x 0\n");
        active_.store(false);
        if (listen_fd_ >= 0) ::shutdown(listen_fd_, SHUT_RDWR);
        win32k::display().ev.notify_all();
        if (flip_thread_.joinable()) flip_thread_.join();
        if (thread_.joinable()) thread_.join();
    }

private:
    void fill_rect(i32 x, i32 y, i32 rw, i32 rh, u32 bgra) {
        const i32 x0 = std::max<i32>(0, x), y0 = std::max<i32>(0, y);
        const i32 x1 = std::min<i32>(w_, x + rw), y1 = std::min<i32>(h_, y + rh);
        for (i32 py = y0; py < y1; ++py) {
            u32* row = pixels_ + static_cast<size_t>(py) * static_cast<size_t>(w_);
            for (i32 px = x0; px < x1; ++px) row[px] = bgra;
        }
    }

    void draw_text(i32 x, i32 y, const std::string& text, i32 scale, u32 bgra) {
        i32 cx = x;
        for (char c : text) {
            const u8* g = glyph5x7(c);
            for (i32 r = 0; r < 7; ++r) {
                for (i32 col = 0; col < 5; ++col) {
                    if (g[r] & (1u << (4 - col))) {
                        fill_rect(cx + col * scale, y + r * scale, scale, scale, bgra);
                    }
                }
            }
            cx += 6 * scale;
            if (cx + 6 * scale > w_ - 32) break;
        }
    }

    void render() {
        if (!pixels_ || compositor_live_.load(std::memory_order_acquire)) return;
        std::lock_guard<std::mutex> lk(mu_);
        // Classic Windows Phone 8.1 deep black boot background
        fill_rect(0, 0, w_, h_, 0xFF000000u);
        // Classic cyan WP8.1 4-pane logo centered in the upper third
        const i32 tile = 84;
        const i32 gap = 12;
        const i32 lx = (w_ - (tile * 2 + gap)) / 2;
        const i32 ly = h_ / 4 - tile;
        const u32 wp_blue = 0xFF1BA1E2u;  // BGRA for #1BA1E2
        fill_rect(lx, ly, tile, tile, wp_blue);
        fill_rect(lx + tile + gap, ly, tile, tile, wp_blue);
        fill_rect(lx, ly + tile + gap, tile, tile, wp_blue);
        fill_rect(lx + tile + gap, ly + tile + gap, tile, tile, wp_blue);

        // Header
        draw_text(64, ly + tile * 2 + gap + 64, "WINDOWS PHONE 8.1", 5, 0xFFFFFFFFu);
        draw_text(64, ly + tile * 2 + gap + 120, headline_, 3, wp_blue);

        // Diagnostic console box
        const i32 box_y = ly + tile * 2 + gap + 190;
        const i32 box_h = 960;
        fill_rect(48, box_y, w_ - 96, box_h, 0xFF14100Bu);
        fill_rect(48, box_y, w_ - 96, 5, wp_blue);
        i32 ty = box_y + 32;
        for (const auto& line : lines_) {
            draw_text(72, ty, line, 3, 0xFFE8E2D8u);
            ty += 38;
            if (ty > box_y + box_h - 40) break;
        }
        if (hdr_) hdr_->frames.fetch_add(1, std::memory_order_release);
    }

    void send_frame_fd(int fd) {
        char msg_buf[128];
        const int n = std::snprintf(msg_buf, sizeof(msg_buf), "f %d %d %d %llu\n",
                                    w_, h_, stride_, static_cast<unsigned long long>(win32k::kFrameHeader));
        iovec iov{};
        iov.iov_base = msg_buf;
        iov.iov_len = static_cast<size_t>(n);
        alignas(cmsghdr) char cbuf[CMSG_SPACE(sizeof(int))]{};
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = cbuf;
        mh.msg_controllen = sizeof(cbuf);
        cmsghdr* cm = CMSG_FIRSTHDR(&mh);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cm), &memfd_, sizeof(int));
        ::sendmsg(fd, &mh, MSG_NOSIGNAL);
    }

    void send_line(const char* s) {
        std::lock_guard<std::mutex> lk(fd_mu_);
        if (client_fd_ >= 0) {
            ::send(client_fd_, s, std::strlen(s), MSG_NOSIGNAL);
        }
    }

    void notify_dirty() {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "d 0 0 %d %d\n", w_, h_);
        send_line(buf);
    }

    void watch_flips() {
        win32k::ShmEvent* ev = nullptr;
        {
            win32k::UserGuard g;
            ev = &win32k::display().ev;
        }
        u32 seen_flips = 0;
        while (active_.load()) {
            const u32 seq = ev->seq.load();
            win32k::Rect dirty{};
            u32 now_flips = 0;
            {
                win32k::UserGuard g;
                now_flips = win32k::display().flips.load(std::memory_order_acquire);
                if (now_flips > seen_flips) {
                    std::swap(dirty, win32k::display().dirty);
                }
            }
            if (now_flips > seen_flips) {
                if (seen_flips == 0) {
                    compositor_live_.store(true, std::memory_order_release);
                    PN_INFO("[wp81-scanout] FIRST NATIVE WP8.1 FRAME FLIPPED (%dx%d dirty=%d,%d,%d,%d)",
                            w_, h_, dirty.left, dirty.top, dirty.right, dirty.bottom);
                }
                seen_flips = now_flips;
                if (hdr_) hdr_->frames.fetch_add(1, std::memory_order_release);
                if (dirty.empty()) {
                    notify_dirty();
                } else {
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "d %d %d %d %d\n",
                                  dirty.left, dirty.top, dirty.width(), dirty.height());
                    send_line(buf);
                }
                continue;
            }
            ev->wait(seq, 250);
        }
    }

    void serve() {
        while (active_.load()) {
            int cfd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
            if (cfd < 0) break;
            {
                std::lock_guard<std::mutex> lk(fd_mu_);
                client_fd_ = cfd;
            }
            send_frame_fd(cfd);
            notify_dirty();
            char rbuf[1024];
            std::string line;
            while (active_.load() && !shutdown_.load()) {
                const ssize_t n = ::recv(cfd, rbuf, sizeof(rbuf), 0);
                if (n <= 0) break;
                for (ssize_t i = 0; i < n; ++i) {
                    if (rbuf[i] == '\n') {
                        if (line == "X") {
                            shutdown_.store(true);
                            break;
                        }
                        if (!line.empty() && (line[0] == 'T' || line[0] == 'm' || line[0] == 'k') &&
                            compositor_live_.load(std::memory_order_acquire)) {
                            win32k::input_line(line);
                        }
                        line.clear();
                    } else if (rbuf[i] != '\r') {
                        line.push_back(rbuf[i]);
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lk(fd_mu_);
                if (client_fd_ == cfd) client_fd_ = -1;
            }
            ::close(cfd);
        }
    }

    i32 w_ = 1080, h_ = 1920, stride_ = 1080 * 4;
    int memfd_ = -1;
    int listen_fd_ = -1;
    int client_fd_ = -1;
    u8* mapped_ = nullptr;
    FrameHeader* hdr_ = nullptr;
    u32* pixels_ = nullptr;
    std::atomic<bool> active_{false};
    std::atomic<bool> compositor_live_{false};
    std::atomic<bool> shutdown_{false};
    std::mutex mu_;
    std::mutex fd_mu_;
    std::string headline_ = "NT 6.3 ARM32 NATIVE BRING-UP";
    std::vector<std::string> lines_;
    std::thread thread_;
    std::thread flip_thread_;
};

void wp81_crash_handler(int sig, siginfo_t* si, void* uctx) {
    auto* uc = static_cast<ucontext_t*>(uctx);
    const unsigned long long addr = si ? reinterpret_cast<unsigned long long>(si->si_addr) : 0ull;
    const unsigned long long pc = uc ? static_cast<unsigned long long>(uc->uc_mcontext.pc) : 0ull;
    const unsigned long long lr = uc ? static_cast<unsigned long long>(uc->uc_mcontext.regs[30]) : 0ull;
    const unsigned long long sp = uc ? static_cast<unsigned long long>(uc->uc_mcontext.sp) : 0ull;
    const u32 ssn = last_ssn();
    char buf[256];
    const int n = std::snprintf(
        buf, sizeof(buf),
        "\n[wp81-CRASH] sig=%d si_addr=0x%llx host_pc=0x%llx host_lr=0x%llx host_sp=0x%llx guest_pc=0x%08x last_ssn=0x%08x (%s)\n",
        sig, addr, pc, lr, sp, last_guest_pc(), ssn, ssn < 0x4000 ? syscall32_name(ssn) : "none");
    if (n > 0) (void)::write(2, buf, static_cast<size_t>(n));
    _exit(128 + sig);
}

void install_crash_handler() {
    struct sigaction sa{};
    sa.sa_sigaction = wp81_crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
}

std::atomic<bool> g_zygote_ready{false};

void mkdirs_p(const std::string& path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); ++i) {
        cur.push_back(path[i]);
        if ((path[i] == '/' && i > 0) || i + 1 == path.size()) {
            ::mkdir(cur.c_str(), 0755);
        }
    }
}

void copy_file_if_missing(const std::string& src, const std::string& dst) {
    struct stat sb{};
    if (::stat(dst.c_str(), &sb) == 0 && sb.st_size > 0) return;
    int in = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0) return;
    int out = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) { ::close(in); return; }
    char buf[16384];
    ssize_t n;
    while ((n = ::read(in, buf, sizeof(buf))) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = ::write(out, buf + off, static_cast<size_t>(n - off));
            if (w <= 0) break;
            off += w;
        }
    }
    ::close(out);
    ::close(in);
}

void rm_tree_logged(const std::string& path) {
    DIR* dir = ::opendir(path.c_str());
    if (dir) {
        while (struct dirent* ent = ::readdir(dir)) {
            if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
            const std::string child = path + "/" + ent->d_name;
            struct stat st{};
            if (::lstat(child.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                rm_tree_logged(child);
            } else {
                const int rc = ::unlink(child.c_str());
                PN_INFO("[wp81-cleanup] unlink %s -> rc=%d errno=%d", child.c_str(), rc, rc ? errno : 0);
                std::fprintf(stderr, "[wp81-cleanup] unlink %s -> rc=%d errno=%d\n", child.c_str(), rc, rc ? errno : 0);
            }
        }
        ::closedir(dir);
    }
    const int rc = ::rmdir(path.c_str());
    PN_INFO("[wp81-cleanup] rmdir %s -> rc=%d errno=%d", path.c_str(), rc, rc ? errno : 0);
    std::fprintf(stderr, "[wp81-cleanup] rmdir %s -> rc=%d errno=%d\n", path.c_str(), rc, rc ? errno : 0);
    std::fflush(stderr);
}

bool dir_has_any(const std::string& dir, std::initializer_list<const char*> names) {
    struct stat st{};
    for (const char* n : names) {
        const std::string p = dir + "/" + n;
        if (::stat(p.c_str(), &st) == 0) return true;
    }
    return false;
}

void cleanup_shadow_system32(const std::string& root_dir) {
    std::string clean_root = root_dir;
    while (!clean_root.empty() && clean_root.back() == '/') clean_root.pop_back();
    const std::string bases[] = {clean_root, clean_root + "/c"};
    for (const std::string& base : bases) {
        struct stat st_lower{}, st_upper{};
        const std::string lower_s32 = base + "/Windows/system32";
        const std::string upper_s32 = base + "/Windows/System32";
        if (::stat(lower_s32.c_str(), &st_lower) == 0 && ::stat(upper_s32.c_str(), &st_upper) == 0 &&
            st_lower.st_ino != st_upper.st_ino) {
            const bool lower_real = dir_has_any(lower_s32, {"NTDLL.DLL", "ntdll.dll", "wininit.exe", "WININIT.EXE"});
            const bool upper_real = dir_has_any(upper_s32, {"NTDLL.DLL", "ntdll.dll", "wininit.exe", "WININIT.EXE"});
            if (lower_real && !upper_real) {
                PN_INFO("[wp81-cleanup] removing shadow dir %s (real=%s)", upper_s32.c_str(), lower_s32.c_str());
                std::fprintf(stderr, "[wp81-cleanup] removing shadow dir %s (real=%s)\n", upper_s32.c_str(), lower_s32.c_str());
                rm_tree_logged(upper_s32);
            }
        }
        const std::string lower_cfg = lower_s32 + "/config";
        const std::string upper_cfg = lower_s32 + "/Config";
        if (::stat(lower_cfg.c_str(), &st_lower) == 0 && ::stat(upper_cfg.c_str(), &st_upper) == 0 &&
            st_lower.st_ino != st_upper.st_ino) {
            const bool lower_real = dir_has_any(lower_cfg, {"SYSTEM", "system", "DEFAULT", "default"});
            const bool upper_real = dir_has_any(upper_cfg, {"SYSTEM", "system", "DEFAULT", "default"});
            if (lower_real && !upper_real) {
                PN_INFO("[wp81-cleanup] removing shadow dir %s (real=%s)", upper_cfg.c_str(), lower_cfg.c_str());
                std::fprintf(stderr, "[wp81-cleanup] removing shadow dir %s (real=%s)\n", upper_cfg.c_str(), lower_cfg.c_str());
                rm_tree_logged(upper_cfg);
            }
        }
    }
}

void seed_wp81_profiles(const std::string& root_dir) {
    ResolvedPath def_rp{};
    if (!nt_success(resolve_nt_path(u"\\??\\C:\\Windows\\System32\\config\\DEFAULT", def_rp)) || !def_rp.exists) {
        PN_INFO("[wp81-boot] DEFAULT hive not found for profile seeding");
        return;
    }
    const auto slash = def_rp.host.find_last_of('/');
    if (slash != std::string::npos) {
        const std::string cfg_dir = def_rp.host.substr(0, slash);
        mkdirs_p(cfg_dir + "/SystemProfile/AppData/Local");
    }
    ResolvedPath c_rp{};
    std::string c_root = (nt_success(resolve_nt_path(u"\\??\\C:\\", c_rp)) && !c_rp.host.empty())
                             ? c_rp.host
                             : (root_dir + "/c");
    while (!c_root.empty() && c_root.back() == '/') c_root.pop_back();
    const char* dirs[] = {
        "/Data/Users/Default",
        "/Data/Users/Default/AppData/Local",
        "/Data/Users/Default/AppData/Local/Temp",
        "/Data/Users/Default/AppData/Roaming",
        "/Data/Users/Default/AppData/LocalLow",
        "/Data/Users/DefApps/AppData/Local/Microsoft/Windows",
        "/Data/Users/DefApps/AppData/Local/Temp",
        "/Data/Users/DefApps/AppData/LocalLow",
        "/Data/Users/DefApps/AppData/Roaming/Microsoft/Crypto",
        "/Data/Users/DefApps/AppData/Roaming/Microsoft/Protect",
        "/Data/Users/Public",
        "/Data/Users/Public/Documents",
        "/Data/Users/Public/Downloads",
        "/Data/Users/Public/Pictures",
        "/Data/Users/Public/Music",
        "/Data/Users/Public/Ringtones",
        "/Data/Users/Public/Videos",
        "/Data/Users/System",
        "/Data/Users/System/AppData",
        "/Data/Users/System/AppData/Local",
        "/Data/Users/System/AppData/Local/Temp",
        "/Data/Users/System/AppData/Local/UpdateStagingRoot",
        "/Data/Users/System/AppData/LocalLow",
        "/Data/Users/System/AppData/Roaming/Microsoft/Crypto",
        "/Data/Users/System/AppData/Roaming/Microsoft/Protect",
        "/Data/Users/System/AppData/Roaming/Microsoft/Protect/S-1-5-18",
        "/Data/Users/System/AppData/Roaming/Microsoft/Protect/S-1-5-18/User",
        "/Data/ProgramData",
        "/Data/ProgramData/Microsoft",
        "/Data/ProgramData/Microsoft/Crypto",
        "/Data/ProgramData/Microsoft/Crypto/PCPKSP",
        "/Data/ProgramData/Microsoft/Crypto/RSA/MachineKeys",
        "/Data/ProgramData/Microsoft/Crypto/DSS/MachineKeys",
        "/Data/ProgramData/Microsoft/Crypto/Keys",
        "/Data/ProgramData/Microsoft/Crypto/SystemKeys",
        "/Data/ProgramData/Microsoft/Protect",
        "/Data/ProgramData/Microsoft/Protect/S-1-5-18",
        "/Data/ProgramData/Microsoft/Protect/S-1-5-18/User",
        "/Data/ProgramData/Microsoft/Vault",
        "/Data/ProgramData/Microsoft/Windows",
        "/Data/ProgramData/Microsoft/Windows/AppRepository/Packages",
        "/Data/ProgramData/Microsoft/Windows/Start Menu/Programs/Startup",
        "/Data/ProgramData/Microsoft/Windows/Templates",
        "/Data/ProgramData/Microsoft/Windows/WER",
        "/Data/Programs/WindowsApps/Deleted",
        "/Data/SharedData/Notifications",
        "/Data/SharedData/input/neutral",
        "/Data/SharedData/Store",
        "/Data/SharedData/TileLayoutRestore",
        "/Data/DA0",
        "/Data/SystemData/Temp",
        "/Data/SystemData/PlayReady",
        "/Data/SystemData/Telemetry/Archive",
        "/Users/Default",
        "/ProgramData",
        "/ProgramData/Microsoft/Crypto/RSA/MachineKeys",
        "/ProgramData/Microsoft/Windows/Start Menu/Programs/Startup",
        "/EFIESP",
        "/EFIESP/efi/Microsoft/Boot",
        "/DPP",
        "/MMOS",
        "/Data/SharedData/ServiceProfiles/NetworkService",
        "/Data/SharedData/ServiceProfiles/NetworkService/AppData/Local",
        "/Data/SharedData/ServiceProfiles/NetworkService/AppData/Local/Temp",
        "/Data/SharedData/ServiceProfiles/NetworkService/AppData/Roaming",
        "/Data/SharedData/ServiceProfiles/LocalService",
        "/Data/SharedData/ServiceProfiles/LocalService/AppData/Local",
        "/Data/SharedData/ServiceProfiles/LocalService/AppData/Local/Temp",
        "/Data/SharedData/ServiceProfiles/LocalService/AppData/Roaming",
    };
    for (const char* d : dirs) mkdirs_p(c_root + d);
    const char* hives[] = {
        "/Data/Users/Default/NTUSER.DAT",
        "/Data/Users/DefApps/NTUSER.DAT",
        "/Data/SharedData/ServiceProfiles/NetworkService/NTUSER.DAT",
        "/Data/SharedData/ServiceProfiles/LocalService/NTUSER.DAT",
    };
    for (const char* h : hives) copy_file_if_missing(def_rp.host, c_root + h);
    const std::string bcd_path = c_root + "/EFIESP/efi/Microsoft/Boot/BCD";
    struct stat bcd_st{};
    if (::stat(bcd_path.c_str(), &bcd_st) != 0) {
        RegNode root;
        root.name = u"BCD00000000";
        root.loaded = true;
        auto desc = std::make_shared<RegNode>();
        desc->name = u"Description";
        desc->parent = &root;
        desc->loaded = true;
        const std::u16string kn = u"BCD00000000";
        std::vector<u8> kn_bytes((kn.size() + 1) * 2, 0);
        std::memcpy(kn_bytes.data(), kn.data(), kn.size() * 2);
        desc->values.push_back({u"KeyName", reg::REG_SZ, std::move(kn_bytes)});
        const std::vector<u8> one = {1, 0, 0, 0};
        desc->values.push_back({u"System", reg::REG_DWORD, one});
        desc->values.push_back({u"TreatAsSystem", reg::REG_DWORD, one});
        auto objs = std::make_shared<RegNode>();
        objs->name = u"Objects";
        objs->parent = &root;
        objs->loaded = true;
        root.kids.push_back(std::move(desc));
        root.kids.push_back(std::move(objs));
        std::vector<u8> hive;
        {
            RegistryLock lk;
            hive = reg_save_hive(root);
        }
        int fd = ::open(bcd_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0) {
            const ssize_t wr = ::write(fd, hive.data(), hive.size());
            ::close(fd);
            PN_INFO("[wp81-boot] seeded minimal BCD hive at %s (%zd/%zu bytes)", bcd_path.c_str(), wr, hive.size());
        }
    }
    PN_INFO("[wp81-boot] seeded WP8.1 profile directories and NTUSER.DAT hives under %s", c_root.c_str());
}

void init_pocketnt_for_wp81(const std::string& root_dir, u64 parent_pid, u64 token_state_val, bool with_zygote) {
    g_config.build = kDefaultBuild;
    g_config.screen_w = 1080;
    g_config.screen_h = 1920;
    g_config.phone_boot = true;
    win32k::session_init_local(with_zygote);
    if (with_zygote) g_zygote_ready.store(true, std::memory_order_release);
    AddressSpace::get().init();
    win32k::session_register();
    set_process_token(token_state_val ? token_state_val : system_token_state());
    auto& proc = process();
    proc.pid = static_cast<u64>(getpid()) * 8;
    if (with_zygote) {
        watch_deaths();
    }
    {
        ke::Guard g;
        ke::attach(parent_pid);
    }
    if (!t_self) {
        auto th = std::make_shared<Thread>();
        th->tid = static_cast<u64>(gettid()) * 8 + 4;
        t_self = th.get();
        handles().insert(th, 0x1FFFFFu);
        register_thread(th);
    }
    fs_init(root_dir, false);
    registry_init(root_dir);
    ensure_namespace();
    wnf_init();
    power_init();
    timezone_init();
}

void install_inherited_wp81(const BootSpec& spec) {
    std::vector<int> fds;
    for (const auto& h : spec.handles) {
        if (h.fd >= 0) {
            if (fds.size() <= static_cast<size_t>(h.fd)) fds.resize(static_cast<size_t>(h.fd) + 1, -1);
            fds[static_cast<size_t>(h.fd)] = kChildFirstInheritedFd + h.fd;
        }
    }
    for (const auto& h : spec.handles) {
        auto o = ke::decode_object(h, fds);
        u32 access = h.access;
        if (o && !nt_success(open_rights(*o, access))) o = nullptr;
        if (!o || !handles().insert_at(h.value, o, access, h.attributes)) {
            PN_INFO("[wp81-child] inherited handle 0x%llx unavailable", static_cast<unsigned long long>(h.value));
        }
    }
}

void reap_wp81_child(std::shared_ptr<Process> proc, std::shared_ptr<Thread> th) {
    block_signals();
    ExitMsg m{};
    size_t got = 0;
    while (got < sizeof(m)) {
        ssize_t n = ::read(proc->ctl, reinterpret_cast<char*>(&m) + got, sizeof(m) - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    const bool reported = (got == sizeof(m) && m.magic == ExitMsg().magic);
    for (int i = 0; !reported && i < 2000 && ke::present(proc->host_pid); ++i) ::usleep(1000);
    std::lock_guard lk(wait_mutex());
    u32 status = proc->exit_status;
    if (status == st::PENDING) status = reported ? m.status : 0xC0000005u;
    proc->exit_status = status;
    proc->exited = true;
    th->exit_status = status;
    th->exited = true;
    ::close(proc->ctl);
    proc->ctl = -1;
    PN_INFO("[wp81-spawn] child %d exited with 0x%08x", proc->host_pid, status);
    wake_waiters();
}

void let_go_wp81(Process& child) {
    std::lock_guard lk(wait_mutex());
    const char go = 1;
    if (child.ctl >= 0) (void)::send(child.ctl, &go, 1, MSG_NOSIGNAL);
}

bool readable32(u32 addr, u32 len) {
    return addr != 0 && addr < kWp81MaxUserAddress &&
           static_cast<u64>(addr) + len <= kWp81MaxUserAddress &&
           AddressSpace::get().readable(addr, len);
}

bool writable32(u32 addr, u32 len) {
    return addr != 0 && addr < kWp81MaxUserAddress &&
           static_cast<u64>(addr) + len <= kWp81MaxUserAddress &&
           AddressSpace::get().writable(addr, len);
}

std::u16string read_ustr32(u32 pp_addr, u32 off, bool normalized) {
    if (!readable32(pp_addr + off, sizeof(UnicodeString32))) return {};
    UnicodeString32 us{};
    std::memcpy(&us, reinterpret_cast<const void*>(static_cast<uintptr_t>(pp_addr + off)), sizeof(us));
    if (!us.Length || !us.Buffer || (us.Length & 1u)) return {};
    const u32 buf = normalized ? us.Buffer : pp_addr + us.Buffer;
    if (!readable32(buf, us.Length)) return {};
    return std::u16string(reinterpret_cast<const char16_t*>(static_cast<uintptr_t>(buf)), us.Length / 2);
}

std::string basename_narrow(const std::u16string& path) {
    const size_t slash = path.find_last_of(u"\\/");
    return narrow(slash == std::u16string::npos ? path : path.substr(slash + 1));
}

std::atomic<u32> g_rt_ntdll_base{0};
std::atomic<u32> g_rt_ldr_init{0};
std::atomic<u32> g_rt_rtl_start{0};
std::atomic<u32> g_rt_peb32{0};
std::atomic<int> g_live_wp81_threads{1};

}  // namespace

int wp81_live_threads() { return g_live_wp81_threads.load(std::memory_order_acquire); }

void set_runtime_entry_info(u32 ntdll_base, u32 ldr_init_thunk, u32 rtl_user_thread_start, u32 peb32) {
    g_rt_ntdll_base.store(ntdll_base, std::memory_order_relaxed);
    g_rt_ldr_init.store(ldr_init_thunk, std::memory_order_relaxed);
    g_rt_rtl_start.store(rtl_user_thread_start, std::memory_order_relaxed);
    g_rt_peb32.store(peb32, std::memory_order_relaxed);
}

NTSTATUS spawn_arm32_thread(u32 start_routine, u32 start_param, u32 stack_reserve, u32 create_flags,
                            u64* handle_out, u32* tid_out, u32* teb_out) {
    const u32 ntdll_base = g_rt_ntdll_base.load(std::memory_order_relaxed);
    const u32 ldr_init = g_rt_ldr_init.load(std::memory_order_relaxed);
    const u32 rtl_start = g_rt_rtl_start.load(std::memory_order_relaxed);
    const u32 peb32 = g_rt_peb32.load(std::memory_order_relaxed);
    if (!start_routine || !peb32) return st::INVALID_PARAMETER;

    u32 teb_addr = 0;
    NTSTATUS s = alloc_guest32(teb_addr, 0x2000, PAGE_READWRITE);
    if (!nt_success(s)) return s;

    const u32 stack_sz = std::max<u32>(0x80000u, std::min<u32>(stack_reserve ? stack_reserve : 0x80000u, 0x100000u));
    u32 stack_base = 0;
    s = alloc_guest32(stack_base, stack_sz, PAGE_READWRITE);
    if (!nt_success(s)) return s;
    const u32 stack_top = (stack_base + stack_sz - 0x100u) & ~7u;

    const u32 pid32 = static_cast<u32>(process().pid ? process().pid : static_cast<u64>(getpid()) * 8u);

    auto put_u32 = [](u32 addr, u32 v) {
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 4);
    };
    auto put_u16 = [](u32 addr, u16 v) {
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(addr)), &v, 2);
    };

    auto* teb = reinterpret_cast<Teb32*>(static_cast<uintptr_t>(teb_addr));
    std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(teb_addr)), 0, 0x1000);
    teb->ExceptionList = 0xFFFFFFFFu;
    teb->StackBase = stack_base + stack_sz;
    teb->StackLimit = stack_base;
    teb->Self = teb_addr;
    teb->ClientId.UniqueProcess = pid32;
    teb->ClientId.UniqueThread = 0;
    teb->ProcessEnvironmentBlock = peb32;
    teb->CurrentLocale = 0x0409u;
    // Leave TEB32+0x1A8 (ActivationContextStackPointer) as 0 (matching ntoskrnl!PspCreateThread);
    // ntdll!RtlFreeActivationContextStack calls RtlFreeHeap on any non-NULL pointer at thread exit.
    put_u32(teb_addr + 0x1D4, 0x4D8u);
    put_u32(teb_addr + 0x6B4, pid32);
    put_u32(teb_addr + 0x6B8, 0);
    put_u16(teb_addr + 0xBF8 + 2, 261 * 2);
    put_u32(teb_addr + 0xBF8 + 4, teb_addr + 0xC00);
    put_u32(teb_addr + 0xE0C, stack_base);

    struct TidReady {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        u32 tid = 0;
    };
    auto ready = std::make_shared<TidReady>();

    const bool suspended = (create_flags & 1u) != 0;
    auto th = std::make_shared<Thread>();
    th->teb = teb_addr;
    th->start = start_routine;
    th->param = start_param;
    th->suspend_count = suspended ? 1 : 0;
    const u64 h = handles().insert(th, 0x1FFFFFu);

    g_live_wp81_threads.fetch_add(1, std::memory_order_acq_rel);
    std::thread([th, ready, suspended, start_routine, start_param, ntdll_base, ldr_init, rtl_start, peb32, teb_addr, stack_top]() {
        // Derive TID from host thread ID so it is globally unique across all WP8.1 processes
        // (matching PocketNT's trap.cpp); CoreMessaging indexes clients system-wide by TID.
        const u32 tid32 = static_cast<u32>(static_cast<u64>(gettid()) * 8u + 4u);
        auto* teb_p = reinterpret_cast<Teb32*>(static_cast<uintptr_t>(teb_addr));
        teb_p->ClientId.UniqueThread = tid32;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(teb_addr + 0x6B8)), &tid32, 4);
        th->tid = tid32;
        register_thread(th);
        {
            std::lock_guard<std::mutex> lk(ready->mu);
            ready->tid = tid32;
            ready->done = true;
        }
        ready->cv.notify_one();
        if (suspended) {
            std::unique_lock lk(wait_mutex());
            wait_cv().wait(lk, [&] { return th->suspend_count == 0 || th->ending || process().exiting; });
        }
        if (th->ending || process().exiting) {
            g_live_wp81_threads.fetch_sub(1, std::memory_order_acq_rel);
            std::lock_guard lk(wait_mutex());
            th->exit_status = th->ending_status;
            th->exited = true;
            wake_object(*th);
            return;
        }
        t_self = th.get();
        Arm32State st{};
        st.tpidrurw = teb_addr;
        st.peb32 = peb32;
        st.teb32 = teb_addr;
        if (ldr_init && rtl_start && ntdll_base) {
            const u32 ctx_addr = (stack_top - 0x200u) & ~7u;
            auto* ctx = reinterpret_cast<u32*>(static_cast<uintptr_t>(ctx_addr));
            std::memset(ctx, 0, 0x1A0u);
            ctx[0] = 0x00200007u;
            ctx[1] = start_routine | 1u;
            ctx[2] = start_param;
            ctx[14] = stack_top;
            ctx[16] = rtl_start | 1u;
            ctx[17] = 0x30u;
            st.r[0] = ctx_addr;
            st.r[1] = ntdll_base;
            st.r[2] = 0;
            st.r[13] = ctx_addr;
            st.r[15] = ldr_init | 1u;
        } else {
            st.r[0] = start_param;
            st.r[13] = stack_top;
            st.r[15] = start_routine | 1u;
        }
        run_arm32_loop(st, 0);
        g_live_wp81_threads.fetch_sub(1, std::memory_order_acq_rel);
        {
            std::lock_guard lk(wait_mutex());
            th->exit_status = st.exit_status;
            th->exited = true;
            wake_object(*th);
        }
    }).detach();

    u32 tid32 = 0;
    {
        std::unique_lock<std::mutex> lk(ready->mu);
        ready->cv.wait(lk, [&] { return ready->done; });
        tid32 = ready->tid;
    }
    if (handle_out) *handle_out = h;
    if (tid_out) *tid_out = tid32;
    if (teb_out) *teb_out = teb_addr;

    PN_INFO("[wp81-thread] spawning tid=0x%x start=0x%08x param=0x%08x teb=0x%08x suspended=%d",
            tid32, start_routine, start_param, teb_addr, suspended ? 1 : 0);
    if (g_verbose >= 1) {
        std::fprintf(stderr, "[wp81-thread] spawning tid=0x%x start=0x%08x param=0x%08x teb=0x%08x suspended=%d\n",
                     tid32, start_routine, start_param, teb_addr, suspended ? 1 : 0);
        std::fflush(stderr);
    }

    return st::SUCCESS;
}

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

    Thumb2Emitter em;
    em.mrc_tpidrurw_r4();
    em.ldr_literal(0, kKusdAddress + 0x26C);
    em.ldr_rd_r0_off(5, 0);  // r5 = 6
    em.ldr_rd_r0_off(6, 1);  // r6 = 3
    em.ldr_literal(0, qpc_out);
    em.ldr_literal(1, qpc_freq);
    em.mov_r12_imm(kSsnQpc);
    em.svc1();
    em.h16(0x4607u);  // MOV r7, r0
    em.ldr_literal(0, 0x3000u);
    em.movs_imm(1, 0x04);
    em.h16(0xB403u);  // PUSH {r0, r1}
    em.ldr_literal(0, 0xFFFFFFFFu);
    em.ldr_literal(1, alloc_base_ptr);
    em.movs_imm(2, 0);
    em.ldr_literal(3, alloc_size_ptr);
    em.mov_r12_imm(kSsnAlloc);
    em.svc1();
    em.h16(0x4680u);  // MOV r8, r0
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

NTSTATUS spawn_wp81_child(u32 paccess, u32 taccess, u32 pflags, u32 tflags,
                          u32 pp_addr, u32 ci_addr, u32 al_addr,
                          u32 p_out_addr, u32 t_out_addr) {
    if (!g_zygote_ready.load(std::memory_order_acquire)) {
        std::u16string req_img;
        if (al_addr && readable32(al_addr, 4)) {
            u32 total = 0;
            std::memcpy(&total, reinterpret_cast<const void*>(static_cast<uintptr_t>(al_addr)), 4);
            if (total >= 4 && total <= 0x4000u && readable32(al_addr, total)) {
                struct PsAttr32Tmp { u32 Attribute, Size, Value, ReturnLength; };
                for (u32 off = 4; off + sizeof(PsAttr32Tmp) <= total; off += sizeof(PsAttr32Tmp)) {
                    PsAttr32Tmp attr{};
                    std::memcpy(&attr, reinterpret_cast<const void*>(static_cast<uintptr_t>(al_addr + off)), sizeof(attr));
                    if ((attr.Attribute & 0xFFFFu) == 5 && attr.Value && attr.Size && !(attr.Size & 1u) && readable32(attr.Value, attr.Size)) {
                        req_img.assign(reinterpret_cast<const char16_t*>(static_cast<uintptr_t>(attr.Value)), attr.Size / 2);
                        break;
                    }
                }
            }
        }
        while (!req_img.empty() && req_img.back() == 0) req_img.pop_back();
        if (req_img.empty() && pp_addr && readable32(pp_addr, sizeof(RtlUserProcessParameters32))) {
            u32 pp_flags = 0;
            std::memcpy(&pp_flags, reinterpret_cast<const void*>(static_cast<uintptr_t>(pp_addr + offsetof(RtlUserProcessParameters32, Flags))), 4);
            req_img = read_ustr32(pp_addr, offsetof(RtlUserProcessParameters32, ImagePathName), (pp_flags & 1u) != 0);
        }
        PN_INFO("[wp81-spawn] (no zygote) requested child: %s", req_img.empty() ? "(unknown)" : narrow(req_img).c_str());
        if (g_verbose >= 1) {
            std::fprintf(stderr, "[wp81-spawn] (no zygote) requested child: %s\n", req_img.empty() ? "(unknown)" : narrow(req_img).c_str());
            std::fflush(stderr);
        }
        return st::NOT_IMPLEMENTED;
    }
    if (!pp_addr || !readable32(pp_addr, sizeof(RtlUserProcessParameters32))) {
        return st::INVALID_PARAMETER;
    }

    constexpr u32 kPsAttrToken = 2;
    constexpr u32 kPsAttrClientId = 3;
    constexpr u32 kPsAttrTebAddress = 4;
    constexpr u32 kPsAttrImageName = 5;
    constexpr u32 kPsAttrImageInfo = 6;
    constexpr u32 kPsAttrErrorMode = 9;
    constexpr u32 kPsAttrHandleList = 11;
    constexpr u32 kPsCreateFailOnFileOpen = 1;
    constexpr u32 kPsCreateFailExeFormat = 3;
    constexpr u32 kPsCreateSuccess = 6;
    constexpr u32 kInheritHandles = 0x4u;
    constexpr u32 kObjInherit = 0x2u;

    struct PsAttribute32 {
        u32 Attribute;
        u32 Size;
        u32 Value;
        u32 ReturnLength;
    };
    static_assert(sizeof(PsAttribute32) == 16);

    std::u16string image_nt;
    u32 client_id_addr = 0;
    u32 image_info_addr = 0;
    u32 teb_out_addr = 0;
    std::shared_ptr<Object> token;
    std::vector<u32> inherit_list;
    bool listed = false;
    u32 error_mode = process().cell ? process().cell->kept.error_mode : 1u;

    if (al_addr && readable32(al_addr, 4)) {
        u32 total = 0;
        std::memcpy(&total, reinterpret_cast<const void*>(static_cast<uintptr_t>(al_addr)), 4);
        if (total >= 4 && total <= 0x4000u && readable32(al_addr, total)) {
            for (u32 off = 4; off + sizeof(PsAttribute32) <= total; off += sizeof(PsAttribute32)) {
                PsAttribute32 attr{};
                std::memcpy(&attr, reinterpret_cast<const void*>(static_cast<uintptr_t>(al_addr + off)), sizeof(attr));
                switch (attr.Attribute & 0xFFFFu) {
                    case kPsAttrImageName:
                        if (attr.Value && attr.Size && !(attr.Size & 1u) && readable32(attr.Value, attr.Size)) {
                            image_nt.assign(reinterpret_cast<const char16_t*>(static_cast<uintptr_t>(attr.Value)), attr.Size / 2);
                        }
                        break;
                    case kPsAttrToken:
                        token = handles().get(attr.Value);
                        if (token && token->type != ObjType::Token) token = nullptr;
                        break;
                    case kPsAttrClientId:
                        if (attr.Size >= sizeof(ClientId32)) client_id_addr = attr.Value;
                        break;
                    case kPsAttrImageInfo:
                        if (attr.Size >= 0x30u) image_info_addr = attr.Value;
                        break;
                    case kPsAttrTebAddress:
                        if (attr.Size >= 4) teb_out_addr = attr.Value;
                        break;
                    case kPsAttrErrorMode:
                        if (attr.Size >= 4 && readable32(attr.Value, 4)) {
                            std::memcpy(&error_mode, reinterpret_cast<const void*>(static_cast<uintptr_t>(attr.Value)), 4);
                        }
                        break;
                    case kPsAttrHandleList:
                        listed = true;
                        for (u32 k = 0; k + 4 <= attr.Size; k += 4) {
                            if (readable32(attr.Value + k, 4)) {
                                u32 hv = 0;
                                std::memcpy(&hv, reinterpret_cast<const void*>(static_cast<uintptr_t>(attr.Value + k)), 4);
                                inherit_list.push_back(hv);
                            }
                        }
                        break;
                    default:
                        break;
                }
            }
        }
    }
    while (!image_nt.empty() && image_nt.back() == 0) image_nt.pop_back();

    u32 pp_flags = 0;
    std::memcpy(&pp_flags, reinterpret_cast<const void*>(static_cast<uintptr_t>(pp_addr + offsetof(RtlUserProcessParameters32, Flags))), 4);
    const bool normalized = (pp_flags & 1u) != 0;
    if (image_nt.empty()) image_nt = read_ustr32(pp_addr, offsetof(RtlUserProcessParameters32, ImagePathName), normalized);
    if (image_nt.empty()) return st::INVALID_PARAMETER;
    if (image_nt.size() > 2 && image_nt[1] == u':') image_nt = dos_to_nt(image_nt);

    auto set_ci_state = [&](u32 state) {
        if (ci_addr && writable32(ci_addr, 8)) {
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(ci_addr + 4)), &state, 4);
        }
    };

    NTSTATUS s = st::SUCCESS;
    auto sec = open_image_section(image_nt, s);
    if (!sec) {
        set_ci_state(s == 0xC000012Fu || s == st::INVALID_IMAGE_FORMAT ? kPsCreateFailExeFormat : kPsCreateFailOnFileOpen);
        PN_INFO("[wp81-spawn] cannot open %s: 0x%08x", narrow(image_nt).c_str(), s);
        return s;
    }
    if (sec->img.machine != IMAGE_FILE_MACHINE_ARMNT) {
        set_ci_state(kPsCreateFailExeFormat);
        PN_INFO("[wp81-spawn] %s is not ARMNT (0x%04x)", narrow(image_nt).c_str(), sec->img.machine);
        return st::INVALID_IMAGE_FORMAT;
    }

    if (!paccess) paccess = 0x1FFFFFu;
    if (!taccess) taccess = 0x1FFFFFu;

    BootSpec spec;
    spec.child = true;
    spec.parent_pid = process().pid;
    spec.error_mode = error_mode;
    spec.suspended = (tflags & 1u) != 0;
    spec.token = token_state(token ? token.get() : process_token().get());
    spec.image = image_nt.rfind(u"\\??\\", 0) == 0 ? image_nt.substr(4) : image_nt;
    spec.cmdline = read_ustr32(pp_addr, offsetof(RtlUserProcessParameters32, CommandLine), normalized);
    if (spec.cmdline.empty()) spec.cmdline = spec.image;
    spec.cwd = read_ustr32(pp_addr, offsetof(RtlUserProcessParameters32, CurrentDirectoryDosPath), normalized);
    spec.dll_path = read_ustr32(pp_addr, offsetof(RtlUserProcessParameters32, DllPath), normalized);
    spec.title = read_ustr32(pp_addr, offsetof(RtlUserProcessParameters32, WindowTitle), normalized);
    spec.desktop = read_ustr32(pp_addr, offsetof(RtlUserProcessParameters32, DesktopInfo), normalized);
    spec.shell_info = read_ustr32(pp_addr, offsetof(RtlUserProcessParameters32, ShellInfo), normalized);
    spec.process_flags = pflags;

    auto read_pp_u32 = [&](u32 off) -> u32 {
        u32 v = 0;
        if (readable32(pp_addr + off, 4)) {
            std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(pp_addr + off)), 4);
        }
        return v;
    };
    spec.std_in = read_pp_u32(offsetof(RtlUserProcessParameters32, StandardInput));
    spec.std_out = read_pp_u32(offsetof(RtlUserProcessParameters32, StandardOutput));
    spec.std_err = read_pp_u32(offsetof(RtlUserProcessParameters32, StandardError));
    spec.console = read_pp_u32(offsetof(RtlUserProcessParameters32, ConsoleHandle));

    const u32 env32_raw = read_pp_u32(offsetof(RtlUserProcessParameters32, Environment));
    if (env32_raw) {
        const u32 env32 = normalized ? env32_raw : (pp_addr + env32_raw);
        u32 env_bytes = read_pp_u32(0x290u);
        if (!env_bytes && readable32(env32, 4)) {
            u32 cur = env32;
            while (cur + 4 <= kWp81MaxUserAddress && readable32(cur, 4)) {
                u16 c0 = 0, c1 = 0;
                std::memcpy(&c0, reinterpret_cast<const void*>(static_cast<uintptr_t>(cur)), 2);
                std::memcpy(&c1, reinterpret_cast<const void*>(static_cast<uintptr_t>(cur + 2)), 2);
                cur += 2;
                if (c0 == 0 && c1 == 0) { cur += 2; break; }
                if (cur - env32 > 0x10000u) break;
            }
            env_bytes = cur - env32;
        }
        if (env_bytes > 0 && env_bytes <= 0x20000u && readable32(env32, env_bytes)) {
            spec.environment.assign(reinterpret_cast<const char16_t*>(static_cast<uintptr_t>(env32)), env_bytes / 2);
        }
    }

    budget::Place place(image_nt);
    if (!place) return st::INSUFFICIENT_RESOURCES;

    std::vector<int> fds = {0, 1, 2, -1};
    std::vector<int> owned;
    std::vector<u64> seen;
    auto pass = [&](u64 value) {
        if (!value || value >= 0xFFFFFFF0ull || std::find(seen.begin(), seen.end(), value) != seen.end()) return;
        seen.push_back(value);
        HandleEntry e;
        if (!handles().entry(value, e)) return;
        SpecHandle h;
        h.value = value;
        h.access = e.access;
        h.attributes = e.attributes;
        std::vector<int> own;
        if (!ke::encode_object(e.obj, h, own)) return;
        for (int d : own) {
            h.fd = static_cast<int>(fds.size()) - kChildFirstInheritedFd;
            owned.push_back(d);
            fds.push_back(d);
        }
        spec.handles.push_back(std::move(h));
    };
    if (pflags & kInheritHandles) {
        for (const auto& [value, e] : handles().snapshot()) {
            if (e.attributes & kObjInherit) {
                if (!listed || std::find(inherit_list.begin(), inherit_list.end(), static_cast<u32>(value)) != inherit_list.end()) {
                    pass(value);
                }
            }
        }
    }
    pass(spec.std_in);
    pass(spec.std_out);
    pass(spec.std_err);
    pass(spec.console);

    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        for (int d : owned) ::close(d);
        return st::INSUFFICIENT_RESOURCES;
    }
    fds[kChildCtlFd] = sv[1];
    const int pid = spawn_child(fds);
    place.used();
    ::close(sv[1]);
    for (int d : owned) ::close(d);
    if (pid <= 0) {
        ::close(sv[0]);
        return st::INSUFFICIENT_RESOURCES;
    }

    const int ctl = sv[0];
    std::string data = encode_spec(spec);
    const u32 len = static_cast<u32>(data.size());
    data.insert(0, reinterpret_cast<const char*>(&len), sizeof(len));
    bool ok = (::send(ctl, data.data(), data.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(data.size()));
    ReadyMsg ready{};
    size_t got = 0;
    while (ok && got < sizeof(ready)) {
        pollfd p{ctl, POLLIN, 0};
        const int pr = ::poll(&p, 1, 30000);
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) { ok = false; break; }
        const ssize_t n = ::read(ctl, reinterpret_cast<char*>(&ready) + got, sizeof(ready) - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        got += static_cast<size_t>(n);
    }
    if (!ok || ready.magic != ReadyMsg().magic) {
        kill_at_boundary(pid);
        ::close(ctl);
        PN_INFO("[wp81-spawn] child %d for %s failed startup handshake", pid, narrow(image_nt).c_str());
        return 0xC0000142u;
    }

    auto proc = std::make_shared<Process>();
    proc->remote = true;
    proc->host_pid = pid;
    proc->pid = static_cast<u64>(pid) * 8;
    proc->peb = ready.peb;
    proc->params = ready.params;
    proc->peb32 = ready.peb;
    proc->params32 = ready.params;
    proc->main_tid = ready.tid;
    proc->image_path = image_nt;
    proc->command_line = spec.cmdline;
    proc->ctl = ctl;
    proc->image = image_information(sec->img);
    proc->image.TransferAddress = sec->img.image_base + sec->img.entry_rva;
    ke::adopt_process(proc->pid, proc);

    auto th = std::make_shared<Thread>();
    th->tid = ready.tid;
    th->remote = proc;

    const u64 hp = handles().insert(proc, paccess);
    const u64 ht = handles().insert(th, taccess);
    if (p_out_addr && writable32(p_out_addr, 4)) {
        const u32 h32 = static_cast<u32>(hp);
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(p_out_addr)), &h32, 4);
    }
    if (t_out_addr && writable32(t_out_addr, 4)) {
        const u32 h32 = static_cast<u32>(ht);
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(t_out_addr)), &h32, 4);
    }
    if (client_id_addr && writable32(client_id_addr, sizeof(ClientId32))) {
        ClientId32 cid{static_cast<u32>(proc->pid), static_cast<u32>(th->tid)};
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(client_id_addr)), &cid, sizeof(cid));
    }
    if (image_info_addr && writable32(image_info_addr, 0x30u)) {
        struct SecImg32 {
            u32 TransferAddress, ZeroBits, MaximumStackSize, CommittedStackSize, SubSystemType;
            u16 SubSystemMinorVersion, SubSystemMajorVersion, MinorOperatingSystemVersion, MajorOperatingSystemVersion;
            u16 ImageCharacteristics, DllCharacteristics, Machine;
            u8 ImageContainsCode, ImageFlags;
            u32 LoaderFlags, ImageFileSize, CheckSum;
        };
        static_assert(sizeof(SecImg32) == 0x30u);
        SecImg32 si{};
        si.TransferAddress = static_cast<u32>(sec->img.image_base + sec->img.entry_rva);
        si.MaximumStackSize = static_cast<u32>(sec->img.stack_reserve);
        si.CommittedStackSize = static_cast<u32>(sec->img.stack_commit);
        si.SubSystemType = sec->img.subsystem;
        si.SubSystemMinorVersion = sec->img.subsystem_minor;
        si.SubSystemMajorVersion = sec->img.subsystem_major;
        si.MinorOperatingSystemVersion = sec->img.os_minor;
        si.MajorOperatingSystemVersion = sec->img.os_major;
        si.ImageCharacteristics = sec->img.characteristics;
        si.DllCharacteristics = sec->img.dll_characteristics;
        si.Machine = sec->img.machine;
        si.ImageContainsCode = 1;
        si.ImageFileSize = sec->img.size_of_image;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(image_info_addr)), &si, sizeof(si));
    }
    if (teb_out_addr && writable32(teb_out_addr, 4)) {
        const u32 zero = 0;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(teb_out_addr)), &zero, 4);
    }
    if (ci_addr && writable32(ci_addr, 0x34u)) {
        set_ci_state(kPsCreateSuccess);
        std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(ci_addr + 8)), 0, 0x2Cu);
        const u64 p_nat = ready.params;
        const u64 peb_nat = ready.peb;
        const u32 cur_flags = 1u;
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(ci_addr + 0x18)), &p_nat, 8);
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(ci_addr + 0x24)), &cur_flags, 4);
        std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(ci_addr + 0x28)), &peb_nat, 8);
    }

    std::thread(reap_wp81_child, proc, th).detach();
    let_go_wp81(*proc);

    const std::string base = basename_narrow(spec.image);
    PN_INFO("[wp81-spawn] started %s as child host_pid=%d win_pid=%llu suspended=%d cmd=\"%s\"",
            base.c_str(), pid, static_cast<unsigned long long>(proc->pid), spec.suspended ? 1 : 0, narrow(spec.cmdline).c_str());
    char note[96];
    std::snprintf(note, sizeof(note), "SPAWNED %s (PID %d)", base.c_str(), pid);
    notify_boot_status("WP8.1 MULTI-PROCESS", note);
    return st::SUCCESS;
}

bool spawn_wp81_direct(const std::u16string& nt_img, const std::u16string& cmdline, int* pid_out = nullptr) {
    if (!g_zygote_ready.load(std::memory_order_acquire)) {
        PN_INFO("[wp81-boot] zygote not ready for %s", narrow(nt_img).c_str());
        return false;
    }
    ResolvedPath rp{};
    if (!nt_success(resolve_nt_path(nt_img, rp)) || !rp.exists) {
        PN_INFO("[wp81-boot] image not found: %s", narrow(nt_img).c_str());
        return false;
    }
    ImageInfo img{};
    int fd = ::open(rp.host.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        read_image_info(fd, img);
        ::close(fd);
    }
    BootSpec spec{};
    spec.child = true;
    spec.image = nt_img;
    spec.cmdline = cmdline.empty() ? nt_img : cmdline;
    spec.cwd = u"C:\\Windows\\System32";
    spec.token = system_token_state();
    spec.parent_pid = process().pid;

    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        return false;
    }
    std::vector<int> fds = {0, 1, 2, sv[1]};
    const int pid = spawn_child(fds);
    ::close(sv[1]);
    if (pid <= 0) {
        ::close(sv[0]);
        return false;
    }
    const int ctl = sv[0];
    std::string data = encode_spec(spec);
    const u32 len = static_cast<u32>(data.size());
    data.insert(0, reinterpret_cast<const char*>(&len), sizeof(len));
    bool ok = (::send(ctl, data.data(), data.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(data.size()));
    ReadyMsg ready{};
    size_t got = 0;
    while (ok && got < sizeof(ready)) {
        pollfd p{ctl, POLLIN, 0};
        const int pr = ::poll(&p, 1, 30000);
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) { ok = false; break; }
        const ssize_t n = ::read(ctl, reinterpret_cast<char*>(&ready) + got, sizeof(ready) - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        got += static_cast<size_t>(n);
    }
    if (!ok || ready.magic != ReadyMsg().magic) {
        kill_at_boundary(pid);
        ::close(ctl);
        PN_INFO("[wp81-boot] child %d for %s failed startup handshake", pid, narrow(nt_img).c_str());
        return false;
    }
    auto proc = std::make_shared<Process>();
    proc->remote = true;
    proc->host_pid = pid;
    proc->pid = static_cast<u64>(pid) * 8;
    proc->peb = ready.peb;
    proc->params = ready.params;
    proc->peb32 = ready.peb;
    proc->params32 = ready.params;
    proc->main_tid = ready.tid;
    proc->image_path = nt_img;
    proc->command_line = spec.cmdline;
    proc->ctl = ctl;
    proc->image = image_information(img);
    proc->image.TransferAddress = img.image_base + img.entry_rva;
    ke::adopt_process(proc->pid, proc);

    auto th = std::make_shared<Thread>();
    th->tid = ready.tid;
    th->remote = proc;

    std::thread(reap_wp81_child, proc, th).detach();
    let_go_wp81(*proc);
    if (pid_out) *pid_out = pid;
    PN_INFO("[wp81-boot] spawned %s (host_pid=%d win_pid=%llu)",
            basename_narrow(nt_img).c_str(), pid, static_cast<unsigned long long>(proc->pid));
    return true;
}

[[noreturn]] void boot_wp81_child(const std::string& root_dir, const BootSpec& spec,
                                  const std::vector<std::string>& kernel_args) {
    set_active(true);
    ::setenv("POCKETNT_SECURITY", "log", 0);
    clear_stop();
    install_crash_handler();
    {
        struct sigaction sa{};
        sa.sa_handler = [](int) { request_stop(); };
        sa.sa_flags = 0;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM, &sa, nullptr);
    }
    // CRITICAL: fork grandchild zygote BEFORE init_pocketnt_for_wp81 or any thread creation.
    if (!kernel_args.empty()) {
        spawn_init(kernel_args);
        g_zygote_ready.store(true, std::memory_order_release);
    }
    init_pocketnt_for_wp81(root_dir, spec.parent_pid, spec.token, false);
    install_inherited_wp81(spec);

    RootInfo info = detect_root(root_dir);
    if (!info.is_wp81) {
        child_report_exit(10);
        ke::detach(10);
        _exit(10);
    }
    const u32 build = info.build ? info.build : kDefaultBuild;
    setup_wp81_kusd(build);
    init_wp81_csr(build, true);
    seed_wp81_profiles(root_dir);

    u32 ntdll_base = 0;
    u64 ldr_init_thunk = 0;
    u64 rtl_user_thread_start = 0;
    if (!info.ntdll_path.empty()) {
        ImageInfo ntdll_img{};
        if (nt_success(map_pe32_armnt(info.ntdll_path, ntdll_base, ntdll_img))) {
            bind_syscalls_arm32(ntdll_base, "ntdll.dll");
            ldr_init_thunk = pe_export(ntdll_base, "LdrInitializeThunk");
            rtl_user_thread_start = pe_export(ntdll_base, "RtlUserThreadStart");
        }
    }

    const std::u16string nt_img = spec.image.rfind(u"\\??\\", 0) == 0 ? spec.image : dos_to_nt(spec.image);
    ResolvedPath rp{};
    if (!nt_success(resolve_nt_path(nt_img, rp)) || !rp.exists) {
        PN_INFO("[wp81-child] image not found: %s", narrow(nt_img).c_str());
        child_report_exit(0xC0000034u);
        ke::detach(0xC0000034u);
        _exit(11);
    }

    u32 exe_base = 0;
    ImageInfo exe_img{};
    NTSTATUS s = map_pe32_armnt(rp.host, exe_base, exe_img);
    if (!nt_success(s)) {
        PN_INFO("[wp81-child] failed to map %s: 0x%08x", rp.host.c_str(), s);
        child_report_exit(s);
        ke::detach(s);
        _exit(12);
    }

    u32 peb32 = 0, teb32 = 0, stack_top = 0;
    s = setup_peb_teb_32(exe_base, exe_img, build, nt_img, spec.cmdline.empty() ? spec.image : spec.cmdline,
                         peb32, teb32, stack_top, root_dir, spec.cwd, spec.environment,
                         static_cast<u32>(spec.std_in), static_cast<u32>(spec.std_out),
                         static_cast<u32>(spec.std_err), static_cast<u32>(spec.console));
    if (!nt_success(s)) {
        child_report_exit(s);
        ke::detach(s);
        _exit(13);
    }

    u32 params32 = 0;
    std::memcpy(&params32, reinterpret_cast<const void*>(static_cast<uintptr_t>(peb32 + offsetof(Peb32, ProcessParameters))), 4);
    process().peb = peb32;
    process().peb32 = peb32;
    process().params = params32;
    process().params32 = params32;
    process().image_base = exe_base;
    process().image_path = nt_img;
    prepare_accounts(process().image_path);
    process().command_line = spec.cmdline.empty() ? spec.image : spec.cmdline;
    process().image = image_information(exe_img);
    process().image.TransferAddress = exe_base + exe_img.entry_rva;
    if (t_self) {
        t_self->teb = teb32;
        t_self->suspend_count = spec.suspended ? 1u : 0u;
        process().main_tid = t_self->tid;
    }
    set_runtime_entry_info(ntdll_base, static_cast<u32>(ldr_init_thunk), static_cast<u32>(rtl_user_thread_start), peb32);
    ke::start();
    child_report_ready(peb32, params32, t_self ? t_self->tid : 0);
    child_wait_go();

    if (t_self && t_self->suspend_count > 0) {
        std::unique_lock lk(wait_mutex());
        wait_cv().wait(lk, [&] { return t_self->suspend_count == 0 || process().exiting; });
    }

    Arm32State st{};
    st.tpidrurw = teb32;
    st.peb32 = peb32;
    st.teb32 = teb32;
    if (ldr_init_thunk && rtl_user_thread_start) {
        const u32 ctx_addr = (stack_top - 0x200u) & ~7u;
        auto* ctx = reinterpret_cast<u32*>(static_cast<uintptr_t>(ctx_addr));
        std::memset(ctx, 0, 0x1A0u);
        ctx[0] = 0x00200007u;
        ctx[1] = (exe_base + exe_img.entry_rva) | 1u;
        ctx[2] = peb32;
        ctx[14] = stack_top;
        ctx[16] = static_cast<u32>(rtl_user_thread_start) | 1u;
        ctx[17] = 0x30u;
        st.r[0] = ctx_addr;
        st.r[1] = ntdll_base;
        st.r[2] = 0;
        st.r[13] = ctx_addr;
        st.r[15] = static_cast<u32>(ldr_init_thunk) | 1u;
    } else {
        st.r[0] = peb32;
        st.r[13] = stack_top;
        st.r[15] = (exe_base + exe_img.entry_rva) | 1u;
    }

    PN_INFO("[wp81-child] starting %s (pid=%d entry=0x%08x)", basename_narrow(nt_img).c_str(), getpid(), exe_base + exe_img.entry_rva);
    const int rc = run_arm32_loop(st, 0);
    if (rc == 0 && !st.process_terminated && !stop_requested()) {
        const int rem = g_live_wp81_threads.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (rem > 0) {
            PN_INFO("[wp81-child] %s main thread exited; waiting for %d worker thread(s)",
                    basename_narrow(nt_img).c_str(), rem);
            while (g_live_wp81_threads.load(std::memory_order_acquire) > 0 && !stop_requested()) {
                ::usleep(50'000);
            }
        }
    }
    dump_syscall32_summary();
    child_report_exit(st.exit_status);
    ke::detach(st.exit_status);
    std::fflush(stdout);
    std::fflush(stderr);
    _exit(rc);
}

int probe_pe(const std::string& root_dir, const std::string& pe_path, const std::vector<std::string>& args) {
    set_active(true);
    clear_stop();
    install_crash_handler();
    {
        struct sigaction sa{};
        sa.sa_handler = [](int) { request_stop(); };
        sa.sa_flags = 0;  // No SA_RESTART so blocking syscalls wake with EINTR on timeout SIGTERM.
        sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM, &sa, nullptr);
    }
    init_pocketnt_for_wp81(root_dir, 0, 0, false);
    RootInfo info = detect_root(root_dir);
    const u32 build = info.build ? info.build : kDefaultBuild;
    setup_wp81_kusd(build);
    const bool is_csrss = (basename_narrow(widen(pe_path)).find("csrss") != std::string::npos) ||
                          (basename_narrow(widen(pe_path)).find("CSRSS") != std::string::npos);
    init_wp81_csr(build, !is_csrss);

    u32 ntdll_base = 0;
    u64 ldr_init_thunk = 0;
    u64 rtl_user_thread_start = 0;
    if (!info.ntdll_path.empty()) {
        ImageInfo ntdll_img{};
        if (nt_success(map_pe32_armnt(info.ntdll_path, ntdll_base, ntdll_img))) {
            bind_syscalls_arm32(ntdll_base, "ntdll.dll");
            ldr_init_thunk = pe_export(ntdll_base, "LdrInitializeThunk");
            rtl_user_thread_start = pe_export(ntdll_base, "RtlUserThreadStart");
        }
    }

    u32 exe_base = 0;
    ImageInfo exe_img{};
    NTSTATUS s = map_pe32_armnt(pe_path, exe_base, exe_img);
    if (!nt_success(s)) {
        PN_INFO("[wp81] probe failed to map %s: 0x%08x", pe_path.c_str(), s);
        return 1;
    }

    const std::u16string dos_img = host_to_dos(pe_path);
    const std::u16string nt_img = dos_img.empty() ? widen(pe_path) : dos_to_nt(dos_img);
    std::u16string cmd_w = dos_img.empty() ? widen(pe_path) : dos_img;
    for (const auto& a : args) {
        cmd_w += u" ";
        cmd_w += widen(a);
    }

    u32 peb32 = 0, teb32 = 0, stack_top = 0;
    s = setup_peb_teb_32(exe_base, exe_img, build, nt_img, cmd_w, peb32, teb32, stack_top, root_dir);
    if (!nt_success(s)) {
        PN_INFO("[wp81] failed to initialize PEB32/TEB32: 0x%08x", s);
        return 1;
    }
    process().peb = peb32;
    process().peb32 = peb32;
    process().image_base = exe_base;
    process().image_path = nt_img;
    process().command_line = cmd_w;
    if (t_self) t_self->teb = teb32;
    set_runtime_entry_info(ntdll_base, static_cast<u32>(ldr_init_thunk), static_cast<u32>(rtl_user_thread_start), peb32);
    ke::start();

    Arm32State st{};
    st.tpidrurw = teb32;
    st.peb32 = peb32;
    st.teb32 = teb32;
    if (ldr_init_thunk && rtl_user_thread_start) {
        const u32 ctx_addr = (stack_top - 0x200u) & ~7u;
        auto* ctx = reinterpret_cast<u32*>(static_cast<uintptr_t>(ctx_addr));
        std::memset(ctx, 0, 0x1A0u);
        ctx[0] = 0x00200007u;
        ctx[1] = (exe_base + exe_img.entry_rva) | 1u;
        ctx[2] = peb32;
        ctx[14] = stack_top;
        ctx[16] = static_cast<u32>(rtl_user_thread_start) | 1u;
        ctx[17] = 0x30u;
        st.r[0] = ctx_addr;
        st.r[1] = ntdll_base;
        st.r[2] = 0;
        st.r[13] = ctx_addr;
        st.r[15] = static_cast<u32>(ldr_init_thunk) | 1u;
    } else {
        st.r[0] = peb32;
        st.r[13] = stack_top;
        st.r[15] = (exe_base + exe_img.entry_rva) | 1u;
    }

    PN_INFO("[wp81] probing %s entry=0x%08x via LDR=0x%08x (NT %u.%u.%u)",
            pe_path.c_str(), exe_base + exe_img.entry_rva, static_cast<u32>(ldr_init_thunk),
            kNtMajorWp81, kNtMinorWp81, build);
    const int rc = run_arm32_loop(st, 50000);
    if (rc == 0 && !st.process_terminated && !stop_requested()) {
        const int rem = g_live_wp81_threads.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (rem > 0) {
            PN_INFO("[wp81] main thread exited; waiting for %d worker thread(s)", rem);
            while (g_live_wp81_threads.load(std::memory_order_acquire) > 0 && !stop_requested()) {
                ::usleep(50'000);
            }
        }
    }
    dump_syscall32_summary();
    std::fflush(stdout);
    std::fflush(stderr);
    _exit(rc);
}

[[noreturn]] void boot_wp81(const std::string& root_dir, const BootSpec& /*spec*/,
                            const std::string& session_socket,
                            const std::vector<std::string>& kernel_args) {
    set_active(true);
    ::setenv("POCKETNT_SECURITY", "log", 0);
    clear_stop();
    install_crash_handler();
    {
        struct sigaction sa{};
        sa.sa_handler = [](int) { request_stop(); };
        sa.sa_flags = 0;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM, &sa, nullptr);
    }

    // CRITICAL: initialize the local shared session and fork the zygote BEFORE starting
    // BootDisplay or any background threads!
    cleanup_shadow_system32(root_dir);
    if (!kernel_args.empty()) spawn_init(kernel_args);
    init_pocketnt_for_wp81(root_dir, 0, 0, !kernel_args.empty());

    BootDisplay fb;
    const bool has_fb = fb.start(session_socket, 1080, 1920);
    std::vector<std::string> log_lines;
    std::mutex log_mu;
    auto push_line = [&](const std::string& headline, const std::string& line) {
        PN_INFO("[wp81] %s", line.c_str());
        if (session_socket.empty()) {
            std::fprintf(stderr, "[wp81] %s\n", line.c_str());
            std::fflush(stderr);
        }
        std::vector<std::string> snapshot;
        {
            std::lock_guard<std::mutex> lk(log_mu);
            log_lines.push_back(line);
            if (log_lines.size() > 20) log_lines.erase(log_lines.begin());
            snapshot = log_lines;
        }
        if (has_fb) fb.set_status(headline, snapshot);
    };

    static std::mutex s_hook_mu;
    static std::function<void(const char*, const char*)> s_hook_fn;
    {
        std::lock_guard<std::mutex> lk(s_hook_mu);
        s_hook_fn = [&](const char* h, const char* l) { push_line(h, l); };
    }
    set_status_hook([](const char* h, const char* l) {
        std::lock_guard<std::mutex> lk(s_hook_mu);
        if (s_hook_fn) s_hook_fn(h, l);
    });
    auto clear_hook = [&]() {
        set_status_hook(nullptr);
        std::lock_guard<std::mutex> lk(s_hook_mu);
        s_hook_fn = nullptr;
    };

    push_line("INIT POCKETNT SUBSYSTEMS", "SESSION & MULTI-PROC ZYGOTE READY");

    RootInfo info = detect_root(root_dir);
    push_line("NT 6.3 ARM32 NATIVE BOOT", "ROOT: " + root_dir);
    char hdr[96];
    std::snprintf(hdr, sizeof(hdr), "MACHINE: 0x%04X  OS: %u.%u.%u", info.machine, info.os_major, info.os_minor, info.build);
    push_line("NT 6.3 ARM32 NATIVE BOOT", hdr);

    if (!info.is_wp81) {
        push_line("NO WP8.1 MAINOS DETECTED", "EXPECTED ARMNT 0x01C4 NT 6.3");
        push_line("NO WP8.1 MAINOS DETECTED", "IMPORT A LUMIA .FFU IMAGE");
        clear_hook();
        if (has_fb) fb.wait_until_shutdown();
        _exit(10);
    }

    const u32 build = info.build ? info.build : kDefaultBuild;
    setup_wp81_kusd(build);
    init_wp81_csr(build, true);
    seed_wp81_profiles(root_dir);

    auto has_port = [](const char16_t* name) -> bool {
        ke::Guard g;
        return ke::find_name(name) != nullptr;
    };

    bool have_db = false;
    {
        RegistryLock lk;
        have_db = security_database_exists();
    }
    if (!have_db) {
        PN_INFO("[wp81-boot] first-boot accounts init: running lsass.exe to build SECURITY/SAM");
        push_line("WP8.1 FIRST-BOOT SETUP", "INITIALIZING SECURITY/SAM DATABASE");
        int acct_pid = 0;
        spawn_wp81_direct(u"\\??\\C:\\Windows\\System32\\lsass.exe", u"lsass.exe", &acct_pid);
        if (acct_pid > 0) {
            for (int t = 0; t < 100 && !fb.shutdown_requested() && !stop_requested(); ++t) {
                if (!ke::present(acct_pid)) break;
                ::usleep(250'000);
            }
            if (ke::present(acct_pid)) {
                PN_INFO("[wp81-boot] accounts init timed out (pid=%d); ending before wininit", acct_pid);
                ke::end_process(acct_pid, 0);
                for (int t = 0; t < 20 && ke::present(acct_pid); ++t) ::usleep(100'000);
            }
        }
        {
            RegistryLock lk;
            have_db = security_database_exists();
        }
        PN_INFO("[wp81-boot] accounts init finished (db_exists=%d)", have_db ? 1 : 0);
    }
    win32k::display().accounts = win32k::kAccountsReady;
    {
        RegistryLock lk;
        std::shared_ptr<RegNode> ap_params;
        if (nt_success(reg_open(u"\\REGISTRY\\MACHINE\\SYSTEM\\ControlSet001\\services\\AccountProvSvc\\Parameters", false, ap_params))) {
            const u8 zero[4] = {0, 0, 0, 0};
            reg_set_value(*ap_params, u"FailureCount", reg::REG_DWORD, zero, sizeof(zero));
        }

        // WP8.1 first-boot SECURITY DB init only populates Administrators (S-1-5-32-544).
        // AccountProvSvc creates DefApps in Users (S-1-5-32-545) and calls LogonUserExExW with
        // LOGON32_LOGON_INTERACTIVE, so ensure Users has POLICY_MODE_INTERACTIVE (ActSysAc |= 1).
        std::shared_ptr<RegNode> accts;
        if (nt_success(reg_open(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts", false, accts))) {
            reg_load(*accts);
            std::string kids_str;
            for (const auto& k : accts->kids) {
                if (k->deleted) continue;
                if (!kids_str.empty()) kids_str += ", ";
                kids_str += narrow(k->name);
            }
            PN_INFO("[wp81-boot] SECURITY\\Policy\\Accounts kids: %s", kids_str.c_str());

            std::shared_ptr<RegNode> admins, admins_sd, admins_sid;
            if (nt_success(reg_open(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-544", false, admins))) {
                reg_load(*admins);
                std::string akids;
                for (const auto& k : admins->kids) {
                    if (k->deleted) continue;
                    if (!akids.empty()) akids += ", ";
                    akids += narrow(k->name);
                }
                u32 adm_act = 0;
                size_t adm_act_sz = 0;
                std::shared_ptr<RegNode> adm_act_node;
                if (nt_success(reg_open(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-544\\ActSysAc", false, adm_act_node))) {
                    if (const RegValue* av = reg_value(*adm_act_node, u"")) {
                        adm_act_sz = av->data.size();
                        if (adm_act_sz >= 4) std::memcpy(&adm_act, av->data.data(), 4);
                    }
                }
                PN_INFO("[wp81-boot] S-1-5-32-544 kids: %s (ActSysAc sz=%zu val=0x%08x)",
                        akids.c_str(), adm_act_sz, adm_act);
                reg_open(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-544\\SecDesc", false, admins_sd);
                reg_open(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-544\\Sid", false, admins_sid);
            }

            std::shared_ptr<RegNode> users_node, act_node;
            bool made = false;
            if (nt_success(reg_create(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-545", 0, u"", users_node, made)) &&
                nt_success(reg_create(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-545\\ActSysAc", 0, u"", act_node, made))) {
                u32 mask = 0;
                if (const RegValue* v = reg_value(*act_node, u""); v && v->data.size() >= 4) {
                    std::memcpy(&mask, v->data.data(), 4);
                }
                if ((mask & 1u) == 0u) {
                    mask |= 1u;  // POLICY_MODE_INTERACTIVE (SeInteractiveLogonRight)
                    reg_set_value(*act_node, u"", reg::REG_NONE, reinterpret_cast<const u8*>(&mask), 4);
                }
                std::shared_ptr<RegNode> users_sd;
                if (!nt_success(reg_open(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-545\\SecDesc", false, users_sd)) ||
                    !reg_value(*users_sd, u"")) {
                    if (admins_sd) {
                        if (const RegValue* sdv = reg_value(*admins_sd, u""); sdv && !sdv->data.empty()) {
                            if (nt_success(reg_create(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-545\\SecDesc", 0, u"", users_sd, made))) {
                                reg_set_value(*users_sd, u"", sdv->type, sdv->data.data(), sdv->data.size());
                            }
                        }
                    }
                }
                std::shared_ptr<RegNode> users_sid;
                if (admins_sid && !nt_success(reg_open(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-545\\Sid", false, users_sid))) {
                    static constexpr u8 kUsersSid[16] = {1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 0x21, 0x02, 0, 0};
                    if (nt_success(reg_create(u"\\REGISTRY\\MACHINE\\SECURITY\\Policy\\Accounts\\S-1-5-32-545\\Sid", 0, u"", users_sid, made))) {
                        reg_set_value(*users_sid, u"", reg::REG_NONE, kUsersSid, sizeof(kUsersSid));
                    }
                }
                PN_INFO("[wp81-boot] ensured S-1-5-32-545 ActSysAc=0x%08x", mask);
            }
        }

        // Apply WinDroid v0.8.2 full.toml boot profile: trim non-essential auto-start services
        // and extend 32-bit launch timeouts so services.exe reaches SC_AutoStartComplete cleanly.
        u32 disabled_cnt = 0;
        u32 demand_cnt = 0;
        auto set_svc_start = [&](const char16_t* name, u32 start_val) -> bool {
            std::shared_ptr<RegNode> svc;
            const std::u16string path = std::u16string(u"\\REGISTRY\\MACHINE\\SYSTEM\\ControlSet001\\Services\\") + name;
            if (!nt_success(reg_open(path, false, svc))) return false;
            u32 cur = 0xFFFFFFFFu;
            if (const RegValue* v = reg_value(*svc, u"Start"); v && v->data.size() >= 4) {
                std::memcpy(&cur, v->data.data(), 4);
            }
            if (cur == start_val) return false;
            reg_set_value(*svc, u"Start", reg::REG_DWORD, reinterpret_cast<const u8*>(&start_val), 4);
            return true;
        };
        static const char16_t* const kDisabledServices[] = {
            u"bthserv", u"RILAdaptation", u"UtkService", u"CellManager", u"WifiNotifierSrvc",
            u"TrustedInstaller", u"LanmanWorkstation", u"DataCollection", u"QcShutdownSvc",
            u"InBoxPowerWDSvc", u"nGpSvc", u"NcsdPluginSvc", u"NdtkSvc", u"RemoteAtSrvc",
            u"powernotif",
        };
        static const char16_t* const kDemandServices[] = {
            u"SamSs", u"AudioEndpointBuilder", u"Audiosrv", u"PhoneAudioSrv", u"Dhcp",
            u"WLID2MSA", u"ProxySvc", u"CGSvc", u"UnistoreService", u"UserDataService",
        };
        for (const char16_t* svc_name : kDisabledServices) {
            if (set_svc_start(svc_name, 4)) ++disabled_cnt;
        }
        for (const char16_t* svc_name : kDemandServices) {
            if (set_svc_start(svc_name, 3)) ++demand_cnt;
        }
        auto set_dword = [](const char16_t* path, const char16_t* value_name, u32 val) {
            std::shared_ptr<RegNode> node;
            bool made = false;
            if (nt_success(reg_create(path, 0, u"", node, made))) {
                reg_set_value(*node, value_name, reg::REG_DWORD, reinterpret_cast<const u8*>(&val), 4);
            }
        };
        set_dword(u"\\REGISTRY\\MACHINE\\SYSTEM\\WatchdogTimers", u"EmAckTimout", 0x7530);
        set_dword(u"\\REGISTRY\\MACHINE\\SYSTEM\\WatchdogTimers", u"EmEnableWatchdog", 0x0);
        set_dword(u"\\REGISTRY\\MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\ActivateTimeout", u"", 0x9c40);
        set_dword(u"\\REGISTRY\\MACHINE\\SYSTEM\\ControlSet001\\Services\\CoreUI\\Navigation\\Timeouts", u"FirstPartyAnimation", 0x7530);
        set_dword(u"\\REGISTRY\\MACHINE\\SYSTEM\\ResourceManager", u"RebootOnLowCommit", 0x0);
        PN_INFO("[wp81-boot] WinDroid profile applied: disabled=%u demand=%u + 32-bit timeouts", disabled_cnt, demand_cnt);
    }

    push_line("WP8.1 SESSION BOOT", "LAUNCHING WININIT.EXE");
    int wininit_pid = 0;
    spawn_wp81_direct(u"\\??\\C:\\Windows\\System32\\wininit.exe", u"wininit.exe", &wininit_pid);
    if (wininit_pid > 0) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "WININIT.EXE PID=%d", wininit_pid);
        push_line("WININIT.EXE LIVE", buf);
    }

    bool saw_shutdown = false;
    bool saw_lsa = false;
    bool saw_epmapper = false;
    bool saw_coreui = false;
    bool saw_flip = false;
    bool started_mobileui = false;
    bool started_starthost = false;
    int ticks_since_start = 0;
    int ticks_since_epmapper = 0;
    int ticks_since_mobileui = 0;

    while (!fb.shutdown_requested() && !stop_requested()) {
        ::usleep(250'000);
        ++ticks_since_start;
        if (saw_epmapper) ++ticks_since_epmapper;

        if (!saw_flip && win32k::display().flips.load(std::memory_order_acquire) > 0) {
            saw_flip = true;
            PN_INFO("[wp81-scanout] FIRST NATIVE WP8.1 FRAME FLIPPED (1080x1920 flips=%u)",
                    win32k::display().flips.load(std::memory_order_acquire));
        }

        if (!saw_shutdown && has_port(u"\\RPC Control\\WindowsShutdown")) {
            saw_shutdown = true;
            push_line("WININIT.EXE READY", "PORT: \\RPC CONTROL\\WINDOWSSHUTDOWN");
        }
        if (!saw_lsa && has_port(u"\\RPC Control\\lsapolicylookup")) {
            saw_lsa = true;
            push_line("LSASS.EXE LIVE", "PORT: \\RPC CONTROL\\LSAPOLICYLOOKUP");
        }
        if (!saw_epmapper && has_port(u"\\RPC Control\\epmapper")) {
            saw_epmapper = true;
            push_line("EPMAPPER / RPCSS LIVE", "PORT: \\RPC CONTROL\\EPMAPPER");
        }
        if (!saw_coreui && has_port(u"\\BaseNamedObjects\\CoreUIRegistrar")) {
            saw_coreui = true;
            push_line("COREUIREGISTRAR LIVE", "PORT: \\BASENAMEDOBJECTS\\COREUIREGISTRAR");
        }

        if (!started_mobileui && (saw_coreui || (saw_epmapper && ticks_since_epmapper >= 240) || ticks_since_start >= 320)) {
            started_mobileui = true;
            ticks_since_mobileui = 0;
            push_line("LAUNCHING MOBILEUI.EXE",
                      saw_coreui ? "COREUIREGISTRAR READY" : (saw_epmapper ? "EPMAPPER READY" : "WARMUP TIMEOUT -> LAUNCHING"));
            int mp = 0;
            spawn_wp81_direct(u"\\??\\C:\\Windows\\System32\\MobileUI.exe", u"MobileUI.exe", &mp);
            if (mp > 0) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "MOBILEUI.EXE PID=%d", mp);
                push_line("MOBILEUI.EXE LIVE", buf);
            }
        }
        if (started_mobileui && !started_starthost) {
            ++ticks_since_mobileui;
            if (ticks_since_mobileui == 8 || ticks_since_mobileui == 40) {
                const u32 one = 1u;
                publish_wnf(0x41C61D22A3BC5075ull, &one, sizeof(one));  // WNF_OS_CRITICAL_BOOT_SERVICES_READY
                publish_wnf(0x0C900B29A3BC0875ull, &one, sizeof(one));  // WNF_DEVM_PROVISIONING_COMPLETE
                publish_wnf(0x418A063EA3BD4875ull, &one, sizeof(one));  // WNF_SHL_OOBE_PROCESS_COMPLETE
                PN_INFO("[wp81-boot] published WP8.1 shell boot WNF gates (tick=%d)", ticks_since_mobileui);
            }
            if (ticks_since_mobileui >= 240 && !saw_flip) {
                started_starthost = true;
                push_line("LAUNCHING STARTHOST.EXE", "PROGRAMS\\START\\STARTHOST.EXE");
                int sp = 0;
                spawn_wp81_direct(u"\\??\\C:\\PROGRAMS\\START\\starthost.exe", u"starthost.exe", &sp);
                if (sp > 0) {
                    char buf[96];
                    std::snprintf(buf, sizeof(buf), "STARTHOST.EXE PID=%d", sp);
                    push_line("STARTHOST.EXE LIVE", buf);
                }
            }
        }
    }

    push_line("WP8.1 SESSION STOPPING", "SHUTDOWN REQUESTED");
    clear_hook();
    if (has_fb) fb.wait_until_shutdown();
    std::fflush(stdout);
    std::fflush(stderr);
    _exit(0);
}

}  // namespace pn::wp81
