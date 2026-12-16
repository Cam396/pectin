/* Host ASan/UBSan unit tests for the CPU frequency governor (cpu_dvfs_governor.hpp):
 * frequency table, load accounting (incl. 32-bit tick wrap), the ondemand state machine
 * (boost, sampling_down_factor hold, proportional mapping, one-step hysteresis, caps), a
 * randomized invariant sweep, a closed-loop workload simulation, and the PMIC / text helpers.
 *   sh tests/drivers/run_cpu_dvfs_tests.sh
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu_dvfs_governor.hpp"
#include "cpu_report.hpp"
#include "pmic.hpp"

using namespace pectin::dvfs;

namespace {

constexpr uint32_t MHz(uint32_t m) { return m * 1000000u; }

Table pi5_table() {
    Table t{};
    build_table(MHz(1500), MHz(2400), t);   /* firmware GET_MIN/MAX (live UART: 1500/2400) */
    return t;
}

void test_table() {
    Table t = pi5_table();
    assert(t.count == 10u);
    for (uint32_t i = 0; i < t.count; ++i) assert(t.hz[i] == MHz(1500 + 100 * i));

    Table u{};
    build_table(MHz(1500), MHz(2450), u);      /* max not on the 100 MHz grid: kept exactly */
    assert(u.count == 11u && u.hz[9] == MHz(2400) && u.hz[10] == MHz(2450));

    build_table(0u, MHz(2400), u);             /* no min from firmware: single level */
    assert(u.count == 1u && u.hz[0] == MHz(2400));
    build_table(MHz(2400), MHz(1500), u);      /* inverted: single level max */
    assert(u.count == 1u && u.hz[0] == MHz(1500));
    build_table(MHz(1500), 0u, u);             /* no max: governor must not run */
    assert(u.count == 0u);

    build_table(MHz(100), 0xffffffffu, u);     /* huge range: bounded by kMaxLevels */
    assert(u.count == kMaxLevels && u.hz[kMaxLevels - 1u] == 0xffffffffu);
    for (uint32_t i = 1; i < u.count; ++i) assert(u.hz[i] > u.hz[i - 1u]);

    assert(cap_index(t, 0u) == 9u);
    assert(cap_index(t, MHz(2400)) == 9u);
    assert(cap_index(t, MHz(2399)) == 8u);
    assert(cap_index(t, MHz(1000)) == 0u);     /* never below the lowest level */
    assert(nearest_index(t, MHz(1549)) == 0u);
    assert(nearest_index(t, MHz(1550)) == 1u); /* tie -> faster */
    assert(nearest_index(t, 9999000000ull) == 9u);
    assert(index_of_rate(t, MHz(2200)) == 7u);
    printf("  table ok\n");
}

void test_report_table() {
    using namespace pectin::cpu_report;
    OperatingPoint points[kMaxLevels]{};
    auto levels = pi5_table();
    assert(encode(levels, points));
    for (uint32_t i = 0; i < levels.count; ++i) {
        assert(points[i].hz == MHz(1500 + 100 * i));
        assert(points[i].sram_mv == 0);
    }
    // The highest clock is unsigned and the registry bytes are little-endian.
    const unsigned char expected[] = {0, 0x18, 0x0d, 0x8f, 0, 0, 0, 0};
    assert(memcmp(&points[9], expected, sizeof(expected)) == 0);
    auto reduced = levels;
    collapse_to_endpoints(reduced);
    assert(index_of_rate(levels, reduced.hz[1]) == 9);
    assert(encode(reduced, points) && points[1].hz == MHz(2400));
    levels.hz[2] = levels.hz[1];
    assert(!encode(levels, points));
    build_table(0, MHz(2400), levels);
    assert(!encode(levels, points));
    levels.count = kMaxLevels + 1;
    assert(!encode(levels, points));
    printf("  CPU report table ok\n");
}

void test_load() {
    const uint64_t tick = 10000000ull;   /* hz = 100 */
    assert(load_permille(100, 110, tick, 100000000ull) == 0u);      /* 10 idle ticks of 100 ms */
    assert(load_permille(100, 105, tick, 100000000ull) == 500u);
    assert(load_permille(100, 100, tick, 100000000ull) == 1000u);
    assert(load_permille(100, 112, tick, 100000000ull) == 0u);      /* tick rounding: clamp */
    assert(load_permille(0xfffffffbu, 3u, tick, 100000000ull) == 200u); /* wrap: 8 ticks idle */
    assert(load_permille(0, 5, tick, 0u) == 0u);
    assert(load_permille(0, 5, 0u, 100000000ull) == 0u);
    assert(load_permille(0, 0xffffffffu, tick, 1ull) == 0u);        /* no overflow */
    printf("  load ok\n");
}

void test_boost_and_hold() {
    Table t = pi5_table();
    Params p = default_params();
    State s{0u, 1u};
    /* idle stays at the bottom */
    for (int i = 0; i < 20; ++i) assert(evaluate(t, p, s, 50u, 0u) == 0u);
    assert(s.rate_mult == 1u);
    /* > 50 % -> straight to the top, with sampling_down_factor */
    uint32_t n = evaluate(t, p, s, 501u, 0u);
    assert(n == 9u && s.rate_mult == 50u);
    s.idx = n;
    /* exactly 50 % is not "above up_threshold" (Linux: load > up_threshold) */
    State e{0u, 1u};
    assert(evaluate(t, p, e, 500u, 0u) != 9u);
    /* still busy at the top: stay, keep the long cadence */
    assert(evaluate(t, p, s, 900u, 0u) == 9u && s.rate_mult == 50u);
    /* load falls: proportional, cadence back to every sample */
    n = evaluate(t, p, s, 0u, 0u);
    assert(n == 0u && s.rate_mult == 1u);
    printf("  boost/hold ok\n");
}

void test_proportional_and_hysteresis() {
    Table t = pi5_table();
    Params p = default_params();
    assert(p.target_permille == 400u);
    /* freq_next = cur * load / 40 %; from 1500 a move needs more than one step (> 1600 MHz) */
    State s{0u, 1u};
    assert(evaluate(t, p, s, 426u, 0u) == 0u);   /* 1597.5 MHz: within one step of 1500 */
    assert(evaluate(t, p, s, 427u, 0u) == 1u);   /* 1601.25 MHz -> 1600 */
    assert(evaluate(t, p, s, 500u, 0u) == 4u);   /* 1875 MHz -> 1900 (nearest) */
    assert(evaluate(t, p, s, 501u, 0u) == 9u);   /* above up_threshold: boost */
    /* at 1800 MHz: stay while freq_next is within 1700..1900 */
    for (uint32_t l = 378u; l <= 422u; ++l) {
        State h{3u, 1u};
        assert(evaluate(t, p, h, l, 0u) == 3u);
    }
    State d{3u, 1u};
    assert(evaluate(t, p, d, 377u, 0u) == 2u);   /* 1696.5 MHz */
    State u{3u, 1u};
    assert(evaluate(t, p, u, 423u, 0u) == 4u);   /* 1903.5 MHz */
    /* from the top, a quiet desktop drops to the bottom in one evaluation */
    State q{9u, 1u};
    assert(evaluate(t, p, q, 100u, 0u) == 0u);   /* 600 MHz -> lowest level */
    /* ondemand's own formula would cycle at ~40 % of 2.4 GHz; this one settles */
    State c{9u, 1u};
    uint32_t n = evaluate(t, p, c, 400u, 0u);    /* 40 % at 2400: freq_next 2400 -> stay */
    assert(n == 9u);
    printf("  proportional/hysteresis ok\n");
}

void test_caps() {
    Table t = pi5_table();
    Params p = default_params();
    State s{9u, 50u};
    /* a cap below the current level applies immediately, whatever the load */
    assert(evaluate(t, p, s, 0u, MHz(2000)) == 5u);
    State b{0u, 1u};
    assert(evaluate(t, p, b, 1000u, MHz(2000)) == 5u);   /* boost goes to the cap, not max */
    assert(b.rate_mult == 50u);
    State c{2u, 1u};
    assert(evaluate(t, p, c, 1000u, MHz(1000)) == 0u);   /* cap under min -> min */
    /* the thermal guard's cap (kThermalSafeArmHz = 2400 MHz) is a no-op at stock clocks */
    State x{0u, 1u};
    assert(evaluate(t, p, x, 1000u, MHz(2400)) == 9u);
    /* out-of-range state is repaired */
    State o{77u, 0u};
    const uint32_t r = evaluate(t, p, o, 0u, 0u);
    assert(r < t.count);
    /* empty table: never indexes */
    Table z{};
    State zs{0u, 1u};
    assert(evaluate(z, p, zs, 1000u, 0u) == 0u);
    printf("  caps ok\n");
}

/* Random loads / caps: result is always a valid level <= cap level; a boost always returns the
 * cap level; rate_mult is always >= 1. */
void test_random_invariants() {
    Table t = pi5_table();
    Params p = default_params();
    State s{0u, 1u};
    uint32_t seed = 12345u;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    for (int i = 0; i < 2000000; ++i) {
        const uint32_t load = rnd() % 1101u;
        const uint32_t cap = (rnd() % 4u == 0u) ? MHz(1000 + rnd() % 2000u) : 0u;
        const uint32_t top = cap_index(t, cap);
        const uint32_t n = evaluate(t, p, s, load, cap);
        assert(n < t.count && n <= top);
        if (load > p.up_permille) assert(n == top);
        assert(s.rate_mult >= 1u);
        s.idx = n;
    }
    printf("  random invariants ok\n");
}

/* Closed loop: a constant amount of work W (cycles/s of the busiest CPU). Its load at clock f
 * is W / f. The governor must settle (no limit cycle) and never leave the CPU above 100 %
 * busy while a faster level exists. */
void test_closed_loop() {
    Table t = pi5_table();
    Params p = default_params();
    for (uint32_t w_mhz = 0; w_mhz <= 2600u; w_mhz += 10u) {
        State s{9u, 1u};
        uint32_t changes_late = 0u, prev = s.idx;
        for (int k = 0; k < 400; ++k) {
            const uint64_t f = t.hz[s.idx];
            uint64_t load = (static_cast<uint64_t>(MHz(w_mhz)) * 1000u) / f;
            if (load > 1000u) load = 1000u;
            const uint32_t n = evaluate(t, p, s, static_cast<uint32_t>(load), 0u);
            if (k > 100 && n != prev) ++changes_late;
            s.idx = prev = n;
        }
        assert(changes_late == 0u);                         /* settled */
        const uint64_t f = t.hz[s.idx];
        if (static_cast<uint64_t>(MHz(w_mhz)) * 2u > f) assert(s.idx == 9u); /* >50 % -> max */
        if (w_mhz <= 150u) assert(s.idx == 0u);             /* light work idles at 1.5 GHz */
    }
    /* idle -> burst latency: from the bottom, one sample with a busy CPU reaches the top */
    State s{0u, 1u};
    assert(evaluate(t, p, s, 1000u, 0u) == 9u);
    printf("  closed loop ok\n");
}

void test_noise() {
    /* +-1 tick of quantization on a 100 ms window around a quiet desktop (~15 % busiest
     * CPU): the clock must stay at 1.5 GHz. */
    Table t = pi5_table();
    Params p = default_params();
    State s{0u, 1u};
    for (int i = 0; i < 10000; ++i) {
        const uint32_t load = (i % 3 == 0) ? 50u : (i % 3 == 1) ? 150u : 100u;
        assert(evaluate(t, p, s, load, 0u) == 0u);
    }
    printf("  noise ok\n");
}

void test_ack_rules() {
    /* live, first governor boot (skip_turbo = 1, turbo on): 1500 MHz asked, 2400 answered */
    assert(!ack_accepted(MHz(1500), MHz(2400)));
    assert(!ack_exact(MHz(1500), MHz(2400)));
    assert(ack_accepted(MHz(1500), MHz(1500)) && ack_exact(MHz(1500), MHz(1500)));
    assert(ack_accepted(MHz(1500), MHz(1550)) && ack_exact(MHz(1500), MHz(1550)));
    assert(!ack_accepted(MHz(1500), MHz(1551)));
    assert(ack_accepted(MHz(2400), MHz(2200)));      /* firmware cap (hot): accepted ... */
    assert(!ack_exact(MHz(2400), MHz(2200)));        /* ... but not "exact" */
    assert(!ack_accepted(MHz(1500), 0u) && !ack_exact(MHz(1500), 0u));
    assert(ack_accepted(0xffffffffu, 0xffffffffu));   /* no 32-bit overflow */

    Table t = pi5_table();
    collapse_to_endpoints(t);
    assert(t.count == 2u && t.hz[0] == MHz(1500) && t.hz[1] == MHz(2400));
    for (uint32_t i = 2; i < kMaxLevels; ++i) assert(t.hz[i] == 0u);
    collapse_to_endpoints(t);
    assert(t.count == 2u);
    Table one{};
    build_table(0u, MHz(2400), one);
    collapse_to_endpoints(one);
    assert(one.count == 1u && one.hz[0] == MHz(2400));
    /* the state machine on a two-level table: idle -> 1500, busy -> 2400, mid load stays */
    Params p = default_params();
    State s{1u, 1u};
    assert(evaluate(t, p, s, 100u, 0u) == 0u);
    s.idx = 0u;
    assert(evaluate(t, p, s, 501u, 0u) == 1u);
    State m{1u, 1u};
    assert(evaluate(t, p, m, 400u, 0u) == 1u);      /* 40 % at 2400 -> 2400 */
    State l{0u, 1u};
    assert(evaluate(t, p, l, 450u, 0u) == 0u);      /* 1687 MHz: nearer 1500, stays */
    printf("  ack rules / endpoints ok\n");
}

void test_parsers() {
    using pectin::pmic::read;
    /* layout of "vcgencmd pmic_read_adc" on a Pi 5 (Raspberry Pi forum / docs examples) */
    const char *resp =
        "     3V7_WL_SW_A current(0)=0.00000000A\n"
        "   VDD_CORE_A current(7)=1.86424000A\n"
        "  XVDD_CORE_V2 volt(9)=9.00000000V\n"
        "     3V7_WL_SW_V volt(8)=3.71134400V\n"
        "   VDD_CORE_V volt(15)=0.72071880V\n"
        "        EXT5V_V volt(24)=5.14108000V\n";
    const auto core = read(resp, "VDD_CORE");
    assert(core.paired() && core.ua == 1864240u && core.uv == 720718u);
    assert(core.microwatts() == 1343591u);
    const auto wifi = read(resp, "3V7_WL_SW");
    assert(wifi.paired() && wifi.ua == 0u && wifi.microwatts() == 0u);
    const auto input = read(resp, "EXT5V");
    assert(input.voltage && input.uv == 5141080u && !input.current);
    assert(!read(resp, "DDR_VDD2").voltage);
    assert(!read(nullptr, "VDD_CORE").paired());
    assert(!read("", "VDD_CORE").voltage);
    assert(!read("VDD_CORE_V volt(15)\n", "VDD_CORE").voltage);
    assert(!read("VDD_CORE_V volt(15)=0.7", "VDD_CORE").voltage);
    assert(!read("VDD_CORE_V volt(15)=0.7A", "VDD_CORE").voltage);
    assert(!read("VDD_CORE_A volt(15)=0.7A", "VDD_CORE").current);
    assert(!read("HDMI_V volt(23)=99999999999V", "HDMI").voltage);
    assert(!read("HDMI_V volt(23)=5Vextra", "HDMI").voltage);
    const auto hdmi = read("HDMI_V volt(23)=5V\r\nHDMI_A current(22)=0.007A", "HDMI");
    assert(hdmi.paired() && hdmi.microwatts() == 35000u);
    printf("  parsers ok\n");
}

void test_format() {
    Table t = pi5_table();
    uint64_t tis[kMaxLevels] = {};
    tis[0] = 123456789012ull;   /* 123.4 s */
    tis[9] = 50000000ull;       /* 0.0 s */
    char buf[256];
    format_time_in_state(t, tis, buf, sizeof(buf));
    assert(strncmp(buf, "1500:123.4 1600:0.0 ", 20) == 0);
    assert(strstr(buf, " 2400:0.0") != nullptr);
    /* truncation is NUL-terminated and never overruns */
    for (uint32_t cap = 1u; cap < 40u; ++cap) {
        char small[40];
        memset(small, 'x', sizeof(small));
        const uint32_t n = format_time_in_state(t, tis, small, cap);
        assert(n < cap && small[n] == '\0' && strlen(small) == n);
        for (uint32_t k = cap; k < sizeof(small); ++k) assert(small[k] == 'x');
    }
    char b2[8];
    assert(append_dec(b2, sizeof(b2), 0u, 0u) == 1u && strcmp(b2, "0") == 0);
    assert(append_dec(b2, sizeof(b2), 0u, 18446744073709551615ull) == 7u);
    assert(strcmp(b2, "1844674") == 0);
    printf("  format ok\n");
}

}  // namespace

int main() {
    printf("cpu_dvfs host tests\n");
    test_table();
    test_report_table();
    test_load();
    test_boost_and_hold();
    test_proportional_and_hysteresis();
    test_caps();
    test_random_invariants();
    test_closed_loop();
    test_noise();
    test_ack_rules();
    test_parsers();
    test_format();
    printf("ALL PASS\n");
    return 0;
}
