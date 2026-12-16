#pragma once

#include "wifi_native_scan_worker.hpp"

struct IO80211CommandGate;

namespace pectin::wifi::native {

struct IO80211Controller;
struct IO80211SkywalkInterface;

struct WclKernelTarget {
    IO80211Controller *controller;
    IO80211SkywalkInterface *station;
    IO80211CommandGate *gate;
};

// The controller, station and Wi-Fi gate must outlive queued events.
void post_stock_scan_event(void *context, uint32_t type, ByteView payload) noexcept;

} // namespace pectin::wifi::native
