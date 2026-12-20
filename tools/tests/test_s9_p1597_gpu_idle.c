#include <assert.h>
#include <stdio.h>
#include "../../drivers/gpu/mali/hakios.p1597_gpu_idle.h"

int main(void)
{
    /* 1. Sustained session plan: 3600s / 256 gates per session, 24h / 6144 gates max */
    assert(p1597_gpu_plan(0, 0, 0, 0, 0, 0) == 3600u);
    assert(p1597_gpu_gate_limit(0) == 256u);
    assert(p1597_gpu_gate_limit(6000) == 144u);
    assert(p1597_gpu_gate_limit(6144) == 0u);

    /* Clean rollover allowed for stop=1 (expiry), stop=2 (gate rollover), stop=3 (thermal/display) */
    for (unsigned stop = 1; stop <= 3; stop++) {
        assert(p1597_gpu_plan(3600000ull, 60, 1, stop, 1, 30000ull) == 3600u);
        assert(p1597_gpu_plan(3600000ull, 60, 1, stop, 1, 29999ull) == 0u); /* 30s cooldown */
        assert(p1597_gpu_plan(3600000ull, 60, 1, stop, 0, 30000ull) == 0u); /* unclean */
    }
    /* Hard permanent stop on stop=4 (mismatch), stop=5 (fault), stop=6 (manual) */
    for (unsigned stop = 4; stop <= 6; stop++) {
        assert(p1597_gpu_plan(3600000ull, 60, 1, stop, 1, 60000ull) == 0u);
        assert(!p1597_gpu_clean(2, stop, 0, 0, 0, 10, 10));
    }

    /* Remaining boot budget clamping & ceiling enforcement */
    assert(p1597_gpu_plan(86370000ull, 60, 1, 1, 1, 30000ull) == 30u);
    assert(p1597_gpu_plan(86370001ull, 60, 1, 1, 1, 30000ull) == 0u);
    assert(p1597_gpu_plan(86400000ull, 60, 1, 1, 1, 30000ull) == 0u);
    assert(p1597_gpu_plan(3600000ull, 6144, 1, 1, 1, 30000ull) == 0u);
    assert(p1597_gpu_plan(3600000ull, 60, 24, 1, 1, 30000ull) == 0u);

    /* Clean close predicate: both awake close (forced=0) and OFF expiry (forced=1, gates==jobs+1) */
    assert(p1597_gpu_clean(2, 1, 0, 0, 1, 11, 10)); /* trace3-hostv2-A exact stop=1 case */
    assert(p1597_gpu_clean(3, 1, 0, 0, 1, 1, 0));   /* forced close after 1 OFF, 0 jobs */
    assert(!p1597_gpu_clean(2, 1, 0, 0, 1, 10, 10)); /* forced=1 requires gates==jobs+1 */
    assert(!p1597_gpu_clean(1, 1, 0, 0, 1, 1, 0));   /* result=1 invalid with forced=1 */
    assert(p1597_gpu_clean(2, 3, 0, 0, 0, 5, 5));   /* thermal close while awake */
    assert(p1597_gpu_clean(1, 3, 0, 0, 0, 0, 0));   /* thermal close before any OFF */
    assert(!p1597_gpu_clean(2, 3, 0, 0, 0, 6, 5));  /* awake close requires gates==jobs */
    assert(!p1597_gpu_clean(2, 1, 1, 0, 1, 11, 10)); /* fault latches permanently */
    assert(!p1597_gpu_clean(2, 1, 0, 1, 1, 11, 10)); /* wake_failed latches permanently */
    assert(!p1597_gpu_clean(4, 1, 0, 0, 0, 5, 5));   /* result=4 fault */

    /* 2. Replay exact trace3-hostv2-A 10 tickets (pure Mali wake 1.25..1.60ms, total w/ MIF restore 7.1..7.65ms) */
    const struct { uint64_t off_ms; uint64_t gpu_us; uint64_t total_us; unsigned want_ms; } trace3a[10] = {
        { 41840, 1601, 7600, 6000 },
        { 44960, 1299, 7129, 5000 },
        { 44970, 1479, 7459, 5000 },
        { 44970, 1549, 7650, 5000 },
        { 16230, 1443, 7400, 5000 },
        { 29930, 1520, 7547, 5000 },
        { 44850, 1514, 7407, 5000 },
        { 44920, 1552, 7346, 5000 },
        { 44960, 1257, 7121, 5000 },
        { 44960, 1552, 7596, 5000 },
    };
    unsigned streak = 0;
    unsigned saved_ms = 0;
    for (unsigned i = 0; i < 10; i++) {
        unsigned g = p1597_gpu_grace_next(&streak,
            trace3a[i].off_ms * 1000000ull,
            trace3a[i].gpu_us * 1000ull,
            trace3a[i].total_us * 1000ull);
        assert(g == trace3a[i].want_ms);
        saved_ms += (15000u - g);
    }
    assert(streak == 2u);
    assert(saved_ms == 99000u); /* 99.0 s recovered per 600 s window */

    /* 3. Safety backoff guards: thrashing (<5s OFF), slow Mali (>3ms), slow total (>15ms), invalid timings */
    assert(p1597_gpu_grace_next(&streak, 4999000000ull, 1500000ull, 7500000ull) == 15000u && streak == 0);
    streak = 2;
    assert(p1597_gpu_grace_next(&streak, 45000000000ull, 3001000ull, 8000000ull) == 15000u && streak == 0);
    streak = 2;
    assert(p1597_gpu_grace_next(&streak, 45000000000ull, 1500000ull, 15001000ull) == 15000u && streak == 0);
    streak = 2;
    assert(p1597_gpu_grace_next(&streak, 45000000000ull, 0ull, 7500000ull) == 15000u && streak == 0);
    streak = 2;
    assert(p1597_gpu_grace_next(&streak, 45000000000ull, 8000000ull, 7000000ull) == 15000u && streak == 0);
    assert(p1597_gpu_grace_next(NULL, 45000000000ull, 1500000ull, 7500000ull) == 15000u);

    /* Moderate OFF (5..15s) or non-fast wake (2.5..3.0ms pure or 12..15ms total) -> 10000ms, resets streak */
    streak = 2;
    assert(p1597_gpu_grace_next(&streak, 10000000000ull, 1500000ull, 7500000ull) == 10000u && streak == 0);
    streak = 2;
    assert(p1597_gpu_grace_next(&streak, 45000000000ull, 2700000ull, 8000000ull) == 10000u && streak == 0);
    streak = 2;
    assert(p1597_gpu_grace_next(&streak, 45000000000ull, 1500000ull, 13000000ull) == 10000u && streak == 0);

    puts("PASS P1597 sustained GPU auto-idle lease and MIF-aware paired 5s grace/cooldown");
    return 0;
}
