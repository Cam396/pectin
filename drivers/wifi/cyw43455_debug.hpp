#pragma once

#include "cyw43455_firmware.hpp"

namespace pectin::wifi {

using IdentifyRadio = bool (*)(sdio::Bcm2712Host &, Backplane &, WlanCores &, bool) noexcept;

bool start_debug_station(bool is_d0, const MmioRegion &firmware, const FirmwareDescriptor &descriptor,
                         IdentifyRadio identify) noexcept;

} // namespace pectin::wifi
