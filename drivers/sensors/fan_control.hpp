#pragma once
#include "fan_rp1.hpp"
#include "cooling.hpp"
#include "clock_policy.hpp"

namespace pectin::fan {

// Raspberry Pi pwm-fan levels are 0..255, not percentages. The RP1 clock
// period is 20 ns. Round up in ns, then to the nearest hardware tick.
constexpr uint32_t pwm_ticks(uint32_t period_ns, uint32_t level) noexcept {
    const auto ns = (level * (period_ns - 1u) + 254u) / 255u;
    return (ns + 10u) / 20u;
}

struct Trips {
    bool raised[4]{};
    uint32_t update(const Config &c, uint32_t temp) noexcept {
        uint32_t level = 0;
        for (unsigned i=0; i<4; ++i) {
            const auto &s = c.steps[i];
            raised[i] = temp >= (raised[i] ? s.enter - s.hysteresis : s.enter);
            if (raised[i]) level = s.level;
        }
        return level;
    }
};

enum class Condition { Unobserved, Stopped, Starting, Running, MissingFeedback, Emergency };

struct Point { uint32_t duty, rpm; };

// Only learn from sustained automatic plateaus. No calibration commands.
// These points bound requests for this boot, never the fan's rated limits.
struct Range {
    Point low{}, high{};
    void observe(uint32_t duty, uint32_t rpm) noexcept {
        if (!duty || !rpm) return;
        if (!low.duty || duty < low.duty) low = {duty,rpm};
        if (duty > high.duty) high = {duty,rpm};
    }
    bool ready() const noexcept { return low.duty < high.duty && low.rpm < high.rpm; }
};

struct Controller {
    Telemetry state{};
    Trips policy{};
    Range range{};
    Condition condition{};
    void *owner{};
    uint32_t floor{}, boost{}, lower{}, upper{}, missed{}, zero_ticks{}, stable{}, previous{};
    bool hot{}, seen{};

    void release(void *client) noexcept {
        if (owner != client) return;
        owner = nullptr;
        state.manual = false;
        state.requested_rpm = boost = 0;
    }

    Result request(void *client, bool mode, uint32_t value, bool privileged) noexcept {
        if (!client || !privileged) return Result::Denied;
        if (owner && owner != client) return Result::Busy;
        if (mode && !value) {
            release(client);
            return Result::Success;
        }
        if (!state.controllable) return Result::Unavailable;
        if (mode) {
            if (value != 1) return Result::Invalid;
            owner = client;
            state.manual = true;
        } else {
            if (client != owner) return Result::Denied;
            if (value < range.low.rpm || value > range.high.rpm) return Result::Invalid;
            if (state.requested_rpm == value) return Result::Success;
            state.requested_rpm = value;
            lower = range.low.duty;
            upper = range.high.duty;
            if (value == range.high.rpm) boost = upper;
            else if (value == range.low.rpm) boost = lower;
            else boost = (lower + upper) / 2;
        }
        return Result::Success;
    }

    void emergency(Condition reason) noexcept {
        release(owner);
        state.controllable = false;
        condition = reason;
        state.duty = 255;
        stable = 0;
    }

    // rpm is the RP1 observation for the PREVIOUS duty. A zero at rest is
    // normal. With no established tach feedback, zero cannot prove a stall.
    void sample(const Config &c, uint32_t temp, uint32_t rpm) noexcept {
        const auto old = state.duty;
        state.temp_millic = temp && temp < 125000u ? temp : 0;
        state.measured = c.tach && rpm != UINT32_MAX;
        state.tach_rpm = state.measured ? rpm : 0;
        if (state.tach_rpm) seen = true;
        if (!state.temp_millic) {
            if (!missed++ && old) return;
            return emergency(Condition::Emergency);
        }
        missed = 0;
        hot = mbox::clock_policy::Policy::throttled(hot,temp);
        if (!c.valid || hot || temp >= c.critical) return emergency(Condition::Emergency);
        floor = policy.update(c,temp);
        if (!old || state.tach_rpm) zero_ticks = 0;
        else if (c.tach && seen && ++zero_ticks >= 3)
            return emergency(Condition::MissingFeedback);

        if (!state.measured || (!seen && !state.tach_rpm)) condition = Condition::Unobserved;
        else if (state.tach_rpm) condition = Condition::Running;
        else condition = old ? Condition::Starting : Condition::Stopped;

        if (!state.manual && old && old == floor && state.tach_rpm && stable >= 2 && previous) {
            // Require two nearby readings (within 5%) at unchanged duty.
            const auto diff = rpm > previous ? rpm - previous : previous - rpm;
            if (diff <= previous/20) range.observe(old,rpm);
        }
        state.controllable = state.measured && range.ready() && (!old || state.tach_rpm);
        if (!state.measured) release(owner);
        if (state.requested_rpm && stable >= 2 && state.tach_rpm) {
            // Bisect the demonstrated duty range, without fitting a linear
            // RPM curve. After convergence trim one unit if the load changes.
            const auto target = state.requested_rpm;
            const auto band = target / 50;
            if (rpm < target - band && old < range.high.duty) {
                lower = old;
                boost = upper > old ? (old + upper + 1) / 2 : old + 1;
            } else if (rpm > target && rpm - target > band && old == boost && old > range.low.duty) {
                upper = old;
                boost = lower < old ? (old + lower) / 2 : old - 1;
            }
        }
        state.duty = boost > floor ? boost : floor;
        if (old != state.duty) stable = 0;
        else if (stable < 3) ++stable;
        previous = state.tach_rpm;
    }
};

} // namespace pectin::fan
