#pragma once

#include "dma.hpp"
#include "pcie.hpp"

namespace pectin::platform {

// The pin controller on D0 has fewer registers. Use the model and PCB
// revision fields of the firmware board revision, independent of RAM size.
constexpr bool is_bcm2712_d0(uint32_t revision) noexcept {
    switch ((revision >> 4) & 255) {
    case 0x17: return (revision & 15) != 0; // Pi 5 rev 1.1 and later
    case 0x18: // CM5
    case 0x19: // Pi 500
    case 0x1a: return true; // CM5 Lite
    default: return false;
    }
}

inline void dsb_ld() noexcept { asm volatile("dsb ld" ::: "memory"); }
inline void dsb_st() noexcept { asm volatile("dsb st" ::: "memory"); }
inline void dsb_sy() noexcept { asm volatile("dsb sy" ::: "memory"); }

inline void configure_bcm2712_inbound_dma(MmioRegion &controller) noexcept {
    pcie::inbound(controller);
    dsb_sy();
}

// Leave the caller's previous value intact on arithmetic overflow.
constexpr bool checked_add_u64(uint64_t x, uint64_t y, uint64_t &result) noexcept {
    uint64_t sum;
    if (__builtin_add_overflow(x, y, &sum)) return false;
    result = sum;
    return true;
}

constexpr bool checked_mul_u64(uint64_t x, uint64_t y, uint64_t &result) noexcept {
    uint64_t product;
    if (__builtin_mul_overflow(x, y, &product)) return false;
    result = product;
    return true;
}

template<class Ready>
bool wait_us_until(uint64_t budget, uint32_t interval, Ready &&ready) noexcept {
    const auto began = now_usec();
    while (!ready()) {
        if (now_usec() - began >= budget) return false;
        if (interval) kpi_IODelay(interval);
        else asm volatile("yield" ::: "memory");
    }
    return true;
}

class ScopedIoLock final {
    IOLock *const held;
public:
    explicit ScopedIoLock(IOLock *value) noexcept : held(value) {
        if (held) kpi_IOLockLock(held);
    }
    ScopedIoLock(const ScopedIoLock &) = delete;
    ScopedIoLock &operator=(const ScopedIoLock &) = delete;
    ~ScopedIoLock() {
        if (held) kpi_IOLockUnlock(held);
    }
};

} // namespace pectin::platform
