#pragma once
#include <stdint.h>

namespace pectin::sdhci::bus {

// SD CMD6 group 1 uses the same access-mode codes as Host Control 2.
enum Mode : uint8_t { high_speed = 1, sdr50 = 2, sdr104 = 3, ddr50 = 4 };

struct Capabilities {
    uint8_t access, current;

    constexpr unsigned limit() const {
        // Group 4 selects 200, 400, 600 or 800 mA.
        for (unsigned i = 3; i; --i) if (current & (1u << i)) return i;
        return 0;
    }
    constexpr bool supports(Mode choice) const { return access & (1u << choice); }
};

constexpr uint16_t host_control(uint16_t old, Mode mode) {
    // Preserve the tuned clock only on the first SDR104 attempt.
    const uint16_t clear = mode == sdr104 ? 7 : 0x87;
    return (old & ~clear) | mode;
}

struct Candidate {
    Mode code;
    unsigned mhz;
    const char *check;
    const char *name;
};

struct Selection {
    const char *name;
    unsigned mhz;
};

template<class Port>
Selection negotiate(Port &card, bool low_voltage, int requested) {
    const unsigned limit = requested > 0 && requested <= 200 ? unsigned(requested) : 200;
    if (low_voltage && limit >= 50) {
        const auto caps = card.capabilities();
        constexpr Candidate modes[] = {
            {sdr104, 200, nullptr, "UHS-SDR104"},
            {sdr50, 100, "SDR50", "UHS-SDR50"},
            {ddr50, 50, "DDR50", "UHS-DDR50"},
        };
        for (const auto &mode : modes) {
            if (mode.check && !card.time_left(mode.check)) return {};
            if (mode.mhz > limit || !caps.supports(mode.code)) continue;
            if (!card.select(mode.code, caps.limit())) continue;
            card.control(mode.code);
            card.high_speed();
            if (!card.clock(mode.mhz)) continue;
            if (mode.code == ddr50) {
                if (!card.verify()) continue;
            } else if (!card.tune_and_verify(mode.code, caps.limit())) {
                card.clock(25);
                continue;
            }
            return {mode.name, mode.mhz};
        }
    }

    Selection choice{"DS-25", limit < 50 ? limit : 50};
    if (choice.mhz > 25) {
        if (card.select(high_speed, 0)) {
            card.high_speed();
            if (low_voltage) card.control(high_speed);
            choice.name = low_voltage ? "UHS-SDR25" : "HS-50";
        } else {
            choice.mhz = 25;
        }
    }
    if (!card.clock(choice.mhz)) choice.mhz = 0;
    return choice;
}

} // namespace pectin::sdhci::bus
