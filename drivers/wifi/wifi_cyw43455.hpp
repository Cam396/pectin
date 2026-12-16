#pragma once

namespace pectin::wifi {

// Run once before starting the Bluetooth GPIO worker. Opt-in via pi5_wifi=1.
void probe() noexcept;

}  // namespace pectin::wifi
