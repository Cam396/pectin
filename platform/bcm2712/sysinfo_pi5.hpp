#pragma once
/* Raspberry Pi 5 facts for System Information (system_profiler) that only the firmware knows:
 * the LPDDR4X SDRAM vendor (mode register MR5) and the firmware versions. Published on the
 * IODeviceTree:/chosen registry entry, where Apple silicon's reporters look for them. */

namespace pectin::sysinfo {

/* Needs pectin::mbox::init() first. Safe to call once; failures only leave fields unset. */
void publish() noexcept;

}  // namespace pectin::sysinfo
