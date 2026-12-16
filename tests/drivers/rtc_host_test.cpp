/* Host ASan/UBSan unit tests for Raspberry Pi 5 DA9091 PMIC RTC protocol, epoch
 * filtering (1970/2026/Y2038+/2106), battery voltage telemetry formatting, and
 * write-back rate-limiting logic (rtc_bcm2712.hpp).
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pmic_clock.hpp"

using namespace pectin::rtc;

namespace {

void test_mailbox_framing() {
    /* Verify register indices match raspberrypi/linux drivers/rtc/rtc-rpi.c */
    assert(kMboxTagGetRtcReg == 0x00030087u);
    assert(kMboxTagSetRtcReg == 0x00038087u);
    assert(kRegTime == 0u);
    assert(kRegAlarm == 1u);
    assert(kRegAlarmPending == 2u);
    assert(kRegAlarmEnable == 3u);
    assert(kRegBbatChgVolts == 4u);
    assert(kRegBbatChgVoltsMin == 5u);
    assert(kRegBbatChgVoltsMax == 6u);
    assert(kRegBbatVolts == 7u);

    for (uint32_t r = 0u; r <= 7u; ++r) {
        assert(is_valid_reg_id(r));
    }
    assert(!is_valid_reg_id(8u));
    assert(!is_valid_reg_id(0xFFFFFFFFu));

    /* GET_RTC_REG request layout */
    uint32_t req[kMboxRtcWords] = {};
    build_get_rtc_reg_request(kRegTime, req);
    assert(req[0] == 32u);
    assert(req[1] == 0u);
    assert(req[2] == 0x00030087u);
    assert(req[3] == 8u);
    assert(req[4] == 8u);
    assert(req[5] == kRegTime);
    assert(req[6] == 0u);
    assert(req[7] == 0u);

    /* Valid GET response (epoch = 1796842731 from live Pi 5 boot14), testing 8-byte,
     * 4-byte (0x80000004, real Pi 5 firmware), and 0-byte BIT(31)-only response words. */
    uint32_t resp[kMboxRtcWords] = {
        32u, 0x80000000u, 0x00030087u, 8u, 0x80000008u, kRegTime, 1796842731u, 0u,
    };
    uint32_t val = 0u;
    assert(parse_get_rtc_reg_response(resp, val));
    assert(val == 1796842731u);

    /* Real Pi 5 VideoCore firmware returns resp_word = 0x80000004 (4 bytes) with value in req[6] */
    resp[4] = 0x80000004u;
    val = 0u;
    assert(parse_get_rtc_reg_response(resp, val));
    assert(val == 1796842731u);

    /* Also accept 0x80000000 (BIT(31) set, matching Linux rpi_firmware_property) */
    resp[4] = 0x80000000u;
    val = 0u;
    assert(parse_get_rtc_reg_response(resp, val));
    assert(val == 1796842731u);
    resp[4] = 0x80000008u;

    /* GET response with post-Y2038 unsigned 32-bit epoch */
    resp[6] = 0x90000000u;
    assert(parse_get_rtc_reg_response(resp, val));
    assert(val == 0x90000000u);

    /* Reject null, overall error, missing resp bit, wrong tag, short buf */
    assert(!parse_get_rtc_reg_response(nullptr, val));

    uint32_t bad[kMboxRtcWords];
    memcpy(bad, resp, sizeof(bad));
    bad[1] = 0x80000001u; /* firmware error */
    assert(!parse_get_rtc_reg_response(bad, val));

    memcpy(bad, resp, sizeof(bad));
    bad[4] = 8u; /* missing BIT(31) */
    assert(!parse_get_rtc_reg_response(bad, val));

    memcpy(bad, resp, sizeof(bad));
    bad[4] = 0u; /* unprocessed tag */
    assert(!parse_get_rtc_reg_response(bad, val));

    memcpy(bad, resp, sizeof(bad));
    bad[2] = 0x00038087u; /* wrong tag */
    assert(!parse_get_rtc_reg_response(bad, val));

    memcpy(bad, resp, sizeof(bad));
    bad[0] = 28u; /* short packet */
    assert(!parse_get_rtc_reg_response(bad, val));

    /* SET_RTC_REG request layout & response parsing */
    build_set_rtc_reg_request(kRegTime, 1796842731u, req);
    assert(req[0] == 32u);
    assert(req[1] == 0u);
    assert(req[2] == 0x00038087u);
    assert(req[3] == 8u);
    assert(req[4] == 8u);
    assert(req[5] == kRegTime);
    assert(req[6] == 1796842731u);
    assert(req[7] == 0u);

    uint32_t set_resp[kMboxRtcWords] = {
        32u, 0x80000000u, 0x00038087u, 8u, 0x80000008u, kRegTime, 1796842731u, 0u,
    };
    assert(parse_set_rtc_reg_response(set_resp));

    /* Firmware may also acknowledge SET with 0-byte payload length */
    set_resp[4] = 0x80000000u;
    assert(parse_set_rtc_reg_response(set_resp));

    /* Reject failed SET responses */
    assert(!parse_set_rtc_reg_response(nullptr));
    set_resp[4] = 8u; /* missing BIT(31) */
    assert(!parse_set_rtc_reg_response(set_resp));
    set_resp[4] = 0x80000008u;
    set_resp[1] = 0x80000001u;
    assert(!parse_set_rtc_reg_response(set_resp));
    set_resp[1] = 0x80000000u;
    set_resp[2] = 0x00030087u;
    assert(!parse_set_rtc_reg_response(set_resp));
}

void test_epoch_filtering_and_y2038() {
    /* Uninitialized / power-lost timestamps (1970..2023) must be rejected */
    assert(!is_valid_epoch_u32(0u));
    assert(!is_valid_epoch_u32(11u));             /* actual boot14 cold-boot value */
    assert(!is_valid_epoch_u32(86400u));          /* 1970-01-02 */
    assert(!is_valid_epoch_u32(1704067199u));     /* 2023-12-31T23:59:59Z */
    assert(!is_valid_epoch_u32(0xFFFFFFFFu));     /* all-ones bus-fault sentinel */

    /* Valid 2024..2106 timestamps including across Y2038 signed int32 boundary */
    assert(is_valid_epoch_u32(1704067200u));      /* 2024-01-01T00:00:00Z */
    assert(is_valid_epoch_u32(1796842731u));      /* 2026-12-09T19:58:51Z */
    assert(is_valid_epoch_u32(0x7FFFFFFFu));      /* 2038-01-19T03:14:07Z */
    assert(is_valid_epoch_u32(0x80000000u));      /* 2038-01-19T03:14:08Z (post-Y2038!) */
    assert(is_valid_epoch_u32(2500000000u));      /* 2049-03-22 */
    assert(is_valid_epoch_u32(0xFFFFFFFEu));      /* 2106-02-07T06:28:14Z */

    /* Signed 64-bit GMT sanitization (no Y2038 sign-extension/truncation bug) */
    uint32_t out = 0u;
    assert(!sanitize_signed_epoch(-1LL, out));
    assert(!sanitize_signed_epoch(-1796842731LL, out));
    assert(!sanitize_signed_epoch(0LL, out));
    assert(!sanitize_signed_epoch(11LL, out));
    assert(!sanitize_signed_epoch(0xFFFFFFFFLL, out));
    assert(!sanitize_signed_epoch(0x100000000LL, out));

    assert(sanitize_signed_epoch(1796842731LL, out) && out == 1796842731u);
    assert(sanitize_signed_epoch(0x80000000LL, out) && out == 0x80000000u);
    assert(sanitize_signed_epoch(0xFFFFFFFELL, out) && out == 0xFFFFFFFEu);

    /* Returning post-Y2038 u32 via 64-bit LP64 long stays positive */
    const int64_t gmt_2049 = static_cast<int64_t>(static_cast<uint64_t>(2500000000u));
    assert(gmt_2049 == 2500000000LL);
    assert(gmt_2049 > 0);

    /* UTC (secs, nsecs) sub-second rounding and edge cases */
    assert(sanitize_utc_epoch(1796842731ULL, 0u, out) && out == 1796842731u);
    assert(sanitize_utc_epoch(1796842731ULL, 499999999u, out) && out == 1796842731u);
    assert(sanitize_utc_epoch(1796842731ULL, 500000000u, out) && out == 1796842732u);
    assert(sanitize_utc_epoch(1796842731ULL, 999999999u, out) && out == 1796842732u);
    assert(sanitize_utc_epoch(0x80000000ULL, 750000000u, out) && out == 0x80000001u);

    /* Rounding across ceiling 0xFFFFFFFE + 500ms -> 0xFFFFFFFF must be rejected */
    assert(!sanitize_utc_epoch(0xFFFFFFFEULL, 500000000u, out));
    assert(sanitize_utc_epoch(0xFFFFFFFEULL, 499999999u, out) && out == 0xFFFFFFFEu);
    assert(!sanitize_utc_epoch(UINT64_MAX, 500000000u, out));
    /* Bogus nsecs >= 1e9 does not cause spurious +1 */
    assert(sanitize_utc_epoch(1796842731ULL, 1000000000u, out) && out == 1796842731u);
}

void test_battery_telemetry_formatting() {
    /* Overflow-free microvolts -> millivolts rounding */
    assert(uv_to_mv(0u) == 0u);
    assert(uv_to_mv(499u) == 0u);
    assert(uv_to_mv(500u) == 1u);
    assert(uv_to_mv(3012499u) == 3012u);
    assert(uv_to_mv(3012500u) == 3013u);
    assert(uv_to_mv(0xFFFFFFFFu) == 4294967u);

    char buf[64];
    format_voltage_mv(false, 3000000u, buf, sizeof(buf));
    assert(strcmp(buf, "n/a") == 0);
    format_voltage_mv(true, 0u, buf, sizeof(buf));
    assert(strcmp(buf, "0mV") == 0);
    format_voltage_mv(true, 3012400u, buf, sizeof(buf));
    assert(strcmp(buf, "3012mV") == 0);

    /* Backup battery present (e.g. ML2020 coin cell at 3.012V, trickle charge 3.000V) */
    BatteryTelemetry present{};
    present.bbat_ok = true;
    present.chg_ok = true;
    present.bbat_uv = 3012400u;
    present.chg_uv = 3000000u;
    assert(is_battery_present(present));
    format_battery_summary(present, buf, sizeof(buf));
    assert(strcmp(buf, "bbat=3012mV(present) chg=3000mV") == 0);

    /* No backup battery (like boot14.txt: 0uV / 0uV) */
    BatteryTelemetry absent{};
    absent.bbat_ok = true;
    absent.chg_ok = true;
    absent.bbat_uv = 0u;
    absent.chg_uv = 0u;
    assert(!is_battery_present(absent));
    format_battery_summary(absent, buf, sizeof(buf));
    assert(strcmp(buf, "bbat=0mV(absent) chg=0mV") == 0);

    /* Unreadable mailbox telemetry */
    BatteryTelemetry unavail{};
    assert(!is_battery_present(unavail));
    format_battery_summary(unavail, buf, sizeof(buf));
    assert(strcmp(buf, "bbat=n/a chg=n/a") == 0);

    /* Boundary check for presence threshold (999mV absent vs 1000mV present) */
    BatteryTelemetry edge{};
    edge.bbat_ok = true;
    edge.bbat_uv = 999400u; /* 999 mV */
    assert(!is_battery_present(edge));
    edge.bbat_uv = 1000000u; /* 1000 mV */
    assert(is_battery_present(edge));

    /* Tiny buffer truncation must never overflow (ASan verified) and always NUL-terminate */
    char tiny[8];
    memset(tiny, 'X', sizeof(tiny));
    const size_t len = format_battery_summary(present, tiny, sizeof(tiny));
    assert(len == 7u);
    assert(tiny[7] == '\0');
    assert(strcmp(tiny, "bbat=30") == 0);

    char one[1] = {'Z'};
    assert(format_voltage_mv(true, 3000000u, one, 1u) == 0u);
    assert(one[0] == '\0');
    assert(format_battery_summary(present, nullptr, 10u) == 0u);
    assert(format_battery_summary(present, one, 0u) == 0u);
}

void test_write_limiter() {
    WriteLimiter lim{};
    uint32_t out = 0u;

    /* Bogus initial timestamps are rejected without arming limiter */
    assert(lim.evaluate_utc(0ULL, 0u, 1000000ULL, out) == WriteDecision::kRejectInvalid);
    assert(lim.evaluate_utc(11ULL, 0u, 1000000ULL, out) == WriteDecision::kRejectInvalid);
    assert(lim.evaluate_gmt(-5LL, 1000000ULL, out) == WriteDecision::kRejectInvalid);
    assert(lim.evaluate_utc(0xFFFFFFFFULL, 0u, 1000000ULL, out) == WriteDecision::kRejectInvalid);
    assert(!lim.has_written);

    /* First valid NTP write goes through immediately */
    const uint64_t t0 = 10'000'000ULL; /* 10 s uptime */
    assert(lim.evaluate_utc(1796842731ULL, 200000000u, t0, out) == WriteDecision::kWrite);
    assert(out == 1796842731u);

    /* If hardware write fails, record_write is NOT called -> immediate retry still writes */
    assert(lim.evaluate_utc(1796842731ULL, 200000000u, t0 + 100000ULL, out) == WriteDecision::kWrite);

    /* Record successful write */
    lim.record_write(out, t0);

    /* Rapid duplicate or +/-1 s drift within 5 s window is debounced */
    assert(lim.evaluate_utc(1796842731ULL, 0u, t0 + 200'000ULL, out) == WriteDecision::kDebounced);
    assert(lim.evaluate_utc(1796842732ULL, 0u, t0 + 200'000ULL, out) == WriteDecision::kDebounced);
    /* After 2 s elapsed, predicted hardware RTC is 1796842733 -> 1796842732..1796842734 debounced */
    assert(lim.evaluate_utc(1796842732ULL, 0u, t0 + 2'000'000ULL, out) == WriteDecision::kDebounced);
    assert(lim.evaluate_utc(1796842733ULL, 0u, t0 + 2'000'000ULL, out) == WriteDecision::kDebounced);
    assert(lim.evaluate_utc(1796842734ULL, 0u, t0 + 2'000'000ULL, out) == WriteDecision::kDebounced);

    /* A real >= 2 s step (forward or backward) inside 5 s window writes immediately */
    assert(lim.evaluate_utc(1796842735ULL, 0u, t0 + 2'000'000ULL, out) == WriteDecision::kWrite);
    assert(out == 1796842735u);
    assert(lim.evaluate_utc(1796842731ULL, 0u, t0 + 2'000'000ULL, out) == WriteDecision::kWrite);
    assert(out == 1796842731u);

    /* Once >= 5 s debounce window passes, even a 0 s / 1 s adjustment persists */
    const uint64_t t1 = t0 + kWriteDebounceUs;
    assert(lim.evaluate_utc(1796842736ULL, 0u, t1, out) == WriteDecision::kWrite);
    assert(out == 1796842736u);
    lim.record_write(out, t1);

    /* Post-Y2038 step via evaluate_gmt works cleanly */
    assert(lim.evaluate_gmt(2500000000LL, t1 + 100'000ULL, out) == WriteDecision::kWrite);
    assert(out == 2500000000u);
    lim.record_write(out, t1 + 100'000ULL);
    assert(lim.evaluate_gmt(2500000000LL, t1 + 200'000ULL, out) == WriteDecision::kDebounced);

    /* Non-advancing / backward uptime edge case does not underflow */
    assert(lim.evaluate_gmt(2500000000LL, t1, out) == WriteDecision::kDebounced);
    assert(lim.evaluate_gmt(2500000010LL, t1, out) == WriteDecision::kWrite);

    /* Bogus write after valid write is still rejected */
    assert(lim.evaluate_utc(11ULL, 0u, t1 + 10'000'000ULL, out) == WriteDecision::kRejectInvalid);
}

struct TestFirmware {
    static inline uint32_t registers[8]{};
    static inline unsigned reads{}, writes{}, missing{};
    static inline bool fail{};
    static bool get(unsigned reg, uint32_t &out) {
        assert(reg < 8);
        ++reads;
        if (missing & (1u << reg)) return false;
        out = registers[reg];
        return true;
    }
    static bool set(unsigned reg, uint32_t value) {
        assert(reg == kRegTime || reg == kRegAlarmEnable);
        ++writes;
        if (fail) return false;
        registers[reg] = value;
        return true;
    }
};

void test_clock() {
    using F = TestFirmware;
    Clock<F> clock;
    F::missing = 1u << kRegTime;
    auto state = clock.inspect();
    assert(!state.time.readable && state.time.seconds() == 0 && F::reads == 1);
    F::missing = (1u << kRegBbatChgVoltsMax) | (1u << kRegAlarmEnable);
    F::registers[kRegBbatVolts] = 3000000;
    state = clock.inspect();
    assert(state.time.readable && !state.time.valid());
    assert(is_battery_present(state.battery) && !state.battery.chg_range_ok && !state.alarm_known);

    uint32_t written = 1;
    constexpr uint32_t future = 2500000000;
    assert(clock.update(uint64_t(-1L), 0, 0, written) == Change::invalid && F::writes == 0);
    F::fail = true;
    assert(clock.update(future, 500000000, 10, written) == Change::failed);
    assert(written == 1 && F::writes == 1);
    F::fail = false;
    assert(clock.update(future, 500000000, 11, written) == Change::stored);
    assert(written == future + 1 && clock.sample().seconds() == written);
    assert(clock.update(future, 0, 12, written) == Change::deferred && F::writes == 2);
    F::missing = 0;
    clock.enable_alarm(true);
    state = clock.inspect();
    assert(state.time.valid() && state.alarm_known && state.alarm == 1 && state.battery.chg_range_ok);
    clock.enable_alarm(false);
    assert(clock.inspect().alarm == 0);
}

}  // namespace

int main() {
    test_mailbox_framing();
    test_epoch_filtering_and_y2038();
    test_battery_telemetry_formatting();
    test_write_limiter();
    test_clock();
    printf("[RTC-TEST] PASS: all Pi 5 hardware RTC framing, epoch/Y2038, battery, and write-back tests passed!\n");
    return 0;
}
