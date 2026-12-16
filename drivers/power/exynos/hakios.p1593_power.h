#ifndef HAKIOS_P1593_POWER_H
#define HAKIOS_P1593_POWER_H
#include <stdbool.h>
#include <stdint.h>
#include "hakios.p1592_thermal.h"
/* P1593 / Rev15.2.73 Galaxy S9 idle hardware power gate and daemon storm clamp:
 * 1. Isolated-frame filter (<= 50 ms rule): isolated static redraws (clock/status
 *    ticks > 50 ms apart) never reset BIG M3 idle quiet time or unpark BIG M3.
 * 2. Background daemon storm clamp: while non-interactive and foreground CPU
 *    load is <= 25%, background bursts (PosterBoard / *PosterExtension, dasd)
 *    stay soft-parked off BIG M3 (recommended_cores = LITTLE A55 only) with
 *    bounded frequency caps on stray BIG/LITTLE background storms.
 * 3. Wi-Fi/PCIe UI-off hardware clock gate (ELBI_QCH_SEL + SYSMMU_FSYS1 auto QCH
 *    + 64 ms quiescent poller without BAR0 MMIO) and awake idle poll backoff + PM_FAST.
 * 4. Bluetooth UI-off / idle hardware sleep (BT_WAKE low + UART_BT auto QCH +
 *    200 ms event block; awake owner 1..16 ms backoff).
 * 5. ABOX silent stream pause (RDMA0 + UAIF1 stop + QCHANNEL/SYSPOWER release)
 *    across screen-ON and screen-OFF after sustained silence, instant wake on write.
 * 6. SSP_MAG 200 ms screen-ON idle rate fenced on full BCM4775 GNSS ownership
 *    (16u | 32u) + p152_ready + 128-step settle dwell to prevent gnssd
 *    RESET/PASSTHROUGH SPI collisions (MAG_RESTORE_OR_COMMAND_FAULT). */
enum {
    P1593_MOVING_GAP_MAX_MS = 50u,
    P1593_FG_IDLE_MAX_LOAD = 25u,
    P1593_FG_UNPARK_LOAD = 40u,
    P1593_FALLBACK_UNPARK_LIT = 65u,
    P1593_FALLBACK_UNPARK_BIG = 70u,
    P1593_MIXED_UNPARK_LIT = 75u,
    P1593_MIXED_UNPARK_BIG = 80u,
    P1593_BG_BIG_CAP_KHZ = 858000u,
    P1593_BG_BIG_HOT_CAP_KHZ = 650000u,
    P1593_BG_LIT_STORM_LOAD = 65u,
    P1593_BG_LIT_CAP_KHZ = 1248000u,
    P1593_BG_LIT_HOT_CAP_KHZ = 1053000u,
    P1593_WIFI_UI_OFF_WAIT_MS = 64u,
    P1593_WIFI_IDLE_MAX_MS = 16u,
    P1593_BT_OFF_WAIT_MS = 200u,
    P1593_BT_ON_IDLE_MAX_MS = 16u,
    P1593_ABOX_BOOT_SETTLE_US = 20000000u,
    P1593_ABOX_QUIET_SOUND_US = 3000000u,
    P1593_ABOX_QUIET_SINK_US = 5000000u,
    P1593_MAG_SETTLE_STEPS = 128u
};

static inline bool p1593_frame_is_moving(uint64_t gap_ms) {
    return gap_ms > 0u && gap_ms <= (uint64_t)P1593_MOVING_GAP_MAX_MS;
}

static inline uint32_t p1593_idle_big_cores(struct p1592_idle_park_state *s,
        bool eligible, uint64_t active_quiet_ms, uint32_t fingers,
        bool interactive_now, uint32_t boost_floor,
        bool fg_valid, uint32_t fg_lit_load, uint32_t fg_big_load,
        uint32_t lit_load, uint32_t big_sum, uint32_t all_big_cores) {
    if (!eligible || fingers != 0u || interactive_now || boost_floor != 0u) {
        p1592_idle_force_unpark(s);
        return all_big_cores;
    }
    if (s->parked) {
        bool demand_unpark = false;
        if (active_quiet_ms < (uint64_t)P1592_PARK_QUIET_MS) {
            demand_unpark = true;
        } else if (fg_valid) {
            if (fg_lit_load >= (uint32_t)P1593_FG_UNPARK_LOAD ||
                fg_big_load >= (uint32_t)P1593_FG_UNPARK_LOAD) {
                demand_unpark = true;
            } else if ((fg_lit_load > (uint32_t)P1593_FG_IDLE_MAX_LOAD ||
                        fg_big_load > (uint32_t)P1593_FG_IDLE_MAX_LOAD) &&
                       (lit_load >= (uint32_t)P1593_MIXED_UNPARK_LIT ||
                        big_sum >= (uint32_t)P1593_MIXED_UNPARK_BIG)) {
                demand_unpark = true;
            }
        } else if (lit_load >= (uint32_t)P1593_FALLBACK_UNPARK_LIT ||
                   big_sum >= (uint32_t)P1593_FALLBACK_UNPARK_BIG) {
            demand_unpark = true;
        }
        if (demand_unpark) {
            p1592_idle_force_unpark(s);
            return all_big_cores;
        }
        return 0u;
    }
    bool quiet_load = fg_valid
        ? (fg_lit_load <= (uint32_t)P1593_FG_IDLE_MAX_LOAD &&
           fg_big_load <= (uint32_t)P1593_FG_IDLE_MAX_LOAD)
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

static inline uint32_t p1593_bg_storm_big_cap_khz(bool enabled, bool parked,
        bool interactive_now, uint32_t fingers, bool fg_valid,
        uint32_t fg_lit_load, uint32_t fg_big_load, int32_t soc_mc) {
    if (!enabled || !parked || interactive_now || fingers != 0u || !fg_valid)
        return 0u;
    if (fg_lit_load > (uint32_t)P1593_FG_IDLE_MAX_LOAD ||
        fg_big_load > (uint32_t)P1593_FG_IDLE_MAX_LOAD)
        return 0u;
    return soc_mc >= 60000 ? (uint32_t)P1593_BG_BIG_HOT_CAP_KHZ
                           : (uint32_t)P1593_BG_BIG_CAP_KHZ;
}

static inline uint32_t p1593_bg_storm_lit_cap_khz(bool enabled, bool parked,
        bool interactive_now, uint32_t fingers, bool fg_valid,
        uint32_t fg_lit_load, uint32_t fg_big_load, uint32_t lit_load,
        int32_t soc_mc) {
    if (!enabled || !parked || interactive_now || fingers != 0u || !fg_valid)
        return 0u;
    if (fg_lit_load > 20u || fg_big_load > 20u ||
        lit_load < (uint32_t)P1593_BG_LIT_STORM_LOAD)
        return 0u;
    return soc_mc >= 62000 ? (uint32_t)P1593_BG_LIT_HOT_CAP_KHZ
                           : (uint32_t)P1593_BG_LIT_CAP_KHZ;
}

static inline unsigned p1593_wifi_backoff_ms(unsigned base_ms, bool enabled,
        bool ui_off, bool restore_or_fault, bool irq_none,
        unsigned *empty_streak) {
    if (restore_or_fault || base_ms != 2u || !enabled) {
        if (empty_streak) *empty_streak = 0u;
        return base_ms;
    }
    if (ui_off) {
        if (empty_streak) *empty_streak = 0u;
        return (unsigned)P1593_WIFI_UI_OFF_WAIT_MS;
    }
    if (!irq_none) {
        if (empty_streak) *empty_streak = 0u;
        return base_ms;
    }
    unsigned n = empty_streak ? ++(*empty_streak) : 1u;
    if (n >= 32u) return (unsigned)P1593_WIFI_IDLE_MAX_MS;
    if (n >= 16u) return 8u;
    if (n >= 8u) return 4u;
    return base_ms;
}

static inline unsigned p1593_bt_idle_wait_ms(bool enabled, bool owner,
        bool busy_or_scan, unsigned *empty_streak, bool *should_gate_hw) {
    if (should_gate_hw) *should_gate_hw = false;
    if (!enabled || busy_or_scan) {
        if (empty_streak) *empty_streak = 0u;
        return 1u;
    }
    unsigned n = empty_streak ? ++(*empty_streak) : 1u;
    if (!owner) {
        if (n >= 8u) {
            if (should_gate_hw) *should_gate_hw = true;
            return (unsigned)P1593_BT_OFF_WAIT_MS;
        }
        return 4u;
    }
    if (n >= 32u) return (unsigned)P1593_BT_ON_IDLE_MAX_MS;
    if (n >= 16u) return 8u;
    if (n >= 8u) return 4u;
    return 1u;
}

static inline bool p1593_abox_idle_eligible(bool enabled, bool other_owner,
        bool stream_ready, bool queue_empty, bool routes_off,
        unsigned hal_state, uint64_t boot_elapsed_us,
        uint64_t since_sink_us, uint64_t since_sound_us) {
    if (!enabled || other_owner || !stream_ready || !queue_empty || !routes_off)
        return false;
    if (hal_state == 1u)
        return since_sound_us > (uint64_t)P1593_ABOX_QUIET_SOUND_US;
    if (hal_state == 2u)
        return false;
    return boot_elapsed_us > (uint64_t)P1593_ABOX_BOOT_SETTLE_US &&
           since_sink_us > (uint64_t)P1593_ABOX_QUIET_SINK_US &&
           since_sound_us > (uint64_t)P1593_ABOX_QUIET_SINK_US;
}

static inline bool p1593_mag_gnss_busy(unsigned deny_mask) {
    /* Both bit 16u (/dev/hakios-gnss open by gnssd) and bit 32u (active/pending
     * GNSS hub write) must block SSP_CHANGE_DELAY: BCM4775 shares one SPI MCU
     * between SSP and GNSS, and gnssd runs multi-packet RESET/PASSTHROUGH ESW
     * loads across separate write() calls while holding /dev/hakios-gnss open. */
    return (deny_mask & (16u | 32u)) != 0u;
}

static inline bool p1593_mag_dwell_ready(bool raw_eligible, bool p152_ready,
        bool already_saved, unsigned *quiet_streak) {
    if (!raw_eligible || !p152_ready) {
        if (quiet_streak) *quiet_streak = 0u;
        return false;
    }
    if (already_saved)
        return true;
    unsigned n = quiet_streak ? ++(*quiet_streak) : 1u;
    return n >= (unsigned)P1593_MAG_SETTLE_STEPS;
}
#endif
