// How lsass.exe gets at the memory of a protected process.
//
// lsass answers its clients by reading and writing their memory. A protected one gives it no such handle. Then sspicli.dll
// in the client tells the driver ksecdd.sys which piece of its memory the call is about, and lsass has the driver copy:
// only there, but with any handle to the process. services.exe needs this for each service with an account.
//
// In the same way it puts a handle of its own, the token of a logon for one, into such a client.
//
// The rules are ksecdd.sys's of 15254 (no symbols): the caller 1c00085e8, handles 1c0008d70, insert 1c000a3d8, remove 1c000a460, copy
// 1c0009c30, allocate 1c00097f8, free 1c0009ab0 and 1c0016d50, the table 1c0009e30, 1c0009fd0 and 1c000a078. The driver has
// one table for all processes; here each process keeps its own part, and lsass's kernel asks for it (RpcOp::KsecVm).
#include <sys/uio.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

#include "../ke.hpp"
#include "../log.hpp"
#include "../spawn.hpp"
#include "../syscall.hpp"
#include "../vm.hpp"
#include "../wp81/wp81.hpp"
#include "protection.hpp"
#include "token.hpp"

namespace pn {

namespace {

constexpr u32 kDuplicate = 0x390034, kAllocate = 0x39004C, kFree = 0x390050, kCopy = 0x390054,  // for lsass
              kInsert = 0x39005C, kRemove = 0x390060,                    // for protected processes
              kFreeOwn = 0x390058;                                       // LsaFreeReturnBuffer

struct Range {
    u64 begin, end;
    bool allocated;  // by lsass: only this can be freed
};
std::mutex g_mutex;
std::vector<Range> g_ranges;  // of this process

// The first range with all of these bytes in it.
std::vector<Range>::iterator find(u64 at, u64 size) {
    return std::find_if(g_ranges.begin(), g_ranges.end(), [&](const Range& r) { return at >= r.begin && at + size <= r.end; });
}

NTSTATUS insert(u64 at, u32 size, bool allocated) {
    if (at + size < at) return st::INVALID_PARAMETER;
    std::lock_guard lk(g_mutex);
    if (find(at, size) != g_ranges.end()) return st::CONFLICTING_ADDRESSES;
    g_ranges.push_back({at, at + size, allocated});
    return st::SUCCESS;
}

// Takes away the range that begins there. True if it is to be freed, too.
bool remove(u64 at) {
    std::lock_guard lk(g_mutex);
    auto r = find(at, 0);
    if (r == g_ranges.end() || r->begin != at) return false;
    const bool allocated = r->allocated;
    g_ranges.erase(r);
    return allocated;
}

NTSTATUS free_own(u64 at) {
    u64 size = 0;
    return AddressSpace::get().free(at, size, MEM_RELEASE);
}

bool is_lsass() { return process_token()->account == Account::System && upcase(process().image_path).ends_with(u":\\WINDOWS\\SYSTEM32\\LSASS.EXE"); }

static u64 expand_ksec_handle(u32 h) {
    return h >= 0xFFFFFFF0u ? static_cast<u64>(static_cast<i64>(static_cast<i32>(h))) : static_cast<u64>(h);
}

// {handle, process or 0 for the system's own table, package}: gives the process the same handle
NTSTATUS duplicate(u64 in, u32 in_len, u64 out, u32 out_len, u64& info) {
    const bool is32 = wp81::active() && in_len == 0x0C;
    if (!in || (!is32 && in_len != 0x18) || !out) return st::INVALID_PARAMETER;
    if (out_len < (is32 ? 4u : 8u)) return st::BUFFER_TOO_SMALL;
    u64 src_h = 0, proc_h = 0;
    if (is32) {
        const u32* v32 = gp<u32>(in);
        src_h = expand_ksec_handle(v32[0]);
        proc_h = expand_ksec_handle(v32[1]);
    } else {
        const u64* v = gp<u64>(in);
        src_h = v[0];
        proc_h = v[1];
    }
    if (!proc_h) return st::NOT_SUPPORTED;  // for clients that are drivers
    HandleEntry e;
    auto p = remote_process(proc_h);
    if (!p || !p->cell || !handles().entry(src_h, e)) return st::INVALID_HANDLE;
    ke::Message q, a;
    SpecHandle h;
    h.access = e.access;
    if (!ke::encode_object(e.obj, h, q.fds)) return st::NOT_SUPPORTED;
    q.op = RpcOp::GiveHandle;
    q.objects.push_back(h);
    if (!ke::call(p->host_pid, q, a)) return st::PROCESS_IS_TERMINATING;
    if (!nt_success(a.status)) return a.status;
    if (is32) {
        *gp<u32>(out) = static_cast<u32>(a.a[0]);
        info = 4;
    } else {
        *gp<u64>(out) = a.a[0];
        info = 8;
    }
    return st::SUCCESS;
}

}  // namespace

// In the client, for lsass: (code, address, size).
void answer_ksec_vm(const ke::Message& q, ke::Message& a) {
    const u64 at = q.a[1], size = q.a[2];
    a.status = st::INVALID_PARAMETER;
    switch (q.a[0]) {
        case kCopy: {
            std::lock_guard lk(g_mutex);
            a.status = at + size >= at && find(at, size) != g_ranges.end() ? st::SUCCESS : st::ACCESS_DENIED;
            break;
        }
        case kAllocate: {
            if (!protection_of(process())) break;
            u64 base = 0, bytes = size;
            VmPlacement where{};
            if (wp81::active()) where.zero_bits = 1;
            a.status = AddressSpace::get().allocate(base, bytes, MEM_COMMIT, PAGE_READWRITE, where);
            if (!nt_success(a.status)) break;
            a.status = insert(base, static_cast<u32>(size), true);
            if (!nt_success(a.status)) free_own(base);
            a.a[0] = base;
            break;
        }
        case kFree:
            if (!remove(at)) break;
            free_own(at);
            a.status = st::SUCCESS;
            break;
    }
}

// What ksec_ioctl() leaves to this file; nothing for other codes.
std::optional<NTSTATUS> ksec_vm(u32 code, u64 in, u32 in_len, u64 out, u32 out_len, u64& info) {
    const bool w81 = wp81::active();
    const u64* v = gp<u64>(in);
    const u32* v32 = gp<u32>(in);
    switch (code) {
        case kInsert:
        case kRemove:
            if (!protection_of(process()) && !is_lsass()) return std::nullopt;
            if (!in) return st::INVALID_PARAMETER;
            if (w81 && in_len == 0x08) {
                if (code == kInsert) return insert(v32[0], v32[1], false);
                remove(v32[0]);
                return st::SUCCESS;
            }
            if (in_len != 0x10) return st::INVALID_PARAMETER;
            if (code == kInsert) return insert(v[0], static_cast<u32>(v[1]), false);
            remove(v[0]);
            return st::SUCCESS;
        case kFreeOwn:
            if (!in) return st::INVALID_PARAMETER;
            if (w81 && in_len == 0x04) {
                if (!remove(v32[0])) return st::INVALID_PARAMETER;
                return free_own(v32[0]);
            }
            if (in_len != 8 || !remove(v[0])) return st::INVALID_PARAMETER;
            return free_own(v[0]);
        case kDuplicate:
        case kAllocate:
        case kFree:
        case kCopy: break;
        default: return std::nullopt;
    }
    if (!is_lsass()) return st::ACCESS_DENIED;
    if (code == kDuplicate) return duplicate(in, in_len, out, out_len, info);
    // {process, address, ...} (64-bit) or 32-bit equivalents under WP8.1
    const bool is32 = w81 && in_len == (code == kCopy ? 0x14u : 0x08u);
    if (!in || (!is32 && in_len != (code == kCopy ? 0x20u : 0x10u)) || (code == kAllocate && !out)) return st::INVALID_PARAMETER;
    if (code == kAllocate && out_len < (is32 ? 4u : 8u)) return st::BUFFER_TOO_SMALL;
    const u64 proc_h = is32 ? expand_ksec_handle(v32[0]) : v[0];
    if (!handles().get(proc_h)) return st::INVALID_HANDLE;
    auto p = remote_process(proc_h);
    if (!p || !p->cell) return st::INVALID_PARAMETER;  // lsass itself, or no process with memory
    ke::Message q, a;
    q.op = RpcOp::KsecVm;
    q.a[0] = code;
    q.a[1] = is32 ? static_cast<u64>(v32[1]) : v[1];
    if (code == kAllocate) q.a[2] = is32 ? v32[1] : static_cast<u32>(v[1]);
    if (code == kCopy) q.a[2] = is32 ? v32[3] : static_cast<u32>(v[3]);
    if (!ke::call(p->host_pid, q, a)) return st::PROCESS_IS_TERMINATING;
    if (!nt_success(a.status)) return a.status;
    if (code == kAllocate) {
        if (is32) {
            *gp<u32>(out) = static_cast<u32>(a.a[0]);
            info = 4;
        } else {
            *gp<u64>(out) = a.a[0];
            info = 8;
        }
    }
    if (code == kCopy) {  // {process, address there, address here, size, to there}
        const u32 size = is32 ? v32[3] : static_cast<u32>(v[3]);
        const u64 there_addr = is32 ? static_cast<u64>(v32[1]) : v[1];
        const u64 here_addr = is32 ? static_cast<u64>(v32[2]) : v[2];
        const bool to_there = is32 ? (v32[4] != 0) : ((v[3] >> 32) != 0);
        iovec here{gp<void>(here_addr), size}, there{reinterpret_cast<void*>(there_addr), size};
        const ssize_t n = to_there ? process_vm_writev(p->host_pid, &here, 1, &there, 1, 0) : process_vm_readv(p->host_pid, &here, 1, &there, 1, 0);
        if (n != static_cast<ssize_t>(size)) {
            PN_INFO("[ksec] %zd of %u bytes copied: %s", n, size, n < 0 ? strerror(errno) : "");
            return st::PARTIAL_COPY;
        }
    }
    return st::SUCCESS;
}

}  // namespace pn
