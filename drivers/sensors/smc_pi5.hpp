#pragma once
/* Native AppleSMC + Apple Silicon IOHIDEventService thermal sensors for Raspberry Pi 5 / CM5.
 *
 * Exposes live BCM2712 hardware telemetry (SoC/GPU die temperature, NVMe SMART temperature,
 * DA9091 PMIC VDD_CORE voltage/current, and RP1 PWM1 cooling fan RPM/limits) through
 * both standard macOS monitoring interfaces:
 *   1. `PectinPi5SMC` (AppleSMC subclass) + `PectinPi5SMCClient` (IOUserClient, selector 2)
 *   2. `PectinPi5ThermalSensor` (IOHIDEventService, usage 0xFF00/0x0005, kIOHIDEventTypeTemperature)
 */

namespace pectin::smc {

bool start() noexcept;

}  // namespace pectin::smc
