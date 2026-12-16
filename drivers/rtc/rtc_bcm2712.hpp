#pragma once
/* Raspberry Pi 5 (DA9091 PMIC via VideoCore Mailbox) native macOS IORTC driver.
 *
 * Protocol verified against raspberrypi/linux:
 *   - include/soc/bcm2835/raspberrypi-firmware.h:
 *       RPI_FIRMWARE_GET_RTC_REG = 0x00030087
 *       RPI_FIRMWARE_SET_RTC_REG = 0x00038087
 *   - drivers/rtc/rtc-rpi.c:
 *       enum { RTC_TIME, RTC_ALARM, RTC_ALARM_PENDING, RTC_ALARM_ENABLE,
 *              RTC_BBAT_CHG_VOLTS, RTC_BBAT_CHG_VOLTS_MIN, RTC_BBAT_CHG_VOLTS_MAX,
 *              RTC_BBAT_VOLTS };
 *
 * Pure framing, epoch validation, battery telemetry formatting, and write-back
 * rate-limiting helpers live in this header so both the freestanding kext and
 * host ASan/UBSan unit tests exercise the exact same code.
 */

#include <stddef.h>
#include <stdint.h>

namespace pectin::rtc {

/* VideoCore Property Mailbox RTC tags & message layout (8 x u32 = 32 bytes) */
inline constexpr uint32_t kMboxTagGetRtcReg   = 0x00030087u;
inline constexpr uint32_t kMboxTagSetRtcReg   = 0x00038087u;
inline constexpr uint32_t kMboxStatusRequest  = 0x00000000u;
inline constexpr uint32_t kMboxStatusSuccess  = 0x80000000u;
inline constexpr uint32_t kMboxTagRespBit     = 0x80000000u;
inline constexpr uint32_t kMboxTagLenMask     = 0x7FFFFFFFu;
inline constexpr uint32_t kMboxEndTag         = 0x00000000u;
inline constexpr uint32_t kMboxRtcWords       = 8u;
inline constexpr uint32_t kMboxRtcBytes       = kMboxRtcWords * 4u;
inline constexpr uint32_t kMboxRtcPayloadLen  = 8u; /* u32 data[2] = { reg_id, value } */

/* Raspberry Pi 5 DA9091 PMIC RTC logical register indices (drivers/rtc/rtc-rpi.c) */
inline constexpr uint32_t kRegTime            = 0u;
inline constexpr uint32_t kRegAlarm           = 1u;
inline constexpr uint32_t kRegAlarmPending    = 2u;
inline constexpr uint32_t kRegAlarmEnable     = 3u;
inline constexpr uint32_t kRegBbatChgVolts    = 4u;
inline constexpr uint32_t kRegBbatChgVoltsMin = 5u;
inline constexpr uint32_t kRegBbatChgVoltsMax = 6u;
inline constexpr uint32_t kRegBbatVolts       = 7u;
inline constexpr uint32_t kRegMax             = kRegBbatVolts;

/* Epoch validity bounds (unsigned 32-bit Unix seconds):
 *   - Floor: 2024-01-01T00:00:00Z (1704067200) — rejects power-lost/uninitialized PMIC
 *     timestamps (e.g., 0 or 11 seconds since power-on on a board with no backup battery).
 *   - Ceiling: 0xFFFFFFFE (2106-02-07T06:28:14Z) — full unsigned 32-bit range well past
 *     the signed Y2038 boundary (0x7FFFFFFF), while rejecting the 0xFFFFFFFF bus-fault sentinel.
 */
inline constexpr uint32_t kMinValidEpoch = 1704067200u;
inline constexpr uint32_t kMaxValidEpoch = 0xFFFFFFFEu;

/* Backup battery presence threshold: >= 1000 mV (1.0 V) indicates a backup cell/supercap
 * is connected (ML2020 nominal ~3000 mV; absent/unpopulated reads ~0 mV). */
inline constexpr uint32_t kBatteryPresentMinMv = 1000u;

/* Write-back rate limiting / debouncing:
 *   - Small adjustments (<= 1 s from the hardware clock's predicted value) are coalesced
 *     for up to 5 s so rapid NTP slew/step retries never spam the VideoCore mailbox.
 *   - Large steps (>= 2 s jump, e.g. initial NTP sync or System Settings time change)
 *     are persisted immediately.
 */
inline constexpr uint64_t kWriteDebounceUs      = 5000000ULL;
inline constexpr uint32_t kWriteStepThresholdSec = 2u;

inline constexpr bool is_valid_reg_id(uint32_t reg_id) noexcept {
    return reg_id <= kRegMax;
}

inline void build_get_rtc_reg_request(uint32_t reg_id, uint32_t out_req[kMboxRtcWords]) noexcept {
    out_req[0] = kMboxRtcBytes;
    out_req[1] = kMboxStatusRequest;
    out_req[2] = kMboxTagGetRtcReg;
    out_req[3] = kMboxRtcPayloadLen;
    out_req[4] = kMboxRtcPayloadLen;
    out_req[5] = reg_id;
    out_req[6] = 0u;
    out_req[7] = kMboxEndTag;
}

inline bool parse_get_rtc_reg_response(const uint32_t resp[kMboxRtcWords],
                                       uint32_t &out_val) noexcept {
    if (!resp) return false;
    if (resp[0] < kMboxRtcBytes) return false;
    if (resp[1] != kMboxStatusSuccess) return false;
    if (resp[2] != kMboxTagGetRtcReg) return false;
    /* Pi 5 VideoCore firmware sets BIT(31) in resp[4] with response length 4 (0x80000004)
     * or 8 (0x80000008), or 0 (0x80000000) on some firmware revisions, while writing the
     * register value into resp[6] (data[1]). Match Linux rpi_firmware_property() and only
     * require BIT(31) (kMboxTagRespBit), not resp_len >= 8. */
    if ((resp[4] & kMboxTagRespBit) == 0u) return false;
    out_val = resp[6];
    return true;
}

inline void build_set_rtc_reg_request(uint32_t reg_id, uint32_t val,
                                      uint32_t out_req[kMboxRtcWords]) noexcept {
    out_req[0] = kMboxRtcBytes;
    out_req[1] = kMboxStatusRequest;
    out_req[2] = kMboxTagSetRtcReg;
    out_req[3] = kMboxRtcPayloadLen;
    out_req[4] = kMboxRtcPayloadLen;
    out_req[5] = reg_id;
    out_req[6] = val;
    out_req[7] = kMboxEndTag;
}

inline bool parse_set_rtc_reg_response(const uint32_t resp[kMboxRtcWords]) noexcept {
    if (!resp) return false;
    if (resp[0] < kMboxRtcBytes) return false;
    if (resp[1] != kMboxStatusSuccess) return false;
    if (resp[2] != kMboxTagSetRtcReg) return false;
    return (resp[4] & kMboxTagRespBit) != 0u;
}

inline constexpr bool is_valid_epoch_u32(uint32_t epoch) noexcept {
    return epoch >= kMinValidEpoch && epoch <= kMaxValidEpoch;
}

inline constexpr bool is_valid_epoch_u64(uint64_t epoch) noexcept {
    return epoch >= static_cast<uint64_t>(kMinValidEpoch) &&
           epoch <= static_cast<uint64_t>(kMaxValidEpoch);
}

/* Validate a signed 64-bit GMT epoch (LP64 `long` from IORTC::setGMTTimeOfDay) into an
 * unsigned 32-bit PMIC register value, preserving full post-Y2038 range up to year 2106. */
inline constexpr bool sanitize_signed_epoch(int64_t secs, uint32_t &out_epoch) noexcept {
    if (secs < 0) return false;
    const uint64_t u = static_cast<uint64_t>(secs);
    if (!is_valid_epoch_u64(u)) return false;
    out_epoch = static_cast<uint32_t>(u);
    return true;
}

/* Validate a (secs, nsecs) UTC pair (from XNU clock_set_calendar_microtime ->
 * AppleVirtualPlatformARMPE::setUTCTimeOfDay -> IORTC::setUTCTimeOfDay) into a u32 PMIC
 * epoch, rounding to the nearest second when nsecs is in [500ms, 1000ms). */
inline constexpr bool sanitize_utc_epoch(uint64_t secs, uint32_t nsecs,
                                         uint32_t &out_epoch) noexcept {
    uint64_t rounded = secs;
    if (nsecs >= 500000000u && nsecs < 1000000000u && rounded < UINT64_MAX) {
        ++rounded;
    }
    if (!is_valid_epoch_u64(rounded)) return false;
    out_epoch = static_cast<uint32_t>(rounded);
    return true;
}

/* Overflow-free microvolts -> millivolts conversion with round-to-nearest. */
inline constexpr uint32_t uv_to_mv(uint32_t uv) noexcept {
    return (uv / 1000u) + (((uv % 1000u) >= 500u) ? 1u : 0u);
}

struct BatteryTelemetry {
    bool bbat_ok = false;
    bool chg_ok = false;
    bool chg_range_ok = false;
    uint32_t bbat_uv = 0u;
    uint32_t chg_uv = 0u;
    uint32_t chg_min_uv = 0u;
    uint32_t chg_max_uv = 0u;
};

inline constexpr bool is_battery_present(const BatteryTelemetry &t) noexcept {
    return t.bbat_ok && uv_to_mv(t.bbat_uv) >= kBatteryPresentMinMv;
}

namespace detail {

inline size_t append_str(char *buf, size_t cap, size_t pos, const char *s) noexcept {
    if (!buf || cap == 0u || !s) return pos;
    while (*s && pos + 1u < cap) {
        buf[pos++] = *s++;
    }
    buf[pos] = '\0';
    return pos;
}

inline size_t append_u32(char *buf, size_t cap, size_t pos, uint32_t v) noexcept {
    if (!buf || cap == 0u) return pos;
    char tmp[12];
    size_t n = 0u;
    do {
        tmp[n++] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < sizeof(tmp));
    while (n > 0u && pos + 1u < cap) {
        buf[pos++] = tmp[--n];
    }
    buf[pos] = '\0';
    return pos;
}

}  // namespace detail

/* Format a single voltage reading in millivolts (e.g. "3012mV", "0mV") or "n/a". */
inline size_t format_voltage_mv(bool readable, uint32_t uv, char *buf, size_t cap) noexcept {
    if (!buf || cap == 0u) return 0u;
    buf[0] = '\0';
    if (!readable) return detail::append_str(buf, cap, 0u, "n/a");
    size_t pos = detail::append_u32(buf, cap, 0u, uv_to_mv(uv));
    return detail::append_str(buf, cap, pos, "mV");
}

/* Format backup battery + charge telemetry summary for [pectin:rtc] logging. */
inline size_t format_battery_summary(const BatteryTelemetry &t, char *buf, size_t cap) noexcept {
    if (!buf || cap == 0u) return 0u;
    buf[0] = '\0';
    size_t pos = detail::append_str(buf, cap, 0u, "bbat=");
    if (t.bbat_ok) {
        pos = detail::append_u32(buf, cap, pos, uv_to_mv(t.bbat_uv));
        pos = detail::append_str(buf, cap, pos,
                                 is_battery_present(t) ? "mV(present)" : "mV(absent)");
    } else {
        pos = detail::append_str(buf, cap, pos, "n/a");
    }
    pos = detail::append_str(buf, cap, pos, " chg=");
    if (t.chg_ok) {
        pos = detail::append_u32(buf, cap, pos, uv_to_mv(t.chg_uv));
        pos = detail::append_str(buf, cap, pos, "mV");
    } else {
        pos = detail::append_str(buf, cap, pos, "n/a");
    }
    return pos;
}

enum class WriteDecision : uint8_t {
    kWrite = 0u,
    kRejectInvalid = 1u,
    kDebounced = 2u,
};

struct WriteLimiter {
    bool has_written = false;
    uint32_t last_epoch = 0u;
    uint64_t last_write_us = 0u;

    void reset() noexcept {
        has_written = false;
        last_epoch = 0u;
        last_write_us = 0u;
    }

    WriteDecision evaluate_utc(uint64_t secs, uint32_t nsecs, uint64_t now_us,
                               uint32_t &out_epoch) const noexcept {
        if (!sanitize_utc_epoch(secs, nsecs, out_epoch)) {
            return WriteDecision::kRejectInvalid;
        }
        if (!has_written) {
            return WriteDecision::kWrite;
        }
        const uint64_t elapsed_us = (now_us >= last_write_us) ? (now_us - last_write_us) : 0ULL;
        if (elapsed_us >= kWriteDebounceUs) {
            return WriteDecision::kWrite;
        }
        const uint64_t elapsed_sec = (elapsed_us + 500000ULL) / 1000000ULL;
        const uint64_t predicted = static_cast<uint64_t>(last_epoch) + elapsed_sec;
        const uint64_t target = static_cast<uint64_t>(out_epoch);
        const uint64_t diff = (target >= predicted) ? (target - predicted) : (predicted - target);
        if (diff >= static_cast<uint64_t>(kWriteStepThresholdSec)) {
            return WriteDecision::kWrite;
        }
        return WriteDecision::kDebounced;
    }

    WriteDecision evaluate_gmt(int64_t secs, uint64_t now_us,
                               uint32_t &out_epoch) const noexcept {
        if (secs < 0) return WriteDecision::kRejectInvalid;
        return evaluate_utc(static_cast<uint64_t>(secs), 0u, now_us, out_epoch);
    }

    void record_write(uint32_t epoch, uint64_t now_us) noexcept {
        has_written = true;
        last_epoch = epoch;
        last_write_us = now_us;
    }
};

bool register_rtc() noexcept;

} // namespace pectin::rtc
