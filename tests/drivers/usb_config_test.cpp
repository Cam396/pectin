#include "configuration.hpp"
#include <cassert>
#include <cstdio>

using namespace pectin;

static void composite() {
    // Hub, HID with two interrupt-IN endpoints, storage, second disk.
    constexpr uint8_t bytes[] = {
        9, 2, 0, 0, 4, 1, 0, 0x80, 50,
        9, 4, 1, 0, 0, 9, 0, 0, 0,
        9, 4, 2, 0, 2, 3, 1, 2, 0,
        9, 0x21, 0, 0, 0, 1, 0x22, 0x34, 1,
        7, 5, 0x82, 3, 12, 0x18, 19,
        7, 5, 0x83, 3, 44, 0, 1,
        9, 4, 3, 0, 2, 8, 6, 0x50, 0,
        7, 5, 0x05, 2, 0, 0, 0,
        6, 0x30, 0x45, 0, 0, 0,
        7, 5, 0x81, 2, 0, 4, 0,
        6, 0x30, 15, 0, 0, 0,
        9, 4, 4, 0, 2, 8, 6, 0x50, 0,
        7, 5, 0x87, 2, 0, 2, 0,
        7, 5, 0x06, 2, 0, 2, 0
    };
    for (unsigned n = 0; n <= sizeof bytes; ++n) {
        unsigned interfaces = 0, hid = 0;
        auto announce = [&](unsigned id, usb::Interface type) {
            assert(id == ++interfaces);
            assert((type.kind == 9) == (id == 1));
            assert(type.hid() == (id == 2));
            assert(type.storage() == (id > 2));
        };
        auto attach = [&](const usb::HidInterface &input) {
            assert(!hid++ && input.protocol == 2 && input.number == 2 && input.report_bytes == 308);
            assert(input.endpoint.dci() == 5 && input.endpoint.packet == 12);
            assert(input.endpoint.polling_interval(3) == 15);
            return true;
        };
        const auto disk = usb::configure(bytes, n, announce, attach);
        assert(hid == (n >= 43));
        assert(disk.complete() == (n >= 79));
        if (disk.complete()) {
            assert(disk.number == 3 && disk.protocol == 0x50);
            assert(disk.out.dci() == 10 && disk.out.packet == 512 && disk.out.burst == 5);
            assert(disk.in.dci() == 3 && disk.in.packet == 1024 && disk.in.burst == (n >= 85 ? 15 : 0));
        }
    }
    const auto stop = usb::configure(bytes, sizeof bytes, [](auto, auto){}, [](auto){ return false; });
    assert(!stop.complete());
}

static void intervals() {
    for (unsigned n = 0; n < 256; ++n) {
        usb::Endpoint ep{uint8_t(n), uint8_t(n)};
        const auto slow = ep.polling_interval(1);
        assert(slow == ep.polling_interval(2) && slow >= 3 && slow <= 10);
        if (n) assert((1u << slow) <= n * 8 && (2u << slow) > n * 8);
        assert(ep.polling_interval(3) == (n == 0 ? 0 : n > 16 ? 15 : n - 1));
        assert(ep.polling_interval(4) == ep.polling_interval(3));
        assert(ep.dci() == (n % 16) * 2 + (n >> 7));
    }
}

static void contexts() {
    for (unsigned stride = 8; stride <= 16; stride += 8) {
        uint32_t page[1024]{};
        xhci::InputContext ctx{page, stride};
        ctx.route(31, 2, 4, 0x12345678, 42);
        ctx.bulk({0x8f, 0, 1024, 15}, 0x1200001000);
        ctx.bulk({0x05, 0, 512, 3}, 0x1200002000);
        assert(page[0] == 0 && page[1] == 0x80000401);
        assert(page[stride] == 0xf8445678 && page[stride + 1] == 2u << 16 && page[stride + 2] == 42);
        auto *in = page + stride * 32;
        auto *out = page + stride * 11;
        assert(in[1] == 0x04000f36 && in[2] == 0x1001 && in[3] == 0x12 && in[4] == 3072);
        assert(out[1] == 0x02000316 && out[2] == 0x2001 && out[3] == 0x12 && out[4] == 3072);
        ctx.endpoint(3, 7, 0x1200003000, 8, 0, 6, 0, true);
        auto *hid = page + stride * 4;
        assert(page[0] == 8 && page[1] == 0x80000409);
        assert(hid[0] == 6u << 16 && hid[1] == 0x8003e && hid[2] == 0x3000);
        assert(hid[3] == 0x12 && hid[4] == 0x80008);
    }
}

int main() {
    composite();
    intervals();
    contexts();
    puts("PASS USB composite configuration, truncated descriptors, intervals and both context strides");
}
