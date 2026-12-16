#include <sys/ioctl.h>
#include <sys/sockio.h>
#include <net/if.h>
#include <net/if_media.h>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include "interface.hpp"

namespace api = pectin::eth::iface;
using api::Operation;
static_assert(sizeof(ifreq) == 32 && sizeof(ifmediareq) == 44);
static_assert(offsetof(ifreq, ifr_mtu) == api::nameBytes);
static_assert(offsetof(ifreq, ifr_addr.sa_data) == api::addressOffset);
static_assert(api::decode(SIOCGIFMEDIA).pointerOffset == offsetof(ifmediareq, ifm_ulist));
static_assert(api::decode(SIOCGIFXMEDIA).pointerOffset == offsetof(ifmediareq, ifm_ulist));
static_assert(api::decode(SIOCSIFLLADDR).operation == Operation::Address);
static_assert(api::decode(SIOCSIFFLAGS).operation == Operation::Flags);
static_assert(api::decode(SIOCSIFMTU).operation == Operation::Mtu);
static_assert(api::decode(SIOCSIFMEDIA).operation == Operation::Acknowledge);
static_assert(api::decode(SIOCADDMULTI).operation == Operation::Acknowledge);
static_assert(api::decode(SIOCDELMULTI).operation == Operation::Acknowledge);
static_assert(api::decode(SIOCGIFMTU).operation == Operation::Delegate);
static_assert(api::decode(0xc02d6938).operation == Operation::Delegate);
static_assert(api::decode(0xc0286948).operation == Operation::Delegate);
static_assert(api::decode(0x1c02c6938ul).operation == Operation::Delegate);

static void media() {
    constexpr int advertised[] = {
        IFM_ETHER | IFM_AUTO, IFM_ETHER | IFM_NONE, IFM_ETHER | IFM_1000_T | IFM_FDX | IFM_FLOW,
        IFM_ETHER | IFM_100_TX | IFM_FDX | IFM_FLOW, IFM_ETHER | IFM_10_T | IFM_FDX
    };
    constexpr struct { unsigned long cmd; unsigned offset, width; } cases[] = {
        {SIOCGIFMEDIA, 36, 8}, {SIOCGIFXMEDIA, 36, 8}, {0xc0286938, 36, 4},
        {0xc0306938, 40, 8}, {0xc0306948, 40, 8}
    };
    for (auto c : cases) {
        const auto request = api::decode(c.cmd);
        for (int n = -1; n <= 6; ++n) {
            uint8_t bytes[49];
            memset(bytes, 0x56, sizeof bytes);
            auto *raw = bytes + 1;
            const uint64_t address = c.width == 4 ? 0x92345678ull : 0x123456789abull;
            memcpy(raw + 32, &n, 4);
            memcpy(raw + c.offset, &address, c.width);
            unsigned calls = 0;
            auto copy = [&](const void *words, uint64_t dest, size_t count) {
                ++calls;
                assert(dest == address && count == (n > 5 ? 5 : n) * sizeof(int));
                assert(!memcmp(words, advertised, count));
                return 0;
            };
            const int error = api::report(request, raw, true, {1000, true}, copy);
            assert(error == (n < 0 ? EINVAL : n > 0 && n < 5 ? E2BIG : 0));
            assert(calls == unsigned(n > 0));
            if (n < 0) continue;
            ifmediareq actual{};
            memcpy(&actual, raw, 36);
            assert(actual.ifm_status == (IFM_AVALID | IFM_ACTIVE) && !actual.ifm_mask);
            assert(actual.ifm_active == advertised[2] && actual.ifm_current == advertised[0]);
            assert(actual.ifm_count == 5 && raw[15] == 0x56 && bytes[0] == 0x56);
            assert(!memcmp(raw + c.offset, &address, c.width));
        }
    }
    const auto request = api::decode(SIOCGIFMEDIA);
    ifmediareq output{};
    auto fault = [](const void *, uint64_t, size_t) { return EFAULT; };
    assert(api::report(request, nullptr, false, {}, fault) == EINVAL);
    assert(!api::report(request, &output, false, {}, fault));
    assert(output.ifm_active == advertised[1] && output.ifm_status == IFM_AVALID);
    output.ifm_count = 1;
    assert(api::report(request, &output, true, {100, false}, fault) == E2BIG);
    assert(output.ifm_active == (IFM_ETHER | IFM_100_TX | IFM_HDX));
    int value;
    output.ifm_count = 1;
    output.ifm_ulist = &value;
    assert(api::report(request, &output, true, {10, true}, fault) == EFAULT);
    assert(output.ifm_active == (IFM_ETHER | IFM_10_T | IFM_FDX | IFM_FLOW));
}

int main() {
    media();
    ifreq req{};
    assert(!api::mtu(nullptr));
    for (int size = -1; size <= 1501; ++size) {
        req.ifr_mtu = size;
        assert(api::mtu(&req) == (size >= 68 && size <= 1500 ? unsigned(size) : 0));
    }
    for (unsigned bits = 0; bits < 16; ++bits) {
        const bool running = bits & 1, all = bits & 2, up = bits & 4, promisc = bits & 8;
        auto update = api::changes(running, all, (up ? IFF_UP : 0) | (promisc ? IFF_PROMISC : 0) | IFF_RUNNING);
        assert(update.engine == (running != up) && update.filter == (all != promisc));
        assert(update.running == up && update.promiscuous == promisc);
    }
    puts("PASS Darwin Ethernet requests, flags, MTU, media list sizes and copy errors");
}
