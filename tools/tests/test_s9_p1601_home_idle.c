#include <assert.h>
#include <stdio.h>
#include "../../userland/src/s9_p1601_clock_idle.h"
#include "../../drivers/input/ssp/hakios.p1601_shub.h"
#include "../../drivers/gpu/mali/hakios.p1601_gpu_grace.h"

int main(void)
{
    /* === 1. Package 1: Main Home Clock icon minute-accurate idle === */
    uint64_t t0 = 100000000ULL; /* 100 s */
    /* Always forward first tick (last_forward == 0) */
    assert(!s9_p1601_clock_should_skip(t0, t0 - 5000000ULL, 0, 1000, 1000, true, true, true, true, false));
    /* Within same minute, quiet >= 3 s -> skip */
    assert(s9_p1601_clock_should_skip(t0, t0 - 3000000ULL, t0 - 100000ULL, 1000, 1000, true, true, true, true, false));
    /* Wall-clock minute rolled over -> forward immediately */
    assert(!s9_p1601_clock_should_skip(t0, t0 - 5000000ULL, t0 - 100000ULL, 1000, 1001, true, true, true, true, false));
    /* Monotonic 60 s safety ceiling -> forward even if wall-clock unchanged */
    assert(!s9_p1601_clock_should_skip(t0, t0 - 65000000ULL, t0 - 60000000ULL, 1000, 1000, true, true, true, true, false));
    /* Recent touch (< 3 s) -> immediate fail-open to 10 Hz */
    assert(!s9_p1601_clock_should_skip(t0, t0 - 2999999ULL, t0 - 100000ULL, 1000, 1000, true, true, true, true, false));
    /* Fail-open on any guard failure: home not ready, non-clock, non-class target, hook missing, manual override */
    assert(!s9_p1601_clock_should_skip(t0, t0 - 5000000ULL, t0 - 100000ULL, 1000, 1000, false, true, true, true, false));
    assert(!s9_p1601_clock_should_skip(t0, t0 - 5000000ULL, t0 - 100000ULL, 1000, 1000, true, false, true, true, false));
    assert(!s9_p1601_clock_should_skip(t0, t0 - 5000000ULL, t0 - 100000ULL, 1000, 1000, true, true, false, true, false));
    assert(!s9_p1601_clock_should_skip(t0, t0 - 5000000ULL, t0 - 100000ULL, 1000, 1000, true, true, true, false, false));
    assert(!s9_p1601_clock_should_skip(t0, t0 - 5000000ULL, t0 - 100000ULL, 1000, 1000, true, true, true, true, true));

    /* === 2. Package 2A: SHUB accelerometer stationary throttle & hub-says quiet === */
    struct p1601_accel_motion m = {0};
    uint64_t ns = 10000000000ULL;
    assert(!p1601_accel_sample(&m, -180, 530, 4040, ns));
    assert(!p1601_accel_sample(&m, -185, 528, 4045, ns + 2999999999ULL));
    assert(p1601_accel_sample(&m, -182, 531, 4042, ns + 3000000000ULL));
    /* Sudden motion (> 240 counts) immediately breaks stillness */
    assert(!p1601_accel_sample(&m, 100, 531, 4042, ns + 3020000000ULL));
    assert(!p1601_accel_sample(&m, 100, 531, 4042, ns + 5000000000ULL));
    assert(p1601_accel_sample(&m, 100, 531, 4042, ns + 6020000000ULL));

    /* Eligibility checks */
    assert(p1601_accel_idle_eligible(true, true, false, true, false, false, true, true, 20u, true, 20u, false));
    assert(p1601_accel_idle_eligible(true, true, false, true, false, false, true, true, P1601_ACCEL_BOOT_SENTINEL, true, 20u, false));
    /* Reject non-20ms custom user request (e.g. 5ms game/VR or 100ms), touch active, motion, second reader, GNSS, fault */
    assert(!p1601_accel_idle_eligible(true, true, false, true, false, false, true, true, 5u, true, 5u, false));
    assert(!p1601_accel_idle_eligible(true, true, false, true, false, false, false, true, 20u, true, 20u, false));
    assert(!p1601_accel_idle_eligible(true, true, false, true, false, false, true, false, 20u, true, 20u, false));
    assert(!p1601_accel_idle_eligible(true, true, false, false, false, false, true, true, 20u, true, 20u, false));
    assert(!p1601_accel_idle_eligible(true, true, false, true, true, false, true, true, 20u, true, 20u, false));
    assert(!p1601_accel_idle_eligible(true, true, true, true, false, false, true, true, 20u, true, 20u, false));
    /* Once active at 200 ms, stays eligible while still quiet+stationary */
    assert(p1601_accel_idle_eligible(true, true, false, true, false, false, true, true, 20u, true, 200u, true));
    /* Not yet active and already >= 200 ms -> no-op */
    assert(!p1601_accel_idle_eligible(true, true, false, true, false, false, true, true, 20u, true, 200u, false));

    /* Hub text debug suppression */
    assert(p1601_hub_text_suppress(true, true, false, "says", "Sensor_ACC--182,530,4040,20,-1"));
    assert(p1601_hub_text_suppress(true, true, false, "says", "Sensor_Algo => .[SSP_MCU] ..."));
    assert(p1601_hub_text_suppress(true, true, false, "says", "MG- 0, -848 397 -1886."));
    assert(!p1601_hub_text_suppress(true, false, false, "says", "Sensor_ACC--182,530,4040")); /* boot logs kept */
    assert(!p1601_hub_text_suppress(true, true, true, "says", "Sensor_ACC--182,530,4040"));   /* shub_log=1 kept */
    assert(!p1601_hub_text_suppress(true, true, false, "says", "Sensor_ACC FAIL Reset"));     /* errors kept */

    /* === 3. Package 2B: Non-interactive GPU grace trim === */
    /* Healthy quiet minute tick -> 1500 ms floor */
    assert(p1601_gpu_grace_trim(5000u, true, 55000000000ULL, 1400000ULL, 7500000ULL) == 1500u);
    assert(p1601_gpu_grace_trim(6000u, true, 15000000000ULL, 2500000ULL, 12000000ULL) == 1500u);
    /* Interactive touch -> keep full P1597 grace */
    assert(p1601_gpu_grace_trim(5000u, false, 55000000000ULL, 1400000ULL, 7500000ULL) == 5000u);
    /* Backoff / mid grace, short OFF, or slow wake -> keep P1597 grace */
    assert(p1601_gpu_grace_trim(10000u, true, 55000000000ULL, 1400000ULL, 7500000ULL) == 10000u);
    assert(p1601_gpu_grace_trim(15000u, true, 55000000000ULL, 1400000ULL, 7500000ULL) == 15000u);
    assert(p1601_gpu_grace_trim(5000u, true, 14999999999ULL, 1400000ULL, 7500000ULL) == 5000u);
    assert(p1601_gpu_grace_trim(5000u, true, 55000000000ULL, 2500001ULL, 7500000ULL) == 5000u);
    assert(p1601_gpu_grace_trim(5000u, true, 55000000000ULL, 1400000ULL, 12000001ULL) == 5000u);

    puts("PASS P1601 home idle clock + SHUB accel + GPU grace unit tests");
    return 0;
}
