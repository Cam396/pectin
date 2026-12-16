#pragma once
#include <stdint.h>

namespace pectin::usb {

// xHCI speed identifiers. Start full-speed control transfers at 64 bytes
// until the device's first eight bytes establish its actual packet size.
struct Link {
    uint32_t port, speed, route;
    uint8_t parent, downstream;

    constexpr uint16_t packet() const {
        return speed >= 4 ? 512 : speed == 2 ? 8 : 64;
    }
    constexpr uint32_t translator() const {
        if (speed >= 3 || !parent) return 0;
        return parent | uint32_t(downstream) << 8;
    }
    constexpr bool adjust(uint8_t bytes) const {
        return (speed == 1 || speed == 2) && bytes != packet() &&
               (bytes == 8 || bytes == 16 || bytes == 32 || bytes == 64);
    }
};

inline uint16_t word(const uint8_t *p) {
    return p[0] | uint16_t(p[1]) << 8;
}

// The USB plane expects printable ASCII labels. Count leading spaces in
// the size limit, ignore embedded NULs and trim at the end of conversion.
inline void label(char *out, unsigned capacity, const uint8_t *raw, unsigned received) {
    if (!capacity) return;
    out[0] = 0;
    if (received < 4 || raw[1] != 3) return;
    unsigned end = raw[0] < received ? raw[0] : received;
    unsigned used = 0, written = 0, last = 0;
    for (unsigned pos = 2; pos + 1 < end && used + 1 < capacity; pos += 2) {
        const auto code = word(raw + pos);
        if (!code) continue;
        ++used;
        const bool printable = code > 32 && code < 127;
        if (printable || written) out[written++] = printable ? char(code) : ' ';
        if (printable) last = written;
    }
    out[last] = 0;
}

// USB 2.0 §§9.4–9.6. Read returns the actual transfer size or -1 on
// failure. Keep the 14-byte minimum for devices without string indices.
struct Device {
    uint8_t descriptor[18]{};
    uint8_t config[512]{};
    uint32_t length{};
    char maker[64]{}, product[64]{}, serial[64]{};

    uint16_t vendor_id() const { return word(descriptor + 8); }
    uint16_t product_id() const { return word(descriptor + 10); }
    unsigned milliamps(Link link) const {
        return length < 9 ? 0 : config[8] * (link.speed >= 4 ? 8 : 2);
    }

    template<class Read, class Delay, class Evaluate>
    bool identify(Link link, Read read, Delay delay, Evaluate evaluate) {
        delay(10); // SET_ADDRESS recovery
        if (link.speed == 1 || link.speed == 2) {
            if (read(0x100, 0, descriptor, 8) < 8) {
                delay(20);
                if (read(0x100, 0, descriptor, 8) < 8) return false;
            }
            if (link.adjust(descriptor[7])) evaluate(descriptor[7]);
        }
        return read(0x100, 0, descriptor, sizeof descriptor) >= 14;
    }

    template<class Read, class Select>
    bool select(Read read, Select select_config) {
        if (read(0x200, 0, config, 9) < 9) return false;
        const auto total = word(config + 2);
        const auto bytes = read(0x200, 0, config, total < sizeof config ? total : sizeof config);
        if (bytes < 0 || !select_config(config[5])) return false;
        length = uint32_t(bytes);
        if (!(descriptor[14] || descriptor[15] || descriptor[16])) return true;

        uint8_t languages[4]{};
        uint16_t lang = 0x409;
        if (read(0x300, 0, languages, 4) >= 4 && languages[1] == 3 && word(languages + 2))
            lang = word(languages + 2);
        char *fields[] = {maker, product, serial};
        for (unsigned i = 0; i < 3; ++i) {
            auto index = descriptor[14 + i];
            if (!index) continue;
            uint8_t text[128]{};
            int n = read(0x300 | index, lang, text, sizeof text);
            if (n > 0) label(fields[i], sizeof maker, text, unsigned(n));
        }
        return true;
    }
};

} // namespace pectin::usb
