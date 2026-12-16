#pragma once
#include "cpu_dvfs_governor.hpp"

namespace pectin::cpu_report {

// OSData on pmgr. Firmware supplies ARM rates but no SRAM voltage for
// each operating point. Zero in the second word means unavailable.
struct OperatingPoint {
    uint32_t hz;
    uint32_t sram_mv;
};
static_assert(sizeof(OperatingPoint) == 8);

inline bool encode(const dvfs::Table &rates, OperatingPoint *points) noexcept {
    if (rates.count < 2 || rates.count > dvfs::kMaxLevels) return false;
    for (uint32_t i = 0; i < rates.count; ++i) {
        if (!rates.hz[i] || (i && rates.hz[i] <= rates.hz[i - 1])) return false;
        points[i] = {rates.hz[i], 0};
    }
    return true;
}

bool start(const dvfs::Table &rates, uint32_t current_hz) noexcept;
void acknowledged(uint32_t hz) noexcept;

} // namespace pectin::cpu_report
