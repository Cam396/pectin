#pragma once
/* BCM2712 SDHCI v3.0 (microSD) IOBlockStorageDevice driver for macOS 27.2.1. */

namespace pectin::sdhci {

bool register_service() noexcept;
bool is_online() noexcept;
/* Called once IOFindBSDRoot has resolved the root device: publishes any boot-time data card
 * that was held back so the boot disk keeps disk0, and starts the SD_CDET_N hot-plug monitor. */
void root_device_resolved() noexcept;

}  // namespace pectin::sdhci
