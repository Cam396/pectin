#pragma once
/* PectinV3DAccelerator (IOService) + IOAccelV3DUserClient (IOUserClient). */

#include <stdint.h>

namespace pectin::v3d_svc {

bool register_service() noexcept;
void update_perf_stats() noexcept;

}  // namespace pectin::v3d_svc
