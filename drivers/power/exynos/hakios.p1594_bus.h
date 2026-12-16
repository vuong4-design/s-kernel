#ifndef HAKIOS_P1594_BUS_H
#define HAKIOS_P1594_BUS_H
#include <stdbool.h>
#include <stdint.h>
#include "hakios.p1593_power.h"

/* P1594 / Rev15.2.74 Galaxy S9 static-screen ACPM bus DVFS, idle MFC PD gate,
 * sticky-FG BIG soft-park, 598 MHz BIG floor, and 300-470s storm containment:
 * 1. Sticky foreground accounting (P1594_FG_STICKY_WINDOWS = 50, ~2.0 s) masks
 *    transient p1567 in-flight context-switch invalidations so non-interactive
 *    background bursts (PosterBoard / *PosterExtension, dasd) never falsely
 *    unpark BIG M3 cores (eliminating 242 idle park/unpark cycles).
 * 2. Non-interactive storm ceiling: while parked with fingers == 0 and no
 *    moving frames, clamp BIG M3 to 598 MHz (625 mV) and clamp LITTLE A55 to
 *    832 MHz (715 MHz when SoC >= 60 C) during 295-475s scheduled storms or
 *    heavy background bursts, preventing >= 2.0 C/s RAPID_RISE stops.
 * 3. Lower BIG M3 static-idle floor from 650 MHz (675 mV) to 598 MHz (625 mV)
 *    while soft-parked and non-interactive.
 * 4. Idle pd-mfc power-domain gate when mfc_opens == 0 after boot selftest,
 *    synchronously restoring pd-mfc + DTZPC + SysMMU + RISC firmware on open.
 * 5. Synchronized static-screen ACPM DVFS scaling for INT (534 -> 178 MHz,
 *    794 -> 581 mV), DISP (400 -> 200 MHz, 625 -> 581 mV), and FSYS0
 *    (336 -> 134 MHz, 725 -> 600 mV) when fb_psr has masked TE >= 1 s, GPU
 *    G3D is OFF, MFC is idle, and UFS has no in-flight transfer, restoring
 *    synchronously BEFORE DECON psr_wake, Mali power-on, MFC open, or touch.
 * 6. Near-full (>= 99.0% SoC, >= 4.315 V) warm (>= 58 C SoC or >= 37.5 C bat)
 *    MAX77705 900 -> 475 mA buck thermal relief with clean hysteresis re-arm. */
enum {
    P1594_BIG_DEFAULT_FLOOR_KHZ = 650000u,
    P1594_BIG_IDLE_FLOOR_KHZ = 598000u,
    P1594_FG_STICKY_WINDOWS = 50u,
    P1594_FG_HIGH_LOAD = 50u,
    P1594_FG_HIGH_STREAK = 3u,
    P1594_STORM_BIG_CAP_KHZ = 598000u,
    P1594_STORM_LIT_CAP_KHZ = 832000u,
    P1594_STORM_LIT_HOT_CAP_KHZ = 715000u,
    P1594_STORM_HOT_SOC_MC = 60000,
    P1594_STORM_WINDOW_START_MS = 295000u,
    P1594_STORM_WINDOW_END_MS = 475000u,
    P1594_STORM_WINDOW_LIT_LOAD = 45u,
    P1594_STORM_IDLE_LIT_LOAD = 60u,
    P1594_INT_AWAKE_KHZ = 534000u,
    P1594_INT_MID_KHZ = 336000u,
    P1594_INT_IDLE_KHZ = 178000u,
    P1594_DISP_AWAKE_KHZ = 400000u,
    P1594_DISP_IDLE_KHZ = 200000u,
    P1594_FSYS0_AWAKE_KHZ = 336000u,
    P1594_FSYS0_MID_KHZ = 200000u,
    P1594_FSYS0_IDLE_KHZ = 134000u,
    P1594_BUS_PSR_QUIET_MS = 1000u,
    P1594_BUS_QUIET_WINDOWS = 4u,
    P1594_CHG_FULL_SOC = 9900u,
    P1594_CHG_FULL_UV = 4315000u,
    P1594_CHG_WARM_SOC_MC = 58000,
    P1594_CHG_WARM_BATT_DC = 3750,
    P1594_CHG_REARM_SOC = 9750u,
    P1594_CHG_COOL_SOC_MC = 54000
};

struct p1594_fg_tracker {
    bool has_sample;
    uint32_t last_fg_lit;
    uint32_t last_fg_big;
    unsigned stale_windows;
    unsigned high_fg_streak;
    uint64_t sticky_saves;
};

static inline bool p1594_fg_update(struct p1594_fg_tracker *t, bool raw_valid,
        uint32_t raw_fg_lit, uint32_t raw_fg_big,
        uint32_t *out_fg_lit, uint32_t *out_fg_big) {
    if (raw_valid) {
        t->has_sample = true;
        t->last_fg_lit = raw_fg_lit;
        t->last_fg_big = raw_fg_big;
        t->stale_windows = 0u;
        if (raw_fg_lit >= (uint32_t)P1594_FG_HIGH_LOAD ||
            raw_fg_big >= (uint32_t)P1594_FG_HIGH_LOAD) {
            if (t->high_fg_streak < 100u) t->high_fg_streak++;
        } else {
            t->high_fg_streak = 0u;
        }
        if (out_fg_lit) *out_fg_lit = raw_fg_lit;
        if (out_fg_big) *out_fg_big = raw_fg_big;
        return true;
    }
    if (t->has_sample && t->stale_windows < (unsigned)P1594_FG_STICKY_WINDOWS) {
        t->stale_windows++;
        t->sticky_saves++;
        if (out_fg_lit) *out_fg_lit = t->last_fg_lit;
        if (out_fg_big) *out_fg_big = t->last_fg_big;
        return true;
    }
    t->high_fg_streak = 0u;
    if (out_fg_lit) *out_fg_lit = 0u;
    if (out_fg_big) *out_fg_big = 0u;
    return false;
}

static inline uint32_t p1594_idle_big_cores(struct p1592_idle_park_state *s,
        const struct p1594_fg_tracker *t, bool eff_fg_valid,
        uint32_t eff_fg_lit, uint32_t eff_fg_big,
        bool eligible, uint64_t active_quiet_ms, uint32_t fingers,
        bool interactive_now, uint32_t boost_floor,
        uint32_t lit_load, uint32_t big_sum, uint32_t all_big_cores) {
    if (!eligible || fingers != 0u || interactive_now || boost_floor != 0u) {
        p1592_idle_force_unpark(s);
        return all_big_cores;
    }
    if (s->parked) {
        if (active_quiet_ms < (uint64_t)P1592_PARK_QUIET_MS ||
            (t && t->high_fg_streak >= (unsigned)P1594_FG_HIGH_STREAK)) {
            p1592_idle_force_unpark(s);
            return all_big_cores;
        }
        /* Stay soft-parked across non-interactive background storms
         * (PosterBoard / *PosterExtension, dasd) even when raw p1567
         * windows drop invalid on heavy context switching. */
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

static inline uint32_t p1594_big_idle_floor_khz(uint32_t base_floor,
        bool enabled, bool parked, bool interactive_now, uint32_t fingers) {
    if (enabled && parked && !interactive_now && fingers == 0u &&
        base_floor == (uint32_t)P1594_BIG_DEFAULT_FLOOR_KHZ)
        return (uint32_t)P1594_BIG_IDLE_FLOOR_KHZ;
    return base_floor;
}

static inline uint32_t p1594_bg_storm_big_cap_khz(bool enabled, bool parked,
        bool interactive_now, uint32_t fingers, unsigned high_fg_streak) {
    if (!enabled || !parked || interactive_now || fingers != 0u ||
        high_fg_streak >= (unsigned)P1594_FG_HIGH_STREAK)
        return 0u;
    return (uint32_t)P1594_STORM_BIG_CAP_KHZ;
}

static inline uint32_t p1594_bg_storm_lit_cap_khz(bool enabled, bool parked,
        bool interactive_now, uint32_t fingers, unsigned high_fg_streak,
        uint32_t lit_load, uint64_t uptime_ms, int32_t soc_mc) {
    if (!enabled || !parked || interactive_now || fingers != 0u ||
        high_fg_streak >= (unsigned)P1594_FG_HIGH_STREAK)
        return 0u;
    bool in_poster_window =
        uptime_ms >= (uint64_t)P1594_STORM_WINDOW_START_MS &&
        uptime_ms <= (uint64_t)P1594_STORM_WINDOW_END_MS;
    uint32_t thresh = in_poster_window
        ? (uint32_t)P1594_STORM_WINDOW_LIT_LOAD
        : (uint32_t)P1594_STORM_IDLE_LIT_LOAD;
    if (lit_load < thresh)
        return 0u;
    return soc_mc >= (int32_t)P1594_STORM_HOT_SOC_MC
        ? (uint32_t)P1594_STORM_LIT_HOT_CAP_KHZ
        : (uint32_t)P1594_STORM_LIT_CAP_KHZ;
}

struct p1594_bus_state {
    bool scaled;
    bool fault;
    unsigned quiet_windows;
    unsigned enters;
    unsigned wakes;
    uint32_t int_khz;
    uint32_t disp_khz;
    uint32_t fsys0_khz;
};

static inline bool p1594_bus_raw_eligible(bool enabled, bool start_done,
        bool acpm_clean, bool fault, uint32_t fingers, bool interactive_now,
        uint64_t active_quiet_ms, uint64_t psr_idle_ms,
        bool gpu_off, bool mfc_idle, bool ufs_busy) {
    return enabled && start_done && acpm_clean && !fault &&
        fingers == 0u && !interactive_now &&
        active_quiet_ms >= (uint64_t)P1592_PARK_QUIET_MS &&
        psr_idle_ms >= (uint64_t)P1594_BUS_PSR_QUIET_MS &&
        gpu_off && mfc_idle && !ufs_busy;
}

/* Returns: 0 = no action, 1 = enter low bus OPPs, 2 = restore awake OPPs. */
static inline unsigned p1594_bus_eval(struct p1594_bus_state *b,
        bool raw_eligible, bool force_wake) {
    if (force_wake || !raw_eligible) {
        b->quiet_windows = 0u;
        return b->scaled ? 2u : 0u;
    }
    if (b->scaled)
        return 0u;
    if (++b->quiet_windows >= (unsigned)P1594_BUS_QUIET_WINDOWS)
        return 1u;
    return 0u;
}

static inline bool p1594_chg_nearfull_warm(bool enabled, bool valid,
        unsigned soc_hundredths, uint32_t uv, int p94_hottest_mc, int p94_batt_dc) {
    if (!enabled || !valid)
        return false;
    if (soc_hundredths < (unsigned)P1594_CHG_FULL_SOC ||
        uv < (uint32_t)P1594_CHG_FULL_UV)
        return false;
    return p94_hottest_mc >= (int)P1594_CHG_WARM_SOC_MC ||
           p94_batt_dc >= (int)P1594_CHG_WARM_BATT_DC;
}

static inline bool p1594_chg_rearm_eligible(bool base_therm_only,
        unsigned soc_hundredths, int p94_hottest_mc) {
    if (!base_therm_only)
        return false;
    if (soc_hundredths >= (unsigned)P1594_CHG_FULL_SOC)
        return p94_hottest_mc >= 1000 && p94_hottest_mc <= (int)P1594_CHG_COOL_SOC_MC;
    return soc_hundredths <= (unsigned)P1594_CHG_REARM_SOC ||
           (p94_hottest_mc >= 1000 && p94_hottest_mc <= (int)P1594_CHG_COOL_SOC_MC);
}
#endif
