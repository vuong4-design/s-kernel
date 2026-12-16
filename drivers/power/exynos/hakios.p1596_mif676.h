#ifndef HAKIOS_P1596_MIF676_H
#define HAKIOS_P1596_MIF676_H
#include <stdbool.h>
#include <stdint.h>
#include "hakios.p1595_mif.h"

/* P1596 / Rev15.2.76 Galaxy S9 Static-Screen MIF 676 MHz DVFS, High Residency
 * (>75% by decoupling routine small UFS background flushes), 598 MHz LITTLE
 * Storm Cap (>= 55 C), and P127545-Compliant MFC Idle QCH Gate:
 * 1. Deeper verified static-screen MIF DVFS target (676 MHz / 581.25 mV):
 *    P1595 proved FVP channel-1 DATA_INIT + SET_CONST and 37/37 clean MIF
 *    1794 <-> 1014 MHz transitions with zero faults on real Exynos 9810 silicon.
 *    P1596 extends the verified ladder down two FVMAP/ECT-checked steps to
 *    676 MHz (1794 -> 1539 -> 1352 -> 1014 -> 845 -> 676 MHz, 737.5 -> 581.25 mV,
 *    10.8 GB/s > 15x panel scanout + UFS background I/O), strictly preserving
 *    ECT MINLOCK ordering (MIF down while INT >= 400 MHz; INT -> 534 MHz before
 *    MIF rises).
 * 2. Restore >75% MIF/Bus static residency:
 *    Decouple routine small background UFS I/O (< 256 KiB, e.g. 5 s var-flush)
 *    from waking MIF/INT/DISP, while keeping synchronous wakes on >= 256 KiB
 *    UFS transfers, DECON psr_wake, Mali G3D, MFC open, and touch, and halve
 *    re-entry quiet windows (4 -> 2).
 * 3. Eliminate +2.034 C/s LITTLE RAPID_RISE at boot ~341 s:
 *    In the 295-475 s non-interactive PosterBoard window (parked, fingers == 0,
 *    !interactive), clamp LITTLE A55 to 598 MHz (637.5 mV) whenever SoC >= 55 C
 *    (down from 62 C in P1595) while maintaining BIG M3 storm park lock.
 * 4. Unlock idle MFC leaf QCH gate (mfc_gates > 0):
 *    Replace the rigid 32-bit (P545_MFC_DBG != 4u) check that tripped
 *    mfc_skip = 32 with P127545's proven 2-read stability check on
 *    P545_MFC_QCH and P545_MFC_DBG, while exposing raw mfc_dbg telemetry. */
enum {
    P1596_MIF_AWAKE_KHZ = 1794000u,
    P1596_MIF_STEP1_KHZ = 1539000u,
    P1596_MIF_STEP2_KHZ = 1352000u,
    P1596_MIF_STEP3_KHZ = 1014000u,
    P1596_MIF_STEP4_KHZ = 845000u,
    P1596_MIF_IDLE_KHZ = 676000u,
    P1596_BUS_QUIET_WINDOWS = 2u,
    P1596_UFS_WAKE_MIN_BYTES = 262144u,
    P1596_STORM_VHOT_SOC_MC = 55000,
    P1596_STORM_LIT_VHOT_CAP_KHZ = 598000u
};

static inline bool p1596_mif_opp_allowed(uint32_t khz) {
    return khz == (uint32_t)P1596_MIF_AWAKE_KHZ ||
           khz == (uint32_t)P1596_MIF_STEP1_KHZ ||
           khz == (uint32_t)P1596_MIF_STEP2_KHZ ||
           khz == (uint32_t)P1596_MIF_STEP3_KHZ ||
           khz == (uint32_t)P1596_MIF_STEP4_KHZ ||
           khz == (uint32_t)P1596_MIF_IDLE_KHZ;
}

static inline uint32_t p1596_mif_next_down(uint32_t cur_khz) {
    if (cur_khz == (uint32_t)P1596_MIF_AWAKE_KHZ) return (uint32_t)P1596_MIF_STEP1_KHZ;
    if (cur_khz == (uint32_t)P1596_MIF_STEP1_KHZ) return (uint32_t)P1596_MIF_STEP2_KHZ;
    if (cur_khz == (uint32_t)P1596_MIF_STEP2_KHZ) return (uint32_t)P1596_MIF_STEP3_KHZ;
    if (cur_khz == (uint32_t)P1596_MIF_STEP3_KHZ) return (uint32_t)P1596_MIF_STEP4_KHZ;
    if (cur_khz == (uint32_t)P1596_MIF_STEP4_KHZ) return (uint32_t)P1596_MIF_IDLE_KHZ;
    return 0u;
}

static inline uint32_t p1596_mif_next_up(uint32_t cur_khz) {
    if (cur_khz == (uint32_t)P1596_MIF_IDLE_KHZ)  return (uint32_t)P1596_MIF_STEP4_KHZ;
    if (cur_khz == (uint32_t)P1596_MIF_STEP4_KHZ) return (uint32_t)P1596_MIF_STEP3_KHZ;
    if (cur_khz == (uint32_t)P1596_MIF_STEP3_KHZ) return (uint32_t)P1596_MIF_STEP2_KHZ;
    if (cur_khz == (uint32_t)P1596_MIF_STEP2_KHZ) return (uint32_t)P1596_MIF_STEP1_KHZ;
    if (cur_khz == (uint32_t)P1596_MIF_STEP1_KHZ) return (uint32_t)P1596_MIF_AWAKE_KHZ;
    return 0u;
}

static inline bool p1596_ufs_should_wake_bus(uint64_t bytes) {
    return bytes >= (uint64_t)P1596_UFS_WAKE_MIN_BYTES;
}

/* Returns: 0 = no action, 1 = enter low bus/MIF OPPs, 2 = restore awake OPPs. */
static inline unsigned p1596_bus_eval(struct p1594_bus_state *b,
        bool raw_eligible, bool force_wake) {
    if (force_wake || !raw_eligible) {
        b->quiet_windows = 0u;
        return b->scaled ? 2u : 0u;
    }
    if (b->scaled)
        return 0u;
    if (++b->quiet_windows >= (unsigned)P1596_BUS_QUIET_WINDOWS)
        return 1u;
    return 0u;
}

static inline uint32_t p1596_bg_storm_lit_cap_khz(bool enabled, bool parked,
        bool interactive_now, uint32_t fingers,
        uint32_t lit_load, uint64_t uptime_ms, int32_t soc_mc) {
    if (!enabled || !parked || interactive_now || fingers != 0u)
        return 0u;
    bool in_poster_window =
        uptime_ms >= (uint64_t)P1594_STORM_WINDOW_START_MS &&
        uptime_ms <= (uint64_t)P1594_STORM_WINDOW_END_MS;
    if (in_poster_window) {
        if (lit_load < (uint32_t)P1595_STORM_WINDOW_LIT_LOAD)
            return 0u;
        return soc_mc >= (int32_t)P1596_STORM_VHOT_SOC_MC
            ? (uint32_t)P1596_STORM_LIT_VHOT_CAP_KHZ
            : (uint32_t)P1595_STORM_LIT_WARM_CAP_KHZ;
    }
    return p1595_bg_storm_lit_cap_khz(enabled, parked, interactive_now, fingers,
        lit_load, uptime_ms, soc_mc);
}
#endif
