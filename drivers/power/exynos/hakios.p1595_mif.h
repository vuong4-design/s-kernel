#ifndef HAKIOS_P1595_MIF_H
#define HAKIOS_P1595_MIF_H
#include <stdbool.h>
#include <stdint.h>
#include "hakios.p1594_bus.h"

/* P1595 / Rev15.2.75 Galaxy S9 Non-Interactive Storm Lock, MFC Idle Gate Fix,
 * and Conservative Intermediate Static-Screen ACPM MIF DVFS:
 * 1. Non-interactive BIG park lock & storm ceiling (Package A1):
 *    PosterBoard (Mach priority 31) and runningboardd (priority 37) cause p1566
 *    to classify their threads as 92-99% "fg", tripping P1594 high_fg_streak
 *    and causing +3.66 C/s RAPID_RISE at boot ~340 s while the screen is 100%
 *    untouched and static. When fingers == 0 && !interactive_now &&
 *    boost_floor == 0, keep BIG M3 soft-parked (big_rec = 0, 598 MHz) and keep
 *    LITTLE A55 capped (715 MHz when >= 57 C, 598 MHz when >= 62 C in 295-475 s)
 *    regardless of p1566 priority. Real touch or interactive frames unpark in
 *    0 ms.
 * 2. Idle MFC leaf auto-QCH fix (Package A2):
 *    Retains hardware-qualified single-leaf P545_MFC_QCH (0x302C) only, checks
 *    QCH control bits [1:0] instead of UINT32_MAX, records skip-reason bitmask,
 *    and retries once settled on idle ticks.
 * 3. Conservative static-screen ACPM MIF DVFS (Option B1):
 *    Initializes Samsung Exynos 9810 FVP constraint table on ACPM channel 1
 *    (DATA_INIT per filtered OPP <= 2093 MHz + SET_CONST at 1794 MHz) from
 *    validated ECT MINLOCK & FVMAP snapshots, then steps MIF conservatively
 *    1794 -> 1539 -> 1352 -> 1014 MHz (737.5 -> 600.0 mV, >16 GB/s) ONLY while
 *    INT >= 400 MHz (before INT steps down to 178 MHz), and restores INT ->
 *    534 MHz BEFORE stepping MIF back 1014 -> 1352 -> 1539 -> 1794 MHz on any
 *    DECON, Mali G3D, MFC, UFS DMA, touch, or moving-frame wake. */
enum {
    P1595_MIF_AWAKE_KHZ = 1794000u,
    P1595_MIF_STEP1_KHZ = 1539000u,
    P1595_MIF_STEP2_KHZ = 1352000u,
    P1595_MIF_IDLE_KHZ = 1014000u,
    P1595_MIF_MAX_FVP_KHZ = 2093000u,
    P1595_MIF_MIN_INT_FOR_IDLE_KHZ = 178000u,
    P1595_FVP_DATA_INIT = 5u,
    P1595_FVP_SET_CONST = 1u,
    P1595_STORM_WINDOW_LIT_LOAD = 35u,
    P1595_STORM_IDLE_LIT_LOAD = 55u,
    P1595_STORM_HOT_SOC_MC = 57000,
    P1595_STORM_VHOT_SOC_MC = 62000,
    P1595_STORM_LIT_WARM_CAP_KHZ = 715000u,
    P1595_STORM_LIT_VHOT_CAP_KHZ = 598000u,
    P1595_MFC_IDLE_RETRIES = 4u
};

static inline bool p1595_mif_opp_allowed(uint32_t khz) {
    return khz == (uint32_t)P1595_MIF_AWAKE_KHZ ||
           khz == (uint32_t)P1595_MIF_STEP1_KHZ ||
           khz == (uint32_t)P1595_MIF_STEP2_KHZ ||
           khz == (uint32_t)P1595_MIF_IDLE_KHZ;
}

static inline uint32_t p1595_mif_next_down(uint32_t cur_khz) {
    if (cur_khz == (uint32_t)P1595_MIF_AWAKE_KHZ) return (uint32_t)P1595_MIF_STEP1_KHZ;
    if (cur_khz == (uint32_t)P1595_MIF_STEP1_KHZ) return (uint32_t)P1595_MIF_STEP2_KHZ;
    if (cur_khz == (uint32_t)P1595_MIF_STEP2_KHZ) return (uint32_t)P1595_MIF_IDLE_KHZ;
    return 0u;
}

static inline uint32_t p1595_mif_next_up(uint32_t cur_khz) {
    if (cur_khz == (uint32_t)P1595_MIF_IDLE_KHZ) return (uint32_t)P1595_MIF_STEP2_KHZ;
    if (cur_khz == (uint32_t)P1595_MIF_STEP2_KHZ) return (uint32_t)P1595_MIF_STEP1_KHZ;
    if (cur_khz == (uint32_t)P1595_MIF_STEP1_KHZ) return (uint32_t)P1595_MIF_AWAKE_KHZ;
    return 0u;
}

static inline uint32_t p1595_idle_big_cores(struct p1592_idle_park_state *s,
        const struct p1594_fg_tracker *t, bool eff_fg_valid,
        uint32_t eff_fg_lit, uint32_t eff_fg_big,
        bool eligible, uint64_t active_quiet_ms, uint32_t fingers,
        bool interactive_now, uint32_t boost_floor,
        uint32_t lit_load, uint32_t big_sum, uint32_t all_big_cores,
        uint64_t *storm_park_locks) {
    if (!eligible || fingers != 0u || interactive_now || boost_floor != 0u) {
        p1592_idle_force_unpark(s);
        return all_big_cores;
    }
    if (s->parked) {
        if (active_quiet_ms < (uint64_t)P1592_PARK_QUIET_MS) {
            p1592_idle_force_unpark(s);
            return all_big_cores;
        }
        /* Stay strictly soft-parked while screen is untouched & non-interactive,
         * even when PosterBoard/runningboardd run at Mach priority 31-37. */
        if (storm_park_locks &&
            ((t && t->high_fg_streak >= (unsigned)P1594_FG_HIGH_STREAK) ||
             lit_load >= (uint32_t)P1595_STORM_WINDOW_LIT_LOAD))
            (*storm_park_locks)++;
        return 0u;
    }
    bool quiet_load = eff_fg_valid
        ? (eff_fg_lit <= (uint32_t)P1593_FG_IDLE_MAX_LOAD &&
           eff_fg_big <= (uint32_t)P1593_FG_IDLE_MAX_LOAD)
        : (lit_load <= (uint32_t)P1592_PARK_LIT_MAX_LOAD &&
           big_sum <= (uint32_t)P1592_PARK_BIG_MAX_SUM);
    if (active_quiet_ms >= (uint64_t)P1592_PARK_QUIET_MS && quiet_load) {
        if (++s->quiet_windows >= (unsigned)P1592_PARK_QUIET_WINDOWS) {
            s->parked = true;
            s->parks++;
            return 0u;
        }
    } else {
        s->quiet_windows = 0u;
    }
    return all_big_cores;
}

static inline uint32_t p1595_bg_storm_big_cap_khz(bool enabled, bool parked,
        bool interactive_now, uint32_t fingers) {
    if (!enabled || !parked || interactive_now || fingers != 0u)
        return 0u;
    return (uint32_t)P1594_STORM_BIG_CAP_KHZ;
}

static inline uint32_t p1595_bg_storm_lit_cap_khz(bool enabled, bool parked,
        bool interactive_now, uint32_t fingers,
        uint32_t lit_load, uint64_t uptime_ms, int32_t soc_mc) {
    if (!enabled || !parked || interactive_now || fingers != 0u)
        return 0u;
    bool in_poster_window =
        uptime_ms >= (uint64_t)P1594_STORM_WINDOW_START_MS &&
        uptime_ms <= (uint64_t)P1594_STORM_WINDOW_END_MS;
    uint32_t thresh = in_poster_window
        ? (uint32_t)P1595_STORM_WINDOW_LIT_LOAD
        : (uint32_t)P1595_STORM_IDLE_LIT_LOAD;
    if (lit_load < thresh)
        return 0u;
    if (in_poster_window && soc_mc >= (int32_t)P1595_STORM_VHOT_SOC_MC)
        return (uint32_t)P1595_STORM_LIT_VHOT_CAP_KHZ;
    return soc_mc >= (int32_t)P1595_STORM_HOT_SOC_MC
        ? (uint32_t)P1595_STORM_LIT_WARM_CAP_KHZ
        : (uint32_t)P1594_STORM_LIT_CAP_KHZ;
}

struct p1595_mif_state {
    bool fvp_ready;
    bool scaled;
    bool fault;
    uint32_t mif_khz;
    unsigned enters;
    unsigned wakes;
    int fvp_err;
    int set_err;
};
#endif
