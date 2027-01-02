// The power dependency coordinator. It decides when a phone whose screen is off may sleep: services connect to its
// port, \PdcPort, to be told of the phases on the way there, to say that they still have something to do (an activation)
// or to have the network kept. Some fifty programs of the image do, and several do not start without it.
//
// When Android lets the device sleep is Android's affair, and it stops this process then without asking anybody. For
// Windows the phone is always on: everything that is asked for is granted at once and is never taken back, and there
// is no phase to tell anybody about.
//
// All messages are kPdcMessage long and start, after the port header, with what they are about:
//   a connection   {0, -, client's number, kind of client, ...}
//   a request      {what, -, ...}, whose answer is the same message with a status in place of the first argument
#include "pdc.hpp"

#include <algorithm>
#include <cstring>

#include "../log.hpp"
#include "../nt.hpp"

namespace pn {

namespace {

enum Kind : u32 { Notification, Resiliency, Activator, SuspendResume, Task, Signal, Profile, ActivatorV2, kKinds };
constexpr u32 kClients = 0x10000;  // WP8.1 assigns client IDs in the 0x400+ range

enum What : u32 { Connect = 0, Activation = 4, TaskReference = 7, ProfileReference = 9, Activate = 0xA, Renew = 0xB, Deactivate = 0xD };

// Offsets in a message
constexpr u32 kWhat = 0x28, kClient = 0x30, kClientKind = 0x34, kArgument = 0x30, kStatus = 0x30, kReason = 0x34,
              kActivation = 0x38, kRenewed = 0x40;

template <typename T>
T get(const u8* m, u32 at) {
    T v;
    std::memcpy(&v, m + at, sizeof v);
    return v;
}
template <typename T>
void set(u8* m, u32 at, T v) {
    std::memcpy(m + at, &v, sizeof v);
}

NTSTATUS count(PdcClient& p, bool more) {
    if (!more && !p.references) return st::INVALID_PARAMETER;
    p.references += more ? 1 : -1;
    return st::SUCCESS;
}

}  // namespace

bool pdc_accepts(const u8* m, size_t size, u32& kind) {
    if (size < 0x38 || size > kPdcMessage || get<u32>(m, kWhat) != Connect) {
        PN_INFO("[port] pdc_accepts refused: size=0x%zx what=%u", size, size >= 0x2C ? get<u32>(m, kWhat) : 0xFFFFFFFFu);
        return false;
    }
    kind = get<u32>(m, kClientKind);
    const u32 client = get<u32>(m, kClient);
    PN_TRACE("    power coordinator: client %x, kind %u", client, kind);
    if (client >= kClients || kind >= kKinds) {
        PN_INFO("[port] pdc_accepts out-of-range: size=0x%zx client=0x%x kind=%u", size, client, kind);
        return false;
    }
    return true;
}

bool pdc_answer(PdcClient& p, u8* m, size_t size) {
    if (size < 0x38 || size > kPdcMessage) return false;
    const u32 what = get<u32>(m, kWhat);
    auto held = [&](u64 n) { return std::find(p.activations.begin(), p.activations.end(), n); };
    switch (p.kind) {
        case Activator:
            if (what != Activation) break;
            return set<u32>(m, kStatus, st::SUCCESS), true;
        case Task:
        case Profile:
            if (what != (p.kind == Task ? TaskReference : ProfileReference)) break;
            return set<u32>(m, kStatus, count(p, get<u8>(m, kArgument))), true;
        case ActivatorV2:
            if (what == Activate && size >= 0x40) {
                const u64 n = p.activations.empty() ? 1 : p.activations.back() + 1;
                p.activations.push_back(n);
                set<u32>(m, kStatus, st::SUCCESS);
                set<u32>(m, kReason, 0);
                return set<u64>(m, kActivation, n), true;
            }
            if (what == Renew && size >= 0x48) {
                const bool known = held(get<u64>(m, kRenewed)) != p.activations.end();
                set<u32>(m, kStatus, known ? st::SUCCESS : st::INVALID_PARAMETER);
                return set<u32>(m, kReason, !known), true;
            }
            if (what == Deactivate && size >= 0x40) {
                auto it = held(get<u64>(m, kActivation));
                const bool known = it != p.activations.end();
                if (known) p.activations.erase(it);
                return set<u32>(m, kStatus, known ? st::SUCCESS : st::INVALID_PARAMETER), true;
            }
            break;
        default:  // acknowledges a phase, of which there are none
            break;
    }
    PN_INFO("[port] power coordinator: message %x from a client of kind %u", what, p.kind);
    return false;
}

}  // namespace pn
