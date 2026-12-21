#include <assert.h>
#include <stdio.h>
#include "../../drivers/input/touch/hakios.p1602_touch_quiet.h"
#include "../../drivers/power/exynos/hakios.p1603_little_idle.h"
#include "../../userland/src/s9_p1601_clock_idle.h"

int main(void) {
    /* 1A: s6sy761 Screen-ON adaptive idle polling */
    assert(p1603_touch_screen_on_poll_ms(true, true, true, true, false, false) == 20u);
    assert(p1603_touch_screen_on_poll_ms(false, true, true, true, false, false) == 4u);
    assert(p1603_touch_screen_on_poll_ms(true, false, true, true, false, false) == 4u);
    assert(p1603_touch_screen_on_poll_ms(true, true, false, true, false, false) == 4u);
    assert(p1603_touch_screen_on_poll_ms(true, true, true, false, false, false) == 4u);
    assert(p1603_touch_screen_on_poll_ms(true, true, true, true, true, false) == 4u);
    assert(p1603_touch_screen_on_poll_ms(true, true, true, true, false, true) == 4u);

    /* 1B: Qualified LITTLE CPUCL0 455 MHz deep-idle floor with asymmetric hysteresis */
    /* Enter threshold (from 598 MHz): <= 40% */
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 15u, false, false, false) == 455000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 40u, false, false, false) == 455000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 41u, false, false, false) == 598000u);
    /* Stay threshold (while already at 455 MHz): <= 58% prevents 455 <-> 598 ping-pong */
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 45u, true, false, false) == 455000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 58u, true, false, false) == 455000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 59u, true, false, false) == 598000u);
    /* Disqualifiers still fail open immediately even while at 455 MHz */
    assert(p1603_little_idle_floor_khz(598000u, false, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, false, true, true,
        true, false, false, true, true, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, false, true,
        true, false, false, true, true, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, false,
        true, false, false, true, true, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        false, false, false, true, true, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, true, false, true, true, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, true, true, true, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, false, true, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, false, 0u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 1u, false, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, true, 0u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 1053000u, 10u, true, false, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 10u, true, true, false) == 598000u);
    assert(p1603_little_idle_floor_khz(598000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 10u, true, false, true) == 598000u);
    assert(p1603_little_idle_floor_khz(1053000u, true, true, true, true,
        true, false, false, true, true, 0u, false, 0u, 10u, false, false, false) == 1053000u);

    /* Rate admission helper */
    assert(p1603_little_rate_admitted(455000u, true, true, false, false, false, false));
    assert(!p1603_little_rate_admitted(598000u, true, true, false, false, false, false));
    assert(!p1603_little_rate_admitted(455000u, false, true, false, false, false, false));
    assert(!p1603_little_rate_admitted(455000u, true, false, false, false, false, false));
    assert(!p1603_little_rate_admitted(455000u, true, true, true, false, false, false));
    assert(!p1603_little_rate_admitted(455000u, true, true, false, true, false, false));
    assert(!p1603_little_rate_admitted(455000u, true, true, false, false, true, false));
    assert(!p1603_little_rate_admitted(455000u, true, true, false, false, false, true));

    /* 1C: SpringBoard hi_pump quiet cadence */
    assert(s9_p1603_hi_pump_interval_s(20000000ull, 5000000ull, true, false, false, false, false) == 5u);
    assert(s9_p1603_hi_pump_interval_s(15000000ull, 5000000ull, true, false, false, false, false) == 5u);
    assert(s9_p1603_hi_pump_interval_s(14999999ull, 5000000ull, true, false, false, false, false) == 1u);
    assert(s9_p1603_hi_pump_interval_s(20000000ull, 0ull, true, false, false, false, false) == 1u);
    assert(s9_p1603_hi_pump_interval_s(20000000ull, 5000000ull, false, false, false, false, false) == 1u);
    assert(s9_p1603_hi_pump_interval_s(20000000ull, 5000000ull, true, true, false, false, false) == 1u);
    assert(s9_p1603_hi_pump_interval_s(20000000ull, 5000000ull, true, false, true, false, false) == 1u);
    assert(s9_p1603_hi_pump_interval_s(20000000ull, 5000000ull, true, false, false, true, false) == 1u);
    assert(s9_p1603_hi_pump_interval_s(20000000ull, 5000000ull, true, false, false, false, true) == 1u);

    /* Phase 3A: Strict read-only PSCI whitelist */
    assert(p1603_psci_ro_allowed(0x84000000u, 0, 0));
    assert(p1603_psci_ro_allowed(0x8400000au, 0xc4000001u, 0));
    assert(p1603_psci_ro_allowed(0x8400000au, 0x84000002u, 0));
    assert(p1603_psci_ro_allowed(0x8400000au, 0xc400000eu, 0));
    assert(p1603_psci_ro_allowed(0x8400000au, 0xc4000010u, 0));
    assert(p1603_psci_ro_allowed(0xc4000004u, 0x100u, 0));
    assert(!p1603_psci_ro_allowed(0xc4000001u, 0, 0));
    assert(!p1603_psci_ro_allowed(0x84000002u, 0, 0));
    assert(!p1603_psci_ro_allowed(0xc4000003u, 0x100u, 0));
    assert(!p1603_psci_ro_allowed(0xc400000eu, 0, 0));
    assert(!p1603_psci_ro_allowed(0x84000008u, 0, 0));
    assert(!p1603_psci_ro_allowed(0x84000009u, 0, 0));
    assert(!p1603_psci_ro_allowed(0x84000000u, 1, 0));
    assert(!p1603_psci_ro_allowed(0x8400000au, 0xc4000001u, 1));
    assert(!p1603_psci_ro_allowed(0xc4000004u, 0, 0));

    printf("PASS test_s9_p1603_tier1\n");
    return 0;
}
