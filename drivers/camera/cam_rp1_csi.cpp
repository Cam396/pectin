/* Raspberry Pi 5 RP1 MIPI CSI-2 camera driver
 * for macOS 27.2.1 (vma2).
 *
 * Hardware verified against official raspberrypi/linux sources:
 *   - rp1.dtsi / bcm2712-rpi-5-b.dts (dual-port CAM0 & CAM1 map)
 *   - drivers/pinctrl/pinctrl-rp1.c  (Bank 2 GPIO 34/46 power, 38/39 i2c6, 40/41 i2c4)
 *   - drivers/clk/clk-rp1.c          (CLK_MIPI0_CFG @ 0x0c4, CLK_MIPI1_CFG @ 0x0d4)
 *   - drivers/i2c/busses/i2c-designware-core.h
 *   - drivers/media/platform/raspberrypi/rp1-cfe/{dphy.c,csi2.c,cfe.c}
 *   - drivers/media/i2c/{imx219.c,ov5647.c,imx708.c,imx477.c,imx296.c}
 */

#include "cam_rp1_csi.hpp"
#include "cam_uvc_bridge.hpp"

#include "rp1.hpp"
#include "platform.hpp"
#include "uart_log.hpp"
#include "vma2_kpi.hpp"

namespace pectin::cam {

namespace {

inline constexpr uint32_t kRingBufCount = 2u; /* Ping-pong CSI-2 ch0 DMA buffers */
inline constexpr uint32_t kDefaultBootMode = 1u;

struct MmioBusAdapter {
    MmioRegion *reg = nullptr;
    uint32_t rd32(uint32_t off) const noexcept { return reg->rd32(off); }
    void wr32(uint32_t off, uint32_t val) const noexcept { reg->wr32(off, val); }
};

inline void kext_delay_us(uint32_t us) noexcept {
    if (us >= 1000u) {
        kpi_IOSleep(us / 1000u);
        if (const uint32_t rem = us % 1000u; rem > 0u) kpi_IODelay(rem);
    } else if (us > 0u) {
        kpi_IODelay(us);
    }
}

using KextI2c = DwI2cMaster<MmioBusAdapter, void (*)(uint32_t) noexcept>;

/* Extensible per-sensor operation hooks */
struct CamSensorOps {
    SensorId id;
    I2cStatus (*init_mode)(KextI2c &i2c, uint32_t mode_idx, bool test_pattern,
                           CamModeSpec &out_mode) noexcept;
    I2cStatus (*set_stream)(KextI2c &i2c, bool on) noexcept;
    I2cStatus (*set_exposure)(KextI2c &i2c, uint32_t lines, uint16_t vts) noexcept;
    I2cStatus (*set_analog_gain)(KextI2c &i2c, uint32_t gain_x256) noexcept;
};

/* --- IMX219 (Raspberry Pi Camera Module v2 / v2.1) full ops --- */
I2cStatus imx219_init_mode_op(KextI2c &i2c, uint32_t mode_idx, bool test_pattern,
                              CamModeSpec &out_mode) noexcept {
    const uint32_t idx = (mode_idx < 2u) ? mode_idx : 0u;
    out_mode = kImx219Modes[idx];
    return imx219_configure_mode(i2c, out_mode, test_pattern);
}

I2cStatus imx219_set_stream_op(KextI2c &i2c, bool on) noexcept {
    return i2c.write_reg16_u8(kImx219I2cAddr, kImx219RegModeSelect, on ? 1u : 0u);
}

I2cStatus imx219_set_exposure_op(KextI2c &i2c, uint32_t lines, uint16_t vts) noexcept {
    const uint16_t clamped = imx219_clamp_exposure(lines, vts);
    return i2c.write_reg16_u16be(kImx219I2cAddr, kImx219RegExposure, clamped);
}

I2cStatus imx219_set_gain_op(KextI2c &i2c, uint32_t gain_x256) noexcept {
    const uint8_t reg = imx219_gain_x256_to_reg(gain_x256);
    return i2c.write_reg16_u8(kImx219I2cAddr, kImx219RegAnalogGain, reg);
}

/* --- OV5647 (v1) / IMX708 (v3) / IMX477 (HQ) / IMX296 (GS) structured hooks --- */
I2cStatus sensor_mode_staged_op(KextI2c &, uint32_t, bool, CamModeSpec &) noexcept {
    /* Mode PLL tables for v1/v3/HQ/GS will be promoted once verified on live sensors. */
    return I2cStatus::InvalidArg;
}

I2cStatus ov5647_set_stream_op(KextI2c &i2c, bool on) noexcept {
    if (on) {
        (void)i2c.write_reg16_u8(0x36u, 0x4800u, 0x04u);
        (void)i2c.write_reg16_u8(0x36u, 0x4202u, 0x00u);
        return i2c.write_reg16_u8(0x36u, 0x0100u, 0x01u);
    }
    (void)i2c.write_reg16_u8(0x36u, 0x4202u, 0x0Fu);
    (void)i2c.write_reg16_u8(0x36u, 0x4800u, 0x25u);
    return i2c.write_reg16_u8(0x36u, 0x0100u, 0x00u);
}

I2cStatus ov5647_set_exposure_op(KextI2c &i2c, uint32_t lines, uint16_t) noexcept {
    const uint32_t exp16 = (lines & 0xFFFFu) << 4;
    I2cStatus st = i2c.write_reg16_u8(0x36u, 0x3500u, static_cast<uint8_t>((exp16 >> 16) & 0x0Fu));
    if (st != I2cStatus::Ok) return st;
    st = i2c.write_reg16_u8(0x36u, 0x3501u, static_cast<uint8_t>((exp16 >> 8) & 0xFFu));
    if (st != I2cStatus::Ok) return st;
    return i2c.write_reg16_u8(0x36u, 0x3502u, static_cast<uint8_t>(exp16 & 0xFFu));
}

I2cStatus ov5647_set_gain_op(KextI2c &i2c, uint32_t gain_x256) noexcept {
    const uint16_t g = static_cast<uint16_t>((gain_x256 >> 4) & 0x03FFu);
    return i2c.write_reg16_u16be(0x36u, 0x350Au, (g < 16u) ? 16u : g);
}

I2cStatus imx708_477_set_stream_op(KextI2c &i2c, bool on) noexcept {
    return i2c.write_reg16_u8(0x1Au, 0x0100u, on ? 1u : 0u);
}

I2cStatus imx708_477_set_exposure_op(KextI2c &i2c, uint32_t lines, uint16_t vts) noexcept {
    const uint16_t clamped = imx219_clamp_exposure(lines, vts);
    return i2c.write_reg16_u16be(0x1Au, 0x0202u, clamped);
}

I2cStatus imx708_477_set_gain_op(KextI2c &i2c, uint32_t gain_x256) noexcept {
    /* IMX477/IMX708: gain = 1024 / (1024 - reg), max reg = 978 (22.26x) */
    uint16_t reg = 0u;
    if (gain_x256 > 256u) {
        const uint32_t d = (262144u + (gain_x256 / 2u)) / gain_x256;
        reg = (d < 1024u) ? static_cast<uint16_t>(1024u - d) : 0u;
        if (reg > 978u) reg = 978u;
    }
    return i2c.write_reg16_u16be(0x1Au, 0x0204u, reg);
}

I2cStatus imx296_set_stream_op(KextI2c &i2c, bool on) noexcept {
    /* IMX296_CTRL00 @ 0x3000: BIT(0) = STANDBY (1 = standby, 0 = active) */
    return i2c.write_reg16_u8(0x1Au, 0x3000u, on ? 0x00u : 0x01u);
}

I2cStatus imx296_noop_ctrl_op(KextI2c &, uint32_t, uint16_t) noexcept {
    return I2cStatus::InvalidArg;
}

I2cStatus imx296_noop_gain_op(KextI2c &, uint32_t) noexcept {
    return I2cStatus::InvalidArg;
}

inline constexpr CamSensorOps kSensorOpsTable[] = {
    { SensorId::Imx219, imx219_init_mode_op, imx219_set_stream_op,
      imx219_set_exposure_op, imx219_set_gain_op },
    { SensorId::Ov5647, sensor_mode_staged_op, ov5647_set_stream_op,
      ov5647_set_exposure_op, ov5647_set_gain_op },
    { SensorId::Imx708, sensor_mode_staged_op, imx708_477_set_stream_op,
      imx708_477_set_exposure_op, imx708_477_set_gain_op },
    { SensorId::Imx477, sensor_mode_staged_op, imx708_477_set_stream_op,
      imx708_477_set_exposure_op, imx708_477_set_gain_op },
    { SensorId::Imx296, sensor_mode_staged_op, imx296_set_stream_op,
      imx296_noop_ctrl_op, imx296_noop_gain_op },
};

const CamSensorOps *find_sensor_ops(SensorId id) noexcept {
    for (const auto &op : kSensorOpsTable) {
        if (op.id == id) return &op;
    }
    return nullptr;
}

/* Per-port runtime state (allocated on heap, zero .bss bloat) */
struct CamPortState {
    MmioRegion i2c_mmio;
    MmioRegion csi2_mmio;
    MmioRegion dphy_mmio;
    MmioRegion mipicfg_mmio;
    bool mmio_mapped;
    bool power_on;
    bool probed;
    bool streaming;
    SensorProbeResult probe;
    const CamSensorOps *ops;
    CamModeSpec active_mode;
    uint32_t dphy_version;
    uint8_t dphy_hsfreq_code;
    uint32_t stride_bytes;
    uint32_t frame_bytes;
    platform::UncachedDmaRegion ring[kRingBufCount];
    uint32_t active_buf_idx;
    uint32_t ready_buf_idx;
    bool have_completed_frame;
    uint64_t frames_captured;
};

struct CamDriverState {
    IOLock *lock;
    uint64_t rp1_bar1;
    MmioRegion clocks_mmio;
    MmioRegion io_bank2_mmio;
    MmioRegion rio_bank2_mmio;
    MmioRegion pads_bank2_mmio;
    bool shared_mapped;
    uint32_t boot_mode;
    CamPortState ports[kNumCamPorts];
};

CamDriverState *g_cam = nullptr;

/* Verify RP1 BAR1 responds (unreachable PCIe reads all-ones). */
bool rp1_responding(const MmioRegion &reg, uint32_t off) noexcept {
    return reg.rd32(off) != 0xFFFFFFFFu;
}

/* Power CAM0 (GPIO 34) or CAM1 (GPIO 46) regulator via RP1 Bank 2 SYS_RIO. */
void set_cam_power(CamDriverState &s, const CamPortConfig &cfg, bool enable) noexcept {
    const uint32_t bit = bank2_rio_bit(cfg.power_gpio);
    const uint32_t ctrl_off = bank2_gpio_ctrl_off(cfg.power_gpio);
    const uint32_t pad_off = bank2_pad_off(cfg.power_gpio);

    const uint32_t ctrl0 = s.io_bank2_mmio.rd32(ctrl_off);
    const uint32_t pad0 = s.pads_bank2_mmio.rd32(pad_off);
    if (ctrl0 == 0xFFFFFFFFu && pad0 == 0xFFFFFFFFu) return;

    /* Drive level first, then output enable, then select SYS_RIO (glitch-free). */
    s.rio_bank2_mmio.wr32((enable ? kRioSetAlias : kRioClrAlias) + kRioOut, bit);
    s.rio_bank2_mmio.wr32(kRioSetAlias + kRioOe, bit);
    s.pads_bank2_mmio.wr32(pad_off, (pad0 & ~kPadOutDisable) | kPadDrive4mA);
    s.io_bank2_mmio.wr32(ctrl_off, (ctrl0 & ~kGpioCtrlFuncselMask) | kFuncselSysRio);
    platform::dsb_sy();
}

/* Mux CAM0 (GPIO 38/39 -> i2c6) or CAM1 (GPIO 40/41 -> i2c4) pins on RP1 Bank 2. */
void configure_cam_i2c_pinmux(CamDriverState &s, const CamPortConfig &cfg) noexcept {
    const uint32_t gpios[2] = {cfg.i2c_sda_gpio, cfg.i2c_scl_gpio};
    for (uint32_t gpio : gpios) {
        const uint32_t ctrl_off = bank2_gpio_ctrl_off(gpio);
        const uint32_t pad_off = bank2_pad_off(gpio);
        const uint32_t ctrl0 = s.io_bank2_mmio.rd32(ctrl_off);
        const uint32_t pad0 = s.pads_bank2_mmio.rd32(pad_off);
        if (ctrl0 == 0xFFFFFFFFu && pad0 == 0xFFFFFFFFu) continue;

        /* I2C open-drain lines: output enabled, input enabled, pull-up enabled, schmitt on. */
        const uint32_t pad_new = (pad0 & ~(kPadOutDisable | kPadPullDownEnable)) |
                                 kPadInputEnable | kPadPullUpEnable | kPadSchmittEnable | kPadDrive4mA;
        s.pads_bank2_mmio.wr32(pad_off, pad_new);
        s.io_bank2_mmio.wr32(ctrl_off, (ctrl0 & ~kGpioCtrlFuncselMask) |
                                           (cfg.i2c_funcsel & kGpioCtrlFuncselMask));
    }
    platform::dsb_sy();
}

/* Enable RP1 clk_mipi0_cfg / clk_mipi1_cfg (auxsrc=0 xosc 50 MHz, div_int=2 -> 25 MHz). */
void enable_mipi_cfg_clock(CamDriverState &s, const CamPortConfig &cfg) noexcept {
    const uint32_t ctrl0 = s.clocks_mmio.rd32(cfg.clk_ctrl_off);
    if (ctrl0 == 0xFFFFFFFFu) return;
    /* Disable briefly before updating divider, set auxsrc=0, div_int=2 (25 MHz <= 50 MHz max) */
    s.clocks_mmio.wr32(cfg.clk_ctrl_off, ctrl0 & ~kClkCtrlEnable);
    platform::dsb_sy();
    kext_delay_us(5u);
    s.clocks_mmio.wr32(cfg.clk_div_int_off, 2u);
    const uint32_t ctrl1 = (ctrl0 & ~kClkCtrlAuxSrcMask) | kClkCtrlEnable;
    s.clocks_mmio.wr32(cfg.clk_ctrl_off, ctrl1);
    platform::dsb_sy();
    kext_delay_us(10u);
}

bool map_shared_rp1(CamDriverState &s) noexcept {
    if (s.shared_mapped) return true;
    s.rp1_bar1 = pectin::rp1::base();
    if (s.rp1_bar1 == 0ULL) {
        vlog("[pectin:camera] RP1 BAR1 unavailable -> camera init skipped\n");
        return false;
    }
    if (!s.clocks_mmio.map(s.rp1_bar1 + kRp1ClocksOffset, 0x1000u) ||
        !s.io_bank2_mmio.map(s.rp1_bar1 + kRp1IoBank2Offset, 0x200u) ||
        !s.rio_bank2_mmio.map(s.rp1_bar1 + kRp1SysRio2Offset, 0x4000u) ||
        !s.pads_bank2_mmio.map(s.rp1_bar1 + kRp1PadsBank2Offset, 0x200u)) {
        vlog("[pectin:camera] Failed to map RP1 clocks/Bank2 GPIO MMIO\n");
        return false;
    }
    if (!rp1_responding(s.io_bank2_mmio, bank2_gpio_ctrl_off(34u))) {
        vlog("[pectin:camera] RP1 Bank2 MMIO returned 0xFFFFFFFF -> aborting\n");
        return false;
    }
    s.shared_mapped = true;
    return true;
}

bool map_port_mmio(CamDriverState &s, uint32_t port) noexcept {
    if (port >= kNumCamPorts) return false;
    CamPortState &ps = s.ports[port];
    if (ps.mmio_mapped) return true;
    const CamPortConfig &cfg = kCamPorts[port];
    if (!ps.i2c_mmio.map(s.rp1_bar1 + cfg.i2c_offset, 0x1000u) ||
        !ps.csi2_mmio.map(s.rp1_bar1 + cfg.csi2_offset, 0x1000u) ||
        !ps.dphy_mmio.map(s.rp1_bar1 + cfg.dphy_offset, 0x1000u) ||
        !ps.mipicfg_mmio.map(s.rp1_bar1 + cfg.mipicfg_offset, 0x1000u)) {
        vlog("[pectin:camera] %s: MMIO map failed\n", cfg.name);
        return false;
    }
    ps.mmio_mapped = true;
    return true;
}

void dump_port_diagnostics_locked(CamDriverState &s, uint32_t port) noexcept {
    if (port >= kNumCamPorts) return;
    const CamPortConfig &cfg = kCamPorts[port];
    const CamPortState &ps = s.ports[port];
    if (!ps.mmio_mapped) return;

    const uint32_t dphy_ver   = ps.dphy_mmio.rd32(kDphyVersion);
    const uint32_t dphy_rx    = ps.dphy_mmio.rd32(kDphyPhyRx);
    const uint32_t dphy_stop  = ps.dphy_mmio.rd32(kDphyPhyStopState);
    const uint32_t mipi_cfg   = ps.mipicfg_mmio.rd32(kMipiCfgCfg);
    const uint32_t mipi_ints  = ps.mipicfg_mmio.rd32(kMipiCfgInts);
    const uint32_t csi_stat   = ps.csi2_mmio.rd32(kCsi2Status);
    const uint32_t disc_ovf   = ps.csi2_mmio.rd32(kCsi2DiscardsOverflow);
    const uint32_t disc_inact = ps.csi2_mmio.rd32(kCsi2DiscardsInactive);
    const uint32_t disc_unm   = ps.csi2_mmio.rd32(kCsi2DiscardsUnmatch);
    const uint32_t disc_len   = ps.csi2_mmio.rd32(kCsi2DiscardsLenLim);
    const uint32_t ch0_ctrl   = ps.csi2_mmio.rd32(csi2_ch_ctrl(0u));
    const uint32_t ch0_addr0  = ps.csi2_mmio.rd32(csi2_ch_addr0(0u));
    const uint32_t ch0_dbg    = ps.csi2_mmio.rd32(csi2_ch_debug(0u));
    const uint32_t ch0_fsize  = ps.csi2_mmio.rd32(csi2_ch_frame_size(0u));

    vlog("[pectin:camera] %s DIAG: DPHY ver=0x%08x rx=0x%08x stop=0x%08x | MIPICFG cfg=0x%x ints=0x%x\n",
         cfg.name, dphy_ver, dphy_rx, dphy_stop, mipi_cfg, mipi_ints);
    vlog("[pectin:camera] %s DIAG: CSI2 status=0x%08x ch0_ctrl=0x%08x addr0=0x%08x ch0_dbg=0x%08x fsize=0x%08x | "
         "discards(ovf=%u inact=%u unm=0x%08x[dt=0x%02x cnt=%u] len=%u)\n",
         cfg.name, csi_stat, ch0_ctrl, ch0_addr0, ch0_dbg, ch0_fsize,
         disc_ovf, disc_inact, disc_unm, (disc_unm >> 24) & 0xFFu, disc_unm & 0xFFFFFFu, disc_len);
}

void probe_single_port_locked(CamDriverState &s, uint32_t port) noexcept {
    const CamPortConfig &cfg = kCamPorts[port];
    CamPortState &ps = s.ports[port];
    if (!map_port_mmio(s, port)) return;

    /* 1. Enable MIPI cfg clock and select CSI mode in MIPICFG */
    enable_mipi_cfg_clock(s, cfg);
    ps.mipicfg_mmio.wr32(kMipiCfgCfg, kMipiCfgSelCsi);
    platform::dsb_sy();
    ps.dphy_version = ps.dphy_mmio.rd32(kDphyVersion);

    /* 2. Log pre-existing Bank 2 GPIO pinmux, then configure I2C + power rail */
    const uint32_t pwr_before = s.io_bank2_mmio.rd32(bank2_gpio_ctrl_off(cfg.power_gpio));
    const uint32_t sda_before = s.io_bank2_mmio.rd32(bank2_gpio_ctrl_off(cfg.i2c_sda_gpio));
    const uint32_t scl_before = s.io_bank2_mmio.rd32(bank2_gpio_ctrl_off(cfg.i2c_scl_gpio));
    configure_cam_i2c_pinmux(s, cfg);
    set_cam_power(s, cfg, true);
    ps.power_on = true;
    /* Sony/OmniVision sensor power-on reset & 24 MHz oscillator settle time */
    kpi_IOSleep(15u);

    /* 3. Initialize DW-I2C master at 100 kHz Standard Mode for maximum ribbon margin */
    MmioBusAdapter i2c_bus{&ps.i2c_mmio};
    KextI2c i2c(i2c_bus, kext_delay_us, kRp1ClkSysHz);
    if (!i2c.init(false)) {
        vlog("[pectin:camera] %s: DW-I2C init failed (off=0x%llx)\n", cfg.name,
             static_cast<unsigned long long>(cfg.i2c_offset));
        set_cam_power(s, cfg, false);
        ps.power_on = false;
        ps.probed = true;
        return;
    }

    /* 4. Auto-probe all 5 official Pi camera sensors */
    const bool found = probe_known_sensors(i2c, ps.probe);
    ps.probed = true;
    if (found && ps.probe.entry) {
        ps.ops = find_sensor_ops(ps.probe.id);
        /* Ensure detected sensor is cleanly in standby */
        if (ps.ops && ps.ops->set_stream) {
            (void)ps.ops->set_stream(i2c, false);
        }
        vlog("[pectin:camera] %s: FOUND %s (id_reg=0x%04x addr=0x%02x lanes=%u link=%uMHz%s%s) "
             "DPHY=0x%08x gpio_before=(pwr=0x%x sda=0x%x scl=0x%x)\n",
             cfg.name, ps.probe.entry->model_label, ps.probe.raw_id_reg, ps.probe.entry->i2c_addr,
             ps.probe.entry->mipi_lanes, ps.probe.entry->link_freq_mhz,
             ps.probe.vcm_present ? " +DW9807_VCM" : "",
             ps.probe.mono ? " [MONO]" : "",
             ps.dphy_version, pwr_before, sda_before, scl_before);
    } else {
        /* No sensor responded: power down regulator to save power and avoid floating lines */
        set_cam_power(s, cfg, false);
        ps.power_on = false;
        vlog("[pectin:camera] %s: no sensor detected (DPHY=0x%08x last_i2c_abrt=0x%x "
             "gpio_before=(pwr=0x%x sda=0x%x scl=0x%x))\n",
             cfg.name, ps.dphy_version, i2c.last_abort_source(),
             pwr_before, sda_before, scl_before);
    }
}

bool stop_capture_locked(CamDriverState &s, uint32_t port) noexcept {
    if (port >= kNumCamPorts) return false;
    CamPortState &ps = s.ports[port];
    if (!ps.mmio_mapped) return false;

    if (ps.streaming) {
        /* Stop sensor stream first so D-PHY returns cleanly to LP-11 */
        if (ps.ops && ps.ops->set_stream) {
            MmioBusAdapter i2c_bus{&ps.i2c_mmio};
            KextI2c i2c(i2c_bus, kext_delay_us, kRp1ClkSysHz);
            if (i2c.init(false)) {
                (void)ps.ops->set_stream(i2c, false);
            }
        }
        /* Retire channel 0 before masking interrupts */
        MmioBusAdapter csi2_bus{&ps.csi2_mmio};
        csi2_stop_channel(csi2_bus, 0u);
        ps.csi2_mmio.wr32(kCsi2IrqMask, 0u);
        ps.csi2_mmio.wr32(kCsi2Status, 0xFFFFFFFFu);
        ps.mipicfg_mmio.wr32(kMipiCfgInte, 0u);
        MmioBusAdapter dphy_bus{&ps.dphy_mmio};
        dphy_stop_rx(dphy_bus);
        platform::dsb_sy();
        ps.streaming = false;
    }
    return true;
}

bool start_capture_locked(CamDriverState &s, uint32_t port, uint32_t mode_idx,
                          bool test_pattern) noexcept {
    if (port >= kNumCamPorts) return false;
    const CamPortConfig &cfg = kCamPorts[port];
    CamPortState &ps = s.ports[port];
    if (!ps.probed || !ps.probe.entry || !ps.ops || !ps.probe.entry->full_mode_init_ready) {
        vlog("[pectin:camera] %s: start_capture unavailable (probed=%u id=%u)\n",
             cfg.name, ps.probed ? 1u : 0u, static_cast<uint32_t>(ps.probe.id));
        return false;
    }
    if (ps.streaming) {
        (void)stop_capture_locked(s, port);
    }
    if (!ps.power_on) {
        set_cam_power(s, cfg, true);
        ps.power_on = true;
        kpi_IOSleep(15u);
    }

    /* 1. Program sensor registers in standby */
    MmioBusAdapter i2c_bus{&ps.i2c_mmio};
    KextI2c i2c(i2c_bus, kext_delay_us, kRp1ClkSysHz);
    if (!i2c.init(false)) {
        vlog("[pectin:camera] %s: I2C init failed before mode config\n", cfg.name);
        return false;
    }
    CamModeSpec mode{};
    const I2cStatus m_st = ps.ops->init_mode(i2c, mode_idx, test_pattern, mode);
    if (m_st != I2cStatus::Ok) {
        vlog("[pectin:camera] %s: sensor init_mode(%u) failed (st=%u abrt=0x%x)\n",
             cfg.name, mode_idx, static_cast<uint32_t>(m_st), i2c.last_abort_source());
        return false;
    }
    ps.active_mode = mode;

    /* 2. Compute 64-byte cache-safe stride & allocate ping-pong uncached DMA buffers */
    const uint32_t stride = compute_csi_packed_stride(mode.width, mode.bpp);
    uint64_t frame_bytes_u64 = 0ULL;
    if (!platform::checked_mul_u64(stride, mode.height, frame_bytes_u64) ||
        frame_bytes_u64 == 0ULL || frame_bytes_u64 > (16ULL * 1024ULL * 1024ULL)) {
        vlog("[pectin:camera] %s: invalid frame size (%ux%u stride=%u)\n",
             cfg.name, mode.width, mode.height, stride);
        return false;
    }
    const uint32_t frame_bytes = static_cast<uint32_t>(frame_bytes_u64);
    for (uint32_t i = 0; i < kRingBufCount; ++i) {
        if (!ps.ring[i].valid() || ps.ring[i].size_bytes < frame_bytes) {
            if (!ps.ring[i].alloc(frame_bytes, 4096u)) {
                vlog("[pectin:camera] %s: DMA ring[%u] alloc (%u B) failed\n", cfg.name, i, frame_bytes);
                return false;
            }
        }
    }
    ps.stride_bytes = stride;
    ps.frame_bytes = frame_bytes;
    ps.active_buf_idx = 0u;
    ps.ready_buf_idx = 0u;
    ps.have_completed_frame = false;
    ps.frames_captured = 0ULL;

    /* 3. Start RP1 D-PHY into LP-11 BEFORE enabling sensor streaming */
    enable_mipi_cfg_clock(s, cfg);
    ps.mipicfg_mmio.wr32(kMipiCfgCfg, kMipiCfgSelCsi);
    ps.mipicfg_mmio.wr32(kMipiCfgInte, kMipiCfgIntCsiDma | kMipiCfgIntCsiHost);

    MmioBusAdapter dphy_bus{&ps.dphy_mmio};
    if (!dphy_start_rx(dphy_bus, kext_delay_us, ps.probe.entry->mipi_lanes,
                       ps.probe.entry->link_freq_mhz, ps.dphy_hsfreq_code)) {
        vlog("[pectin:camera] %s: D-PHY start failed (lanes=%u freq=%uMHz)\n",
             cfg.name, ps.probe.entry->mipi_lanes, ps.probe.entry->link_freq_mhz);
        return false;
    }

    /* 4. Arm the first buffer. Completion processing owns subsequent buffers. */
    MmioBusAdapter csi2_bus{&ps.csi2_mmio};
    csi2_stop_channel(csi2_bus, 0u);
    ps.csi2_mmio.wr32(kCsi2IrqMask, kCsi2IrqMaskAll);
    ps.csi2_mmio.wr32(kCsi2Ctrl, kCsi2CtrlEopIsEol);
    ps.csi2_mmio.wr32(kCsi2Qos, 0u);
    ps.csi2_mmio.wr32(kCsi2Status, 0xFFFFFFFFu);

    const uint64_t dma0 = platform::phys_to_rp1_dma(ps.ring[0].phys);
    const uint32_t ch_ctrl = csi2_start_channel_and_arm(
        csi2_bus, 0u, mode.mipi_dt, mode.width, mode.height, dma0, stride, frame_bytes);
    platform::dsb_sy();

    /* 5. Enable sensor streaming (LP-11 -> HS transition) */
    const I2cStatus s_st = ps.ops->set_stream(i2c, true);
    if (s_st != I2cStatus::Ok) {
        vlog("[pectin:camera] %s: sensor stream_on failed (st=%u abrt=0x%x)\n",
             cfg.name, static_cast<uint32_t>(s_st), i2c.last_abort_source());
        csi2_stop_channel(csi2_bus, 0u);
        dphy_stop_rx(dphy_bus);
        return false;
    }

    ps.streaming = true;
    vlog("[pectin:camera] %s: STREAMING %s (%ux%u RAW%u DT=0x%02x stride=%uB hsfreq=0x%02x ch_ctrl=0x%08x dma0=0x%llx)\n",
         cfg.name, mode.name, mode.width, mode.height, mode.bpp, mode.mipi_dt,
         stride, ps.dphy_hsfreq_code, ch_ctrl, static_cast<unsigned long long>(dma0));
    return true;
}

bool poll_frame_locked(CamDriverState &s, uint32_t port) noexcept {
    if (port >= kNumCamPorts) return false;
    CamPortState &ps = s.ports[port];
    if (!ps.streaming) return false;

    const uint32_t st = ps.csi2_mmio.rd32(kCsi2Status);
    const uint32_t fe_bits = csi2_status_irq_fe(0u) | csi2_status_irq_fe_ack(0u);
    if ((st & fe_bits) == 0u) return false;

    /* Clear latched channel 0 status bits and flip ping-pong buffer */
    ps.csi2_mmio.wr32(kCsi2Status, st & csi2_status_irq_ch_mask(0u));
    platform::dsb_ld();

    const uint32_t completed = ps.active_buf_idx;
    const uint32_t next = (completed + 1u) % kRingBufCount;
    MmioBusAdapter csi2_bus{&ps.csi2_mmio};
    csi2_program_dma_buffer(csi2_bus, 0u, platform::phys_to_rp1_dma(ps.ring[next].phys),
                            ps.stride_bytes, ps.frame_bytes);
    platform::dsb_sy();

    ps.ready_buf_idx = completed;
    ps.active_buf_idx = next;
    ps.have_completed_frame = true;
    ++ps.frames_captured;
    return true;
}

/* Modes 2 and 3 exercise one sensor that supports live capture. */
void run_capture_selftest(CamDriverState &s, uint32_t port) noexcept {
    const CamPortConfig &cfg = kCamPorts[port];
    vlog("[pectin:camera] %s: starting CSI-2 capture self-test\n", cfg.name);

    {
        platform::ScopedIoLock guard(s.lock);
        if (!start_capture_locked(s, port, 0u, /*test_pattern=*/false)) {
            vlog("[pectin:camera] %s: capture self-test aborted (start_capture failed)\n", cfg.name);
            return;
        }
    }

    bool got_frame = false;
    for (uint32_t ms = 0; ms < 500u; ms += 5u) {
        kpi_IOSleep(5u);
        platform::ScopedIoLock guard(s.lock);
        if (poll_frame_locked(s, port)) {
            got_frame = true;
            if (s.ports[port].frames_captured >= 2ULL) break;
        }
    }

    platform::ScopedIoLock guard(s.lock);
    dump_port_diagnostics_locked(s, port);
    CamPortState &ps = s.ports[port];
    if (got_frame && ps.have_completed_frame) {
        const uint8_t *buf = ps.ring[ps.ready_buf_idx].as<const uint8_t>();
        uint32_t nonzero = 0u;
        uint32_t hash = 0x811c9dc5u;
        const uint32_t sample_len = (ps.frame_bytes < 4096u) ? ps.frame_bytes : 4096u;
        for (uint32_t i = 0; i < sample_len; ++i) {
            if (buf[i] != 0u) ++nonzero;
            hash = (hash ^ buf[i]) * 16777619u;
        }
        vlog("[pectin:camera] %s: capture self-test passed: frames=%llu sample_nonzero=%u/%u fnv1a=0x%08x\n",
             cfg.name, static_cast<unsigned long long>(ps.frames_captured),
             nonzero, sample_len, hash);
    } else {
        vlog("[pectin:camera] %s: capture self-test timed out waiting for frame end (frames=%llu)\n",
             cfg.name, static_cast<unsigned long long>(ps.frames_captured));
    }
    (void)stop_capture_locked(s, port);
}

void camera_probe_thread(void *arg) noexcept {
    auto *s = reinterpret_cast<CamDriverState *>(arg);
    if (!s) return;

    /* Allow RP1 to settle before accessing its camera ports. */
    kpi_IOSleep(100u);

    {
        platform::ScopedIoLock guard(s->lock);
        if (!map_shared_rp1(*s)) return;
        for (uint32_t p = 0; p < kNumCamPorts; ++p) {
            probe_single_port_locked(*s, p);
        }
    }

    if (s->boot_mode >= 2u) {
        for (uint32_t p = 0; p < kNumCamPorts; ++p) {
            if (s->ports[p].probe.entry && s->ports[p].probe.entry->full_mode_init_ready) {
                run_capture_selftest(*s, p);
                break;
            }
        }
    }

    if (s->boot_mode == 1u || s->boot_mode >= 3u) {
        (void)pectin::cam::uvc::register_bridge();
    }
}

}  // namespace

bool init() noexcept {
    int is_pi5 = 0;
    if (!kpi_PE_parse_boot_argn("pectin_pi5", &is_pi5, sizeof(is_pi5)) || is_pi5 != 1) {
        return false;
    }
    uint32_t mode = kDefaultBootMode;
    (void)kpi_PE_parse_boot_argn("pectin_cam", &mode, sizeof(mode));
    if (mode == 0u) {
        klog("[pectin:camera] Disabled via boot-arg (pectin_cam=0)\n");
        return false;
    }
    if (g_cam) return true;

    auto *s = reinterpret_cast<CamDriverState *>(kpi_IOMallocData(sizeof(CamDriverState)));
    if (!s) {
        vlog("[pectin:camera] Failed to allocate CamDriverState\n");
        return false;
    }
    mem_zero(s, sizeof(CamDriverState));
    s->lock = kpi_IOLockAlloc();
    if (!s->lock) {
        kpi_IOFreeData(s, sizeof(CamDriverState));
        return false;
    }
    s->boot_mode = mode;
    g_cam = s;

    /* Run probe on a detached kernel thread so missing cameras never delay boot */
    if (!kpi_IOCreateThread(camera_probe_thread, s)) {
        vlog("[pectin:camera] Failed to spawn probe thread\n");
        return false;
    }
    vlog("[pectin:camera] CAM0 and CAM1 probe queued (mode %u)\n", mode);
    return true;
}

bool is_sensor_present(uint32_t port) noexcept {
    if (!g_cam || port >= kNumCamPorts) return false;
    platform::ScopedIoLock guard(g_cam->lock);
    return g_cam->ports[port].probed && g_cam->ports[port].probe.id != SensorId::None;
}

bool get_port_info(uint32_t port, CamPortStatus &out) noexcept {
    out = {};
    if (!g_cam || port >= kNumCamPorts) return false;
    platform::ScopedIoLock guard(g_cam->lock);
    const CamPortState &ps = g_cam->ports[port];
    out.probed = ps.probed;
    out.present = (ps.probe.id != SensorId::None);
    out.streaming = ps.streaming;
    out.mono = ps.probe.mono;
    out.vcm_present = ps.probe.vcm_present;
    out.sensor_id = ps.probe.id;
    out.raw_chip_id = ps.probe.raw_id_reg;
    out.dphy_version = ps.dphy_version;
    out.width = ps.active_mode.width;
    out.height = ps.active_mode.height;
    out.stride_bytes = ps.stride_bytes;
    out.frame_bytes = ps.frame_bytes;
    out.frames_captured = ps.frames_captured;
    out.latest_frame_seq = ps.frames_captured;
    return true;
}

bool start_capture(uint32_t port, uint32_t mode_idx, bool test_pattern) noexcept {
    if (!g_cam || port >= kNumCamPorts) return false;
    platform::ScopedIoLock guard(g_cam->lock);
    return start_capture_locked(*g_cam, port, mode_idx, test_pattern);
}

bool stop_capture(uint32_t port) noexcept {
    if (!g_cam || port >= kNumCamPorts) return false;
    platform::ScopedIoLock guard(g_cam->lock);
    return stop_capture_locked(*g_cam, port);
}

bool poll_completed_frame(uint32_t port, const uint8_t *&out_va, uint32_t &out_stride,
                          uint32_t &out_w, uint32_t &out_h, uint64_t &out_seq) noexcept {
    out_va = nullptr;
    out_stride = 0u;
    out_w = 0u;
    out_h = 0u;
    out_seq = 0ULL;
    if (!g_cam || port >= kNumCamPorts) return false;
    platform::ScopedIoLock guard(g_cam->lock);
    (void)poll_frame_locked(*g_cam, port);
    const CamPortState &ps = g_cam->ports[port];
    if (!ps.have_completed_frame) return false;
    out_va = ps.ring[ps.ready_buf_idx].as<const uint8_t>();
    out_stride = ps.stride_bytes;
    out_w = ps.active_mode.width;
    out_h = ps.active_mode.height;
    out_seq = ps.frames_captured;
    return out_va != nullptr;
}

bool set_exposure_lines(uint32_t port, uint32_t lines) noexcept {
    if (!g_cam || port >= kNumCamPorts) return false;
    platform::ScopedIoLock guard(g_cam->lock);
    CamPortState &ps = g_cam->ports[port];
    if (!ps.mmio_mapped || !ps.ops || !ps.ops->set_exposure || !ps.power_on) return false;
    MmioBusAdapter i2c_bus{&ps.i2c_mmio};
    KextI2c i2c(i2c_bus, kext_delay_us, kRp1ClkSysHz);
    if (!i2c.init(false)) return false;
    const uint16_t vts = ps.active_mode.vts_default ? ps.active_mode.vts_default : 1763u;
    return ps.ops->set_exposure(i2c, lines, vts) == I2cStatus::Ok;
}

bool set_analog_gain_x256(uint32_t port, uint32_t gain_x256) noexcept {
    if (!g_cam || port >= kNumCamPorts) return false;
    platform::ScopedIoLock guard(g_cam->lock);
    CamPortState &ps = g_cam->ports[port];
    if (!ps.mmio_mapped || !ps.ops || !ps.ops->set_analog_gain || !ps.power_on) return false;
    MmioBusAdapter i2c_bus{&ps.i2c_mmio};
    KextI2c i2c(i2c_bus, kext_delay_us, kRp1ClkSysHz);
    if (!i2c.init(false)) return false;
    return ps.ops->set_analog_gain(i2c, gain_x256) == I2cStatus::Ok;
}

void dump_diagnostics(uint32_t port) noexcept {
    if (!g_cam || port >= kNumCamPorts) return;
    platform::ScopedIoLock guard(g_cam->lock);
    dump_port_diagnostics_locked(*g_cam, port);
}

}  // namespace pectin::cam
