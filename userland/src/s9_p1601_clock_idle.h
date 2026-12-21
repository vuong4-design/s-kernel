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
#endif
