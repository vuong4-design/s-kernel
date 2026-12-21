#ifndef S9_P1601_CLOCK_IDLE_H
#define S9_P1601_CLOCK_IDLE_H
#include <stdbool.h>
#include <stdint.h>

/* P1601 Package 1: Idle minute-accurate cadence for Main Home Clock icon
 * (+[SBHClockApplicationIconImageView _timerFired:]).
 * When Home is visible, untouched >= 3 s, and no manual hi gate/override is
 * active, forward immediately on wall-clock minute rollover (or >= 60 s
 * monotonic safety ceiling) and fail open to full 10 Hz in 0 ms on any touch,
 * scene exit, or hook loss. Non-Clock CADisplayLinks and GL/CA presents are
 * completely untouched. */
enum {
    P1601_CLOCK_QUIET_US = 3000000u,
    P1601_CLOCK_MAX_GAP_US = 60000000u
};

static inline bool
s9_p1601_clock_should_skip(uint64_t now_us, uint64_t last_input_us,
    uint64_t last_forward_us, int64_t last_forward_minute,
    int64_t cur_minute, bool home_ready, bool exact_clock,
    bool target_is_clock_class, bool hook_ok, bool manual_override)
{
    if (manual_override || !home_ready || !exact_clock ||
        !target_is_clock_class || !hook_ok)
        return false;
    if (!last_input_us || now_us < last_input_us ||
        now_us - last_input_us < (uint64_t)P1601_CLOCK_QUIET_US)
        return false;
    if (!last_forward_us || now_us < last_forward_us)
        return false;
    if (now_us - last_forward_us >= (uint64_t)P1601_CLOCK_MAX_GAP_US)
        return false;
    if (cur_minute != last_forward_minute)
        return false;
    return true;
}

/* P1603 1C: Quiet cadence for SpringBoard hi_pump() main-queue timer.
 * When Home is visible, untouched >= 10 s, and no manual gate/override or
 * active auto-A/B trial is running, relax hi_pump() from 1 s to 5 s (-80%
 * SpringBoard UIWindow/CALayer inspection walks and hi: UART traffic),
 * snapping back immediately to 1 s on any touch, gate, or trial. */
enum {
    P1603_HI_PUMP_QUIET_US = 10000000u,
    P1603_HI_PUMP_ACTIVE_S = 1u,
    P1603_HI_PUMP_IDLE_S = 5u
};

static inline unsigned
s9_p1603_hi_pump_interval_s(uint64_t now_us, uint64_t last_input_us,
    bool home_ready, bool gate_active, bool p124_active,
    bool p10_active, bool auto_trial_active)
{
    if (!home_ready || gate_active || p124_active || p10_active || auto_trial_active)
        return P1603_HI_PUMP_ACTIVE_S;
    if (!last_input_us || now_us < last_input_us)
        return P1603_HI_PUMP_ACTIVE_S;
    if (now_us - last_input_us < (uint64_t)P1603_HI_PUMP_QUIET_US)
        return P1603_HI_PUMP_ACTIVE_S;
    return P1603_HI_PUMP_IDLE_S;
}
#endif
