/* Raspberry Pi 5 cooling fan: FAN_PWM = RP1 GPIO45 = RP1 PWM1 channel 3.
 *
 * Register layout from Linux (raspberrypi/linux rpi-6.12.y):
 *  - drivers/pinctrl/pinctrl-rp1.c: io_bank @ RP1+0xd0000, sys_rio @ +0xe0000, pads @ +0xf0000; bank 2
 *    holds GPIO 34..53 at +0x8000 in each region (pads at +0x8004). Per pin: STATUS at j*8, CTRL at
 *    j*8+4 (FUNCSEL = bits 4:0; GPIO45: 0 = pwm1, 5 = SYS_RIO), pad at j*4 (bit 6 IE, bit 7 OD).
 *    RIO: OUT 0x0, OE 0x4, NOSYNC_IN 0x8, with atomic SET (+0x2000) and CLR (+0x3000) aliases.
 *  - drivers/pwm/pwm-rp1.c: PWM1 @ RP1+0x9c000. GLOBAL_CTRL 0x0 (bit n = channel n enable,
 *    bit 31 = SET_UPDATE), CHANNEL_CTRL(n) 0x14+n*16 (BIT8|BIT0 default mode, bit 3 = invert),
 *    RANGE(n) 0x18+n*16, DUTY(n) 0x20+n*16. Firmware RPM at +0x3c (rpm-offset in the Pi 5 DT).
 *  - drivers/clk/clk-rp1.c: clocks_main @ RP1+0x18000. CLK_PWM1_CTRL 0x84 (bit 11 ENABLE,
 *    AUXSRC bits 9:5; aux parent 2 = xosc 50 MHz), DIV_INT 0x88, DIV_FRAC 0x8c. rp1.dtsi assigns 50 MHz.
 *  - bcm2712-rpi-5-b.dts: pwms = <&rp1_pwm1 3 41566 PWM_POLARITY_INVERTED> (24 kHz, pin low = fan on),
 *    cooling-levels 0/75/125/175/250 at 50/60/67.5/75 C trips with 5 C hysteresis.
 */
#include "fan_control.hpp"
#include "boot_device.hpp"
#include "platform.hpp"
#include "rp1.hpp"
#include "v3d_service.hpp"
#include "vc_mailbox.hpp"
#include "vma2_kpi.hpp"

namespace pectin::fan {

namespace {

inline constexpr uint64_t kRp1IoBank2 = 0xd8000ULL;
inline constexpr uint64_t kRp1SysRio2 = 0xe8000ULL;
inline constexpr uint64_t kRp1PadsBank2 = 0xf8000ULL;
inline constexpr uint64_t kRp1Pwm1 = 0x9c000ULL;
inline constexpr uint64_t kRp1Clocks = 0x18000ULL;

inline constexpr uint32_t kFanPinIdx = 45u - 34u; /* GPIO45 within bank 2 */
inline constexpr uint32_t kFanBit = 1u << kFanPinIdx;

inline constexpr uint32_t kGpioCtrl = kFanPinIdx * 8u + 4u;
inline constexpr uint32_t kCtrlFuncselMask = 0x1Fu;
inline constexpr uint32_t kFuncselPwm1 = 0u;
inline constexpr uint32_t kFuncselSysRio = 5u;

inline constexpr uint32_t kRioOut = 0x00u;
inline constexpr uint32_t kRioOe = 0x04u;
inline constexpr uint32_t kRioNosyncIn = 0x08u;
inline constexpr uint32_t kRioSetAlias = 0x2000u;
inline constexpr uint32_t kRioClrAlias = 0x3000u;

inline constexpr uint32_t kPadReg = 0x04u + kFanPinIdx * 4u;
inline constexpr uint32_t kPadInputEnable = 1u << 6;
inline constexpr uint32_t kPadOutDisable = 1u << 7;

inline constexpr uint32_t kPwmChan = 3u;
inline constexpr uint32_t kPwmGlobalCtrl = 0x000u;
inline constexpr uint32_t kPwmChanCtrl = 0x014u + kPwmChan * 16u;
inline constexpr uint32_t kPwmRange = 0x018u + kPwmChan * 16u;
inline constexpr uint32_t kPwmDuty = 0x020u + kPwmChan * 16u;
inline constexpr uint32_t kPwmTach = 0x03cu;
inline constexpr uint32_t kPwmChanDefault = (1u << 8) | (1u << 0);
inline constexpr uint32_t kPwmInvert = 1u << 3;
inline constexpr uint32_t kPwmSetUpdate = 1u << 31;

inline constexpr uint32_t kClkPwm1Ctrl = 0x84u;
inline constexpr uint32_t kClkPwm1DivInt = 0x88u;
inline constexpr uint32_t kClkPwm1DivFrac = 0x8cu;
inline constexpr uint32_t kClkEnable = 1u << 11;
inline constexpr uint32_t kClkAuxSrcMask = 0x3E0u;
inline constexpr uint32_t kClkAuxSrcXosc = 2u << 5;

struct FanState {
    MmioRegion gpio, rio, pads, pwm, clk;
    Controller control;
    IOLock *lock;
    bool pwm_ok;
};

FanState g_fan{};

void full_cooling() noexcept {
    g_fan.rio.wr32(kRioClrAlias + kRioOut, kFanBit);
    g_fan.rio.wr32(kRioSetAlias + kRioOe, kFanBit);
    const auto pad = g_fan.pads.rd32(kPadReg);
    g_fan.pads.wr32(kPadReg, (pad & ~kPadOutDisable) | kPadInputEnable);
    const auto ctrl = g_fan.gpio.rd32(kGpioCtrl);
    g_fan.gpio.wr32(kGpioCtrl, (ctrl & ~kCtrlFuncselMask) | kFuncselSysRio);
}

void set_level(uint32_t level) noexcept {
    const auto period = bootdev::cooling().period_ns;
    g_fan.pwm.wr32(kPwmDuty, pwm_ticks(period, level));
    g_fan.pwm.wr32(kPwmGlobalCtrl, g_fan.pwm.rd32(kPwmGlobalCtrl) | kPwmSetUpdate);
}

/* Fraction (per mille) of samples in which the fan pad reads high. */
uint32_t sample_pad_high_permille() noexcept {
    constexpr uint32_t kSamples = 4000u;
    uint32_t high = 0u;
    for (uint32_t i = 0; i < kSamples; ++i) {
        if (g_fan.rio.rd32(kRioNosyncIn) & kFanBit) ++high;
        if ((i & 63u) == 63u) udelay(3u); /* spread the samples over many 41.6 us PWM periods */
    }
    return (high * 1000u) / kSamples;
}

bool start_pwm(uint64_t rp1, uint32_t period_ns) noexcept {
    if (!g_fan.pwm.map(rp1 + kRp1Pwm1, 0x100u) || !g_fan.clk.map(rp1 + kRp1Clocks, 0x100u))
        return false;
    const auto global = g_fan.pwm.rd32(kPwmGlobalCtrl);
    const auto ctrl = g_fan.clk.rd32(kClkPwm1Ctrl);
    // Never reprogram the shared clock under another PWM channel.
    if ((global & 7u) || ctrl == UINT32_MAX) return false;
    const auto source = (ctrl & ~(kClkEnable | kClkAuxSrcMask)) | kClkAuxSrcXosc;
    g_fan.clk.wr32(kClkPwm1Ctrl, ctrl & ~kClkEnable);
    udelay(10);
    g_fan.clk.wr32(kClkPwm1DivInt, 1);
    g_fan.clk.wr32(kClkPwm1DivFrac, 0);
    g_fan.clk.wr32(kClkPwm1Ctrl, source);
    udelay(10);
    g_fan.clk.wr32(kClkPwm1Ctrl, source | kClkEnable);
    udelay(10);

    // Check the electrical path briefly, without an RPM sweep.
    g_fan.pwm.wr32(kPwmChanCtrl, kPwmChanDefault | kPwmInvert);
    g_fan.pwm.wr32(kPwmRange, (period_ns + 10u) / 20u);
    g_fan.pwm.wr32(kPwmDuty, pwm_ticks(period_ns,128));
    g_fan.pwm.wr32(kPwmGlobalCtrl, global | (1u << kPwmChan) | kPwmSetUpdate);
    auto gpio = g_fan.gpio.rd32(kGpioCtrl);
    g_fan.gpio.wr32(kGpioCtrl, (gpio & ~kCtrlFuncselMask) | kFuncselPwm1);
    udelay(2000);
    const auto high = sample_pad_high_permille();
    return high >= 150 && high <= 850;
}

void publish(const Controller &c) noexcept {
    auto *pe = kpi_IOService_getPlatform();
    if (!pe) return;
    const auto &s = c.state;
    kpi_IORegistryEntry_setPropBool(pe,"Pi5SoCTemperatureValid",s.temp_millic != 0);
    if (s.temp_millic) {
        kpi_IORegistryEntry_setPropU64(pe,"Pi5SoCTemperatureMilliC",s.temp_millic,64);
        kpi_IORegistryEntry_setPropU64(pe,"Pi5SoCTemperatureC",(s.temp_millic+500)/1000,64);
    }
    if (!s.active) return;
    constexpr const char *names[] = {"unobserved","stopped","starting","running","feedback lost","emergency"};
    kpi_IORegistryEntry_setPropStr(pe,"Pi5FanState",names[static_cast<unsigned>(c.condition)]);
    kpi_IORegistryEntry_setPropStr(pe,"Pi5FanMode",!g_fan.pwm_ok ? "full" : s.manual ? "manual" : "automatic");
    kpi_IORegistryEntry_setPropU64(pe,"Pi5FanDutyPercent",(s.duty*100+127)/255,32);
    kpi_IORegistryEntry_setPropU64(pe,"Pi5FanLevel",s.duty,32);
    kpi_IORegistryEntry_setPropBool(pe,"Pi5FanTachValid",s.measured);
    if (s.measured) kpi_IORegistryEntry_setPropU64(pe,"Pi5FanTach",s.tach_rpm,32);
    kpi_IORegistryEntry_setPropBool(pe,"Pi5FanControlAvailable",s.controllable);
    kpi_IORegistryEntry_setPropU64(pe,"Pi5FanRequestedRPM",s.requested_rpm,32);
    if (c.range.ready()) {
        kpi_IORegistryEntry_setPropU64(pe,"Pi5FanObservedLowRPM",c.range.low.rpm,32);
        kpi_IORegistryEntry_setPropU64(pe,"Pi5FanObservedHighRPM",c.range.high.rpm,32);
    }
}

void poll(bool initial = false) noexcept {
    const auto &cfg = bootdev::cooling();
    uint32_t temp = 0;
    if (!mbox::get_temperature(&temp) || temp >= 125000u) temp = 0;
    Controller copy;
    {
        platform::ScopedIoLock guard(g_fan.lock);
        auto &c = g_fan.control;
        if (g_fan.pwm_ok) {
            const auto prior = c.state.duty;
            const auto rpm = cfg.tach ? g_fan.pwm.rd32(kPwmTach) : UINT32_MAX;
            c.sample(cfg,temp,rpm);
            if (initial || prior != c.state.duty) set_level(c.state.duty);
        } else {
            c.state.temp_millic = temp;
        }
        copy = c;
    }
    publish(copy);
}

void fan_thread(void *) {
    const auto &cfg = bootdev::cooling();
    const auto period = cfg.valid ? cfg.poll_ms : 1000u;
    for (unsigned tick = 1; ; ++tick) {
        kpi_IOSleep(period);
        poll();
        if (!(tick & 1u)) v3d_svc::update_perf_stats();
    }
}

} // namespace

bool init() noexcept {
    const auto &cfg = bootdev::cooling();
    uint32_t mode = 3;
    kpi_PE_parse_boot_argn("pi5_fan", &mode, sizeof(mode));
    auto *pe = kpi_IOService_getPlatform();
    if (pe) {
        constexpr const char *routes[] = {"unknown","disabled","unmanaged","rp1-pwm1-gpio45"};
        kpi_IORegistryEntry_setPropStr(pe,"Pi5FanRoute",mode ? routes[static_cast<unsigned>(cfg.route)] : "external");
        kpi_IORegistryEntry_setPropBool(pe,"Pi5FanCurveValid",cfg.valid);
    }
    g_fan.lock = kpi_IOLockAlloc();
    const auto rp1 = rp1::base();
    auto &c = g_fan.control;
    if (rp1 && cfg.route == Route::Connector && mode && mode <= 3 &&
        g_fan.gpio.map(rp1 + kRp1IoBank2,0x100u) &&
        g_fan.rio.map(rp1 + kRp1SysRio2,0x4000u) &&
        g_fan.pads.map(rp1 + kRp1PadsBank2,0x100u) &&
        g_fan.gpio.rd32(kGpioCtrl) != UINT32_MAX && g_fan.pads.rd32(kPadReg) != UINT32_MAX) {
        full_cooling();
        c.state.active = true;
        g_fan.pwm_ok = g_fan.lock && mode != 1 && cfg.valid && start_pwm(rp1,cfg.period_ns);
        c.state.automatic = g_fan.pwm_ok;
        if (!g_fan.pwm_ok) {
            full_cooling();
            c.emergency(Condition::Emergency);
        }
    }
    if (!g_fan.lock) return false;
    poll(true);
    if (!kpi_IOCreateThread(fan_thread,nullptr)) {
        if (c.state.active) {
            full_cooling();
            g_fan.pwm_ok = false;
            c.state.automatic = false;
            c.emergency(Condition::Emergency);
            publish(c);
        }
        return false;
    }
    return c.state.active;
}

void query_telemetry(Telemetry &out) noexcept {
    platform::ScopedIoLock guard(g_fan.lock);
    out = g_fan.control.state;
}

Result request(void *client, bool mode, uint32_t value) noexcept {
    platform::ScopedIoLock guard(g_fan.lock);
    if (!g_fan.pwm_ok) return Result::Unavailable;
    return g_fan.control.request(client,mode,value,kpi_kauth_getuid() == 0);
}

void release(void *client) noexcept {
    platform::ScopedIoLock guard(g_fan.lock);
    g_fan.control.release(client);
}

} // namespace pectin::fan
