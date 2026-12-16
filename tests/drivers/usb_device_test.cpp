#include <initializer_list>
#include "configuration.hpp"
#include "hid.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace pectin;

static void addressing() {
    for (unsigned speed = 1; speed <= 5; ++speed) {
        const usb::Link link{2, speed, 0x123456, 7, 9};
        for (auto stride : {8u, 16u}) {
            uint32_t data[48]{};
            xhci::InputContext ctx{data, stride};
            ctx.address(link, 0x100000c000);
            auto slot = data + stride;
            auto ep = slot + stride;
            assert(data[1] == 3 && slot[0] == (0x8023456u | speed << 20));
            assert(slot[1] == 3 << 16 && slot[2] == (speed < 3 ? 0x907 : 0));
            unsigned packet = speed >= 4 ? 512 : speed == 2 ? 8 : 64;
            assert(ep[1] == (packet << 16 | 38) && ep[2] == 0xc001 && ep[3] == 16 && ep[4] == 8);
            memset(data, 0, sizeof data);
            ctx.control_packet(32);
            assert(data[1] == 2 && !slot[0] && ep[1] == 0x200026);
            assert(!ep[2] && !ep[3] && ep[4] == 8);
        }
        for (unsigned size = 0; size < 256; ++size) {
            unsigned reads = 0, elapsed = 0, changed = 0;
            auto read = [&](unsigned descriptor, unsigned lang, uint8_t *dst, unsigned bytes) {
                assert(descriptor == 0x100 && !lang);
                assert(bytes == (speed <= 2 && reads < 2 ? 8 : 18));
                ++reads;
                dst[7] = size;
                if (bytes == 8) return reads == 1 ? 7 : 8;
                dst[8] = 0x34; dst[9] = 0x12; dst[10] = 0x78; dst[11] = 0x56;
                return 14;
            };
            usb::Device device;
            assert(device.identify(link, read, [&](unsigned ms) { elapsed += ms; },
                                   [&](unsigned mps) { changed = mps; }));
            assert(elapsed == (speed <= 2 ? 30 : 10));
            assert(device.vendor_id() == 0x1234 && device.product_id() == 0x5678);
            const bool legal = size == 8 || size == 16 || size == 32 || size == 64;
            assert(changed == (legal && ((speed == 1 && size != 64) || (speed == 2 && size != 8)) ? size : 0));
        }
    }
}

static void strings() {
    for (int fail = 0; fail <= 7; ++fail) {
        usb::Device device;
        device.descriptor[14] = 1;
        device.descriptor[16] = 5;
        int stage = 0;
        auto read = [&](unsigned type, unsigned lang, uint8_t *dst, int bytes) {
            ++stage;
            if (stage == fail) return -1;
            if (type == 0x200) {
                assert(!lang && bytes == (stage == 1 ? 9 : 512));
                dst[2] = 0x10; dst[3] = 2; dst[5] = 42; dst[8] = 25;
                return stage == 1 ? 9 : 22;
            }
            if (type == 0x300) {
                assert(!lang && bytes == 4);
                dst[0] = 4; dst[1] = 3; dst[2] = 0x07; dst[3] = 4;
                return 4;
            }
            assert(lang == (fail == 4 ? 0x409 : 0x407) && bytes == 128);
            assert(type == (stage == 5 ? 0x301 : 0x305));
            const uint8_t sample[] = {99,3,32,0,'A',0,0,0,0,1,'B',0,32,0,1};
            memcpy(dst, sample, sizeof sample);
            return int(sizeof sample);
        };
        bool ok = device.select(read, [&](uint8_t v) { assert(v == 42); return ++stage != fail; });
        assert(ok == (!fail || fail > 3));
        if (!ok) continue;
        assert(device.length == 22 && !device.product[0]);
        assert(device.milliamps({0, 3, 0, 0, 0}) == 50 && device.milliamps({0, 4, 0, 0, 0}) == 200);
        assert(!strcmp(device.maker, fail == 5 ? "" : "A B"));
        assert(!strcmp(device.serial, fail == 6 ? "" : "A B"));
    }
}

static void input_identity() {
    struct Input { const char *mfg, *prod; uint16_t vid, pid; uint8_t proto; };
    const auto empty = usb::HidIdentity::from<Input>(nullptr);
    assert(empty.vendor_id == 0x05ac && empty.product_id == 0x024f && empty.usage == 6);
    for (unsigned protocol = 0; protocol <= 255; ++protocol) {
        Input input{protocol & 1 ? "OEM" : "", protocol & 2 ? "HID" : "", 23, 58, uint8_t(protocol)};
        const auto info = usb::HidIdentity::from(&input);
        assert(info.page == 1 && info.usage == (protocol == 2 ? 2 : 6));
        unsigned mask = 0;
        info.publish([&](const char *key, const char *text) {
            if (!strcmp(key, "Transport")) { assert(!strcmp(text, "USB")); mask |= 4; }
            else if (!strcmp(key, "HIDDefaultBehavior")) { assert(!*text); mask |= 8; }
            else if (!strcmp(key, "Manufacturer")) { assert(!strcmp(text, "OEM")); mask |= 1; }
            else { assert(!strcmp(key, "Product") && !strcmp(text, "HID")); mask |= 2; }
        }, [&](const char *key, unsigned value) {
            if (!strcmp(key, "VendorID")) { assert(value == 23); mask |= 16; }
            else if (!strcmp(key, "ProductID")) { assert(value == 58); mask |= 32; }
            else if (!strcmp(key, "PrimaryUsagePage")) { assert(value == 1); mask |= 64; }
            else { assert(!strcmp(key, "PrimaryUsage") && value == info.usage); mask |= 128; }
        });
        assert(mask == (252 | (protocol & 3)));
    }
}

int main() {
    input_identity();
    addressing();
    strings();
    puts("PASS HID usage, EP0 packet sizes, retries, USB strings, short reads and power units");
}
