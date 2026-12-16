#pragma once
/* RP1 Synopsys DWC3 / USB 3.0 xHCI Host Controller & Native macOS IOHIDDevice
 * Keyboard/Mouse Driver for Raspberry Pi 5 / BCM2712 + RP1. */

namespace pectin::xhci {

bool register_usb() noexcept;

}  // namespace pectin::xhci
