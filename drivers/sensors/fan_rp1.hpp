#pragma once
#include <stdint.h>

namespace pectin::fan {

struct Telemetry {
    uint32_t temp_millic, duty, tach_rpm, requested_rpm;
    bool active, automatic, measured, controllable, manual;
};

enum class Result { Success, Busy, Invalid, Unavailable, Denied };

bool init() noexcept;
void query_telemetry(Telemetry &out) noexcept;
Result request(void *client, bool mode, uint32_t value) noexcept;
void release(void *client) noexcept;

} // namespace pectin::fan
