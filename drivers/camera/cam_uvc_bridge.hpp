#pragma once
/* Expose detected CSI-2 cameras to macOS as USB Video Class 1.1 devices. */

#include <stdint.h>

namespace pectin::cam::uvc {

/* Called by the camera worker after probing both ports. */
bool register_bridge() noexcept;

/* True once the virtual UVC host controller has been started and registered. */
bool is_registered() noexcept;

}  // namespace pectin::cam::uvc
