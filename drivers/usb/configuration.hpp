#pragma once

#include "enumeration.hpp"
#include "device.hpp"

namespace pectin::usb {

struct Endpoint {
    uint8_t address = 0;
    uint8_t interval = 0;
    uint16_t packet = 0;
    uint8_t burst = 0;

    constexpr uint8_t dci() const {
        return uint8_t(2 * (address & 15) + (address >> 7));
    }

    // High and SuperSpeed devices specify a power of two in microframes.
    // Slower devices count milliseconds. Use the preceding power of two.
    constexpr uint8_t polling_interval(uint32_t speed) const {
        if (speed >= 3) return interval > 16 ? 15 : interval ? interval - 1 : 0;
        uint8_t power = 3;
        for (auto frames = interval; frames > 1; frames >>= 1) ++power;
        return power;
    }
};

struct StorageInterface {
    uint8_t number = 0, protocol = 0;
    Endpoint in{}, out{};
    bool complete() const { return in.address && out.address; }
};

struct HidInterface {
    uint8_t number, protocol;
    uint16_t report_bytes;
    Endpoint endpoint;
};

// Walk a configuration descriptor once, in wire order. Notify the caller
// synchronously so hub enumeration and HID registration stay interleaved.
// As before, only the first interrupt-IN endpoint of each HID is used.
// Bulk endpoint selection stops at the next interface after a bulk IN.
template<class OnInterface, class OnHid>
StorageInterface configure(const uint8_t *bytes, uint32_t length, OnInterface announce, OnHid attach) {
    StorageInterface disk;
    HidInterface input{};
    bool hid = false, storage = false;
    Endpoint *companion = nullptr;
    while (length >= 2 && bytes[0] >= 2 && bytes[0] <= length) {
        const auto *d = bytes;
        const auto size = d[0];
        bytes += size;
        length -= size;
        auto word = [d](unsigned at) { return uint16_t(d[at] | (uint16_t(d[at + 1]) << 8)); };
        switch (d[1]) {
        case 4: {
            if (size < 9) break;
            const Interface type{d[5], d[6], d[7]};
            announce(d[2], type);
            hid = type.hid();
            if (hid) input = {d[2], type.protocol, 64, {}};
            storage = type.storage() && !disk.in.address;
            if (storage) {
                disk.number = d[2];
                disk.protocol = type.protocol;
            }
            break;
        }
        case 0x21:
            if (hid && size >= 9) input.report_bytes = word(7);
            break;
        case 5: {
            if (size < 7) break;
            const auto mode = d[3] & 3;
            const bool incoming = d[2] & 128;
            const auto packet = uint16_t(word(4) & 0x7ff);
            if (hid && incoming && mode == 3) {
                input.endpoint = {d[2], d[6], uint16_t(packet ? packet : 8)};
                if (!attach(input)) return disk;
                hid = false;
            } else if (storage) {
                companion = nullptr;
                if (mode == 2) {
                    companion = incoming ? &disk.in : &disk.out;
                    companion->address = d[2];
                    companion->packet = packet ? packet : 512;
                }
            }
            break;
        }
        case 0x30:
            if (storage && companion && size >= 6) {
                companion->burst = d[2] & 15;
                companion = nullptr;
            }
            break;
        }
    }
    return disk;
}

} // namespace pectin::usb

namespace pectin::xhci {

// xHCI 1.1 §6.2. The caller zeroes the DMA page and commits it with one
// Configure Endpoint command. Stride is the controller's context size.
struct InputContext {
    volatile uint32_t *words;
    unsigned stride;

    void route(unsigned entries, unsigned port, unsigned speed, uint32_t path, uint32_t translator) {
        auto slot = words + stride;
        words[1] = 1;
        slot[0] = (entries << 27) | (speed << 20) | (path & 0xfffff);
        slot[1] = port << 16;
        slot[2] = translator;
    }

    void endpoint(uint8_t dci, unsigned type, uint64_t address, uint16_t packet, unsigned burst,
                  unsigned interval, unsigned cycle, bool drop = false) {
        auto ep = words + (dci + 1) * stride;
        const auto flag = 1u << dci;
        if (drop) words[0] = flag;
        words[1] = words[1] | flag;
        ep[0] = interval << 16;
        ep[1] = (uint32_t(packet) << 16) | (burst << 8) | (type << 3) | 6;
        ep[2] = uint32_t(address) | (cycle & 1);
        ep[3] = uint32_t(address >> 32);
        ep[4] = type == 7 ? uint32_t(packet) * 0x10001u : 3072u;
    }

    // Address Device adds the slot and the control pipe. Evaluate Context
    // changes only the maximum packet size, leaving its dequeue untouched.
    void control_packet(uint16_t size) {
        auto ep = words + 2 * stride;
        words[1] = words[1] | 2;
        ep[1] = (uint32_t(size) << 16) | (4 << 3) | 6;
        ep[4] = 8;
    }

    void address(usb::Link link, uint64_t ring) {
        route(1, link.port + 1, link.speed, link.route, link.translator());
        control_packet(link.packet());
        auto ep = words + 2 * stride;
        ep[2] = uint32_t(ring) | 1;
        ep[3] = uint32_t(ring >> 32);
    }

    void bulk(const usb::Endpoint &ep, uint64_t ring) {
        endpoint(ep.dci(), ep.address & 128 ? 6 : 2, ring, ep.packet, ep.burst, 0, 1);
    }
};

} // namespace pectin::xhci
