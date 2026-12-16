#ifndef HAKIOS_P1592_THERMAL_H
#define HAKIOS_P1592_THERMAL_H
#include <stdbool.h>
#include <stdint.h>
/* P1592 / Rev15.2.72 S9 static-idle thermal floor and early thermal ceiling:
 * 1. Early 4-step lower-only SoC thermal ceiling ladder (70/75/80/85 C with
 *    6 C hysteresis, 20 s minimum hold, 8 consecutive cool readings).
 * 2. Safe static-idle BIG M3 soft-parking via existing scheduler
 *    recommended-core mask (zero PSCI CPU_OFF), shifting background idle work
 *    onto the 4 LITTLE A55 cores with sub-ms unpark on touch, frame, or load.
 * 3. LITTLE A55 idle floor reduction from 1053 MHz to 598 MHz once native UFS
 *    is active and not blocking (retaining the 455 MHz ACPM EPERM guard).
 * 4. Screen-ON magnetometer (SSP_MAG) idle rate reduction to 200 ms when
 *    backboardd is the sole boot-rate reader, without altering p1555_mag_stats. */
enum {
    P1592_THERM_L1_MC = 70000,
    P1592_THERM_L2_MC = 75000,
    P1592_THERM_L3_MC = 80000,
    P1592_THERM_L4_MC = 85000,
    P1592_THERM_HYST_MC = 6000,
    P1592_THERM_MIN_HOLD = 20u,
    P1592_THERM_COOL_DWELL = 8u,
    P1592_LIT_IDLE_FLOOR_KHZ = 598000u,
    P1592_PARK_QUIET_MS = 3000u,
    P1592_PARK_QUIET_WINDOWS = 3u,
    P1592_PARK_LIT_MAX_LOAD = 45u,
    P1592_PARK_BIG_MAX_SUM = 45u,
    P1592_UNPARK_LIT_LOAD = 55u,
    P1592_UNPARK_BIG_SUM = 60u
};
struct p1592_therm_state {
    unsigned level;
    unsigned hold;
    unsigned cool;
    unsigned trips;
    unsigned releases;
};
static inline unsigned p1592_therm_trip_mc(unsigned level) {
    if (level == 1u) return P1592_THERM_L1_MC;
    if (level == 2u) return P1592_THERM_L2_MC;
    if (level == 3u) return P1592_THERM_L3_MC;
    if (level >= 4u) return P1592_THERM_L4_MC;
    return 0u;
}
static inline unsigned p1592_therm_step(struct p1592_therm_state *s, bool enabled, int32_t soc_mc) {
    if (!enabled) {
        s->level = 0u;
        s->hold = 0u;
        s->cool = 0u;
        return 0u;
    }
    if (soc_mc < 1000 || soc_mc > 125000)
        return s->level;
    unsigned want = 0u;
    if (soc_mc >= P1592_THERM_L4_MC) want = 4u;
    else if (soc_mc >= P1592_THERM_L3_MC) want = 3u;
    else if (soc_mc >= P1592_THERM_L2_MC) want = 2u;
    else if (soc_mc >= P1592_THERM_L1_MC) want = 1u;
    if (want > s->level) {
        s->level = want;
        s->hold = 0u;
        s->cool = 0u;
        s->trips++;
        return s->level;
    }
    if (s->level > 0u) {
        if (s->hold < 1000u) s->hold++;
        int32_t release_mc = (int32_t)p1592_therm_trip_mc(s->level) - P1592_THERM_HYST_MC;
        if (soc_mc <= release_mc) {
            if (s->cool < 1000u) s->cool++;
        } else {
            s->cool = 0u;
        }
        if (s->hold >= (unsigned)P1592_THERM_MIN_HOLD && s->cool >= (unsigned)P1592_THERM_COOL_DWELL) {
            s->level--;
            s->hold = 0u;
            s->cool = 0u;
            s->releases++;
        }
    }
    return s->level;
}
static inline uint32_t p1592_therm_big_cap_khz(unsigned level) {
    if (level == 1u) return 1261000u;
    if (level == 2u) return 1066000u;
    if (level == 3u) return 858000u;
    if (level >= 4u) return 650000u;
    return 0u;
}
static inline uint32_t p1592_therm_lit_cap_khz(unsigned level) {
    if (level == 2u) return 1456000u;
    if (level == 3u) return 1248000u;
    if (level >= 4u) return 1053000u;
    return 0u;
}
struct p1592_idle_park_state {
    bool parked;
    unsigned quiet_windows;
    unsigned parks;
    unsigned unparks;
};
static inline void p1592_idle_force_unpark(struct p1592_idle_park_state *s) {
    s->quiet_windows = 0u;
    if (s->parked) {
        s->parked = false;
        s->unparks++;
    }
}
static inline uint32_t p1592_idle_big_cores(struct p1592_idle_park_state *s,
        bool eligible, uint64_t quiet_ms, uint32_t fingers,
        bool touch_or_frame, uint32_t boost_floor,
        uint32_t lit_load, uint32_t big_sum, uint32_t all_big_cores) {
    if (!eligible || fingers != 0u || touch_or_frame || boost_floor != 0u) {
        p1592_idle_force_unpark(s);
        return all_big_cores;
    }
    if (s->parked) {
        if (quiet_ms < (uint64_t)P1592_PARK_QUIET_MS ||
            lit_load >= (uint32_t)P1592_UNPARK_LIT_LOAD ||
            big_sum >= (uint32_t)P1592_UNPARK_BIG_SUM) {
            p1592_idle_force_unpark(s);
            return all_big_cores;
        }
        return 0u;
    }
    if (quiet_ms >= (uint64_t)P1592_PARK_QUIET_MS &&
        lit_load <= (uint32_t)P1592_PARK_LIT_MAX_LOAD &&
        big_sum <= (uint32_t)P1592_PARK_BIG_MAX_SUM) {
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
static inline uint32_t p1592_little_idle_floor(uint32_t base_floor,
        bool enabled, bool start_done, bool ufs_safe,
        bool ufs_block, bool pilot_busy) {
    if (enabled && start_done && ufs_safe && !ufs_block && !pilot_busy &&
        base_floor > (uint32_t)P1592_LIT_IDLE_FLOOR_KHZ)
        return (uint32_t)P1592_LIT_IDLE_FLOOR_KHZ;
    return base_floor;
}
static inline bool p1592_mag_idle_eligible(bool enabled, bool fault,
        bool sole_backboard, bool boot_rate, bool gnss_busy,
        bool pending_cmd_or_rate, bool manual_request) {
    return enabled && !fault && sole_backboard && boot_rate &&
        !gnss_busy && !pending_cmd_or_rate && !manual_request;
}
#endif
