#pragma once

#include <stdint.h>

namespace pectin::usb {

// USB-IF base class codes. Only storage with transparent SCSI and
// Bulk-Only Transport has a corresponding disk transport.
struct Interface {
    uint8_t kind;
    uint8_t subclass;
    uint8_t protocol;

    static constexpr uint8_t hub = 9;
    constexpr bool hid() const noexcept { return kind == 3; }
    constexpr bool storage() const noexcept {
        return kind == 8 && subclass == 6 && protocol == 0x50;
    }

    constexpr const char *label() const noexcept {
        constexpr const char *names[] = {
            "Other", "Audio", "CDC/Net", "HID", "Other", "Other", "Other", "Other",
            "MassStorage", "Hub", "CDC-Data"
        };
        if (kind < sizeof(names) / sizeof(*names)) return names[kind];
        if (kind == 14) return "Video/UVC";
        if (kind == 224) return "Wireless";
        return kind == 255 ? "Vendor" : "Other";
    }
};

// Hub class requests use feature selectors, while GET_STATUS returns a bitmap.
enum PortFeature : uint16_t {
    reset = 4, power = 8, connection_changed = 16, reset_changed = 20
};

struct Port {
    uint16_t status;

    constexpr bool connected() const noexcept { return status & 1; }
    constexpr bool enabled() const noexcept { return status & 2; }
    constexpr unsigned speed_id(unsigned parent_speed) const noexcept {
        if (parent_speed >= 4) return 4;
        if (status & 0x200) return 2;
        return status & 0x400 ? 3 : 1;
    }
};

} // namespace pectin::usb
