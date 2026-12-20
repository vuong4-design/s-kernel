/* P1597: Sustained guarded GPU auto-idle lease and MIF-aware wake-latency
 * adaptive grace/cooldown policy (c68=1 opt-in).
 * No new boot arguments, no change to thermal/MIF/bus/charger/PSCI policies,
 * and strict fail-closed latch on any GPU/wake/state fault. */
#ifndef HAKIOS_P1597_GPU_IDLE_H
#define HAKIOS_P1597_GPU_IDLE_H
#include <stdint.h>

#define P1597_GPU_SESSION_S          3600u
#define P1597_GPU_SESSION_GATES      256u
#define P1597_GPU_MAX_SESSIONS       24u
#define P1597_GPU_MAX_GATES          6144u
#define P1597_GPU_MAX_MS             86400000ull
#define P1597_GPU_COOLDOWN_MS        30000ull

#define P1597_GPU_SHORT_OFF_NS       5000000000ull
#define P1597_GPU_LONG_OFF_NS        15000000000ull
#define P1597_GPU_WAKE_SLOW_NS       3000000ull   /* pure Mali G3D power-on */
#define P1597_GPU_WAKE_FAST_NS       2500000ull   /* observed healthy S9: 1.25..1.60 ms */
#define P1597_GPU_TOTAL_WAKE_SLOW_NS 15000000ull  /* MIF/bus FVP restore + Mali power-on */
#define P1597_GPU_TOTAL_WAKE_FAST_NS 12000000ull  /* observed healthy S9: 7.1..7.7 ms */

#define P1597_GPU_GRACE_BACKOFF_MS   15000u
#define P1597_GPU_GRACE_MID_MS       10000u
#define P1597_GPU_GRACE_WARM_MS      6000u
#define P1597_GPU_GRACE_FAST_MS      5000u

/* Clean session close predicate for sustained rollover:
 * - Never clean after any hardware/job/wake fault or manual stop (stop=6)
 *   or state mismatch (stop=4).
 * - Permits clean rollover after timer expiry (stop=1), gate rollover
 *   (stop=2), or thermal/display guard close (stop=3), including when the
 *   watchdog closed cleanly while the GPU was OFF (forced=1, gates==jobs+1). */
static inline unsigned
p1597_gpu_clean(unsigned result, unsigned stop, unsigned fault, unsigned failed,
    unsigned forced, unsigned gates, unsigned jobs)
{
    if (fault || failed)
        return 0;
    if (stop != 1u && stop != 2u && stop != 3u)
        return 0;
    if (forced)
        return (result == 2u || result == 3u) && gates == jobs + 1u;
    return (result == 1u || result == 2u) && gates == jobs;
}

static inline unsigned
p1597_gpu_plan(uint64_t spent_ms, unsigned gates, unsigned sessions,
    unsigned stop, unsigned clean, uint64_t since_ms)
{
    if (sessions >= P1597_GPU_MAX_SESSIONS || spent_ms >= P1597_GPU_MAX_MS ||
        gates >= P1597_GPU_MAX_GATES)
        return 0;
    if (sessions) {
        if ((stop != 1u && stop != 2u && stop != 3u) || !clean ||
            since_ms < P1597_GPU_COOLDOWN_MS)
            return 0;
    }
    uint64_t rem_s = (P1597_GPU_MAX_MS - spent_ms) / 1000u;
    if (rem_s > P1597_GPU_SESSION_S)
        rem_s = P1597_GPU_SESSION_S;
    return rem_s >= 30u ? (unsigned)rem_s : 0u;
}

static inline unsigned
p1597_gpu_gate_limit(unsigned gates)
{
    if (gates >= P1597_GPU_MAX_GATES)
        return 0;
    unsigned rem = P1597_GPU_MAX_GATES - gates;
    return rem > P1597_GPU_SESSION_GATES ? P1597_GPU_SESSION_GATES : rem;
}

/* Paired grace/cooldown step using pure Mali hardware wake latency
 * (excluding synchronous MIF/bus FVP restore) while still guarding total
 * wake latency against stalled ACPM/bus restores. */
static inline unsigned
p1597_gpu_grace_next(unsigned *streak, uint64_t off_ns,
    uint64_t gpu_wake_ns, uint64_t total_wake_ns)
{
    if (!streak || gpu_wake_ns == 0 || total_wake_ns < gpu_wake_ns ||
        off_ns < P1597_GPU_SHORT_OFF_NS ||
        gpu_wake_ns > P1597_GPU_WAKE_SLOW_NS ||
        total_wake_ns > P1597_GPU_TOTAL_WAKE_SLOW_NS) {
        if (streak)
            *streak = 0;
        return P1597_GPU_GRACE_BACKOFF_MS;
    }
    if (off_ns >= P1597_GPU_LONG_OFF_NS &&
        gpu_wake_ns <= P1597_GPU_WAKE_FAST_NS &&
        total_wake_ns <= P1597_GPU_TOTAL_WAKE_FAST_NS) {
        if (*streak < 2u)
            (*streak)++;
        return *streak >= 2u ? P1597_GPU_GRACE_FAST_MS : P1597_GPU_GRACE_WARM_MS;
    }
    *streak = 0;
    return P1597_GPU_GRACE_MID_MS;
}

#endif
