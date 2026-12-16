#pragma once
/* RP1 CSI-2 camera ports on Raspberry Pi 5.
 * pectin_cam selects the startup behavior:
 *   0  Leave both camera ports untouched.
 *   1  Probe both ports and register detected cameras with UVC (default).
 *   2  Probe and run a capture self-test without registering UVC.
 *   3  Run the capture self-test before registering UVC.
 */

#include <stddef.h>
#include <stdint.h>

#include "cam_rp1_regs.hpp"

namespace pectin::cam {

struct CamPortStatus {
    bool probed;
    bool present;
    bool streaming;
    bool mono;
    bool vcm_present;
    SensorId sensor_id;
    uint16_t raw_chip_id;
    uint32_t dphy_version;
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    uint32_t frame_bytes;
    uint64_t frames_captured;
    uint64_t latest_frame_seq;
};

/* Launch non-blocking camera bring-up (respects `pectin_cam` boot-arg). */
bool init() noexcept;

/* Query probed state for port 0 (CAM0) or port 1 (CAM1). */
bool is_sensor_present(uint32_t port) noexcept;
bool get_port_info(uint32_t port, CamPortStatus &out) noexcept;

/* Start / stop raw CSI-2 ch0 ping-pong DMA capture on a probed port.
 * For IMX219: mode_idx 0 = 1640x1232@30, mode_idx 1 = 1280x720@30. */
bool start_capture(uint32_t port, uint32_t mode_idx = 0u, bool test_pattern = false) noexcept;
bool stop_capture(uint32_t port) noexcept;

/* Poll CSI-2 status once, advance ping-pong ring if FE occurred, and return
 * pointer + byte size of the latest completed raw CSI-2 frame buffer. */
bool poll_completed_frame(uint32_t port, const uint8_t *&out_va, uint32_t &out_stride,
                          uint32_t &out_w, uint32_t &out_h, uint64_t &out_seq) noexcept;

/* Sensor exposure (coarse lines) and analog gain (8.8 fixed point, 256 = 1.0x). */
bool set_exposure_lines(uint32_t port, uint32_t lines) noexcept;
bool set_analog_gain_x256(uint32_t port, uint32_t gain_x256) noexcept;

/* Dump RP1 D-PHY / MIPICFG / CSI2 status, discard counters, and CH0 debug to UART + IOLog. */
void dump_diagnostics(uint32_t port) noexcept;

}  // namespace pectin::cam
