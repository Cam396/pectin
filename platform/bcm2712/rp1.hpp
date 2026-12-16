#pragma once
#include <stdint.h>

namespace pectin {
struct IOService;
namespace rp1 {
// The firmware has already enumerated the single endpoint on PCIe2.
// All consumers use its translated BAR1, including the USB root path.
void initialize() noexcept;
uint64_t base() noexcept;
IOService *provider() noexcept;
} // namespace rp1
} // namespace pectin
