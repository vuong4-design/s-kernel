#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "../../drivers/power/exynos/hakios.p1593_power.h"

int main(void) {
    /* 1. Isolated-frame filter (<= 50 ms moving rule) */
    assert(!p1593_frame_is_moving(0u));
    assert(p1593_frame_is_moving(16u));
    assert(p1593_frame_is_moving(50u));
    assert(!p1593_frame_is_moving(51u));
    assert(!p1593_frame_is_moving(1000u));

    /* 2. Foreground-aware BIG M3 soft-park & PosterExtension storm containment */
    struct p1592_idle_park_state pk = {false, 0u, 0u, 0u};
    for (unsigned i = 0; i < 2u; i++) {
        uint32_t c = p1593_idle_big_cores(&pk, true, 3500u, 0u, false, 0u,
            true, 8u, 2u, 15u, 10u, 4u);
        assert(c == 4u);
        assert(!pk.parked);
    }
    assert(p1593_idle_big_cores(&pk, true, 3500u, 0u, false, 0u,
        true, 8u, 2u, 15u, 10u, 4u) == 0u);
    assert(pk.parked && pk.parks == 1u);

    /* PosterBoard + 7 *PosterExtension background storm: raw lit=95, big_sum=280,
     * but foreground CPU load is <= 25% and user is not interacting -> stay parked! */
    assert(p1593_idle_big_cores(&pk, true, 12000u, 0u, false, 0u,
        true, 12u, 5u, 95u, 280u, 4u) == 0u);
    assert(pk.parked && pk.unparks == 0u);

    /* Storm frequency caps engage during parked non-interactive background burst */
    assert(p1593_bg_storm_big_cap_khz(true, true, false, 0u, true, 12u, 5u, 55000) == 858000u);
    assert(p1593_bg_storm_big_cap_khz(true, true, false, 0u, true, 12u, 5u, 61000) == 650000u);
    assert(p1593_bg_storm_lit_cap_khz(true, true, false, 0u, true, 12u, 5u, 90u, 58000) == 1248000u);
    assert(p1593_bg_storm_lit_cap_khz(true, true, false, 0u, true, 12u, 5u, 90u, 63000) == 1053000u);
    /* No storm cap if foreground is active or user touches */
    assert(p1593_bg_storm_lit_cap_khz(true, true, false, 0u, true, 30u, 5u, 90u, 63000) == 0u);
    assert(p1593_bg_storm_big_cap_khz(true, true, true, 0u, true, 5u, 5u, 63000) == 0u);

    /* Real foreground demand (>= 40%) unparks BIG M3 immediately */
    assert(p1593_idle_big_cores(&pk, true, 12000u, 0u, false, 0u,
        true, 45u, 10u, 50u, 20u, 4u) == 4u);
    assert(!pk.parked && pk.unparks == 1u);

    /* Re-park (3 quiet windows), then verify touch / moving frames unpark immediately */
    for (unsigned i = 0; i < 3u; i++) {
        (void)p1593_idle_big_cores(&pk, true, 4000u, 0u, false, 0u,
            true, 5u, 0u, 10u, 0u, 4u);
    }
    assert(pk.parked && pk.parks == 2u);
    assert(p1593_idle_big_cores(&pk, true, 20u, 0u, true, 1261000u,
        true, 5u, 0u, 10u, 0u, 4u) == 4u);
    assert(!pk.parked && pk.unparks == 2u);

    /* 3. Wi-Fi UI-off quiescent wait & awake idle poll backoff */
    unsigned w_empty = 0u;
    assert(p1593_wifi_backoff_ms(2u, true, true, false, true, &w_empty) == 64u);
    assert(w_empty == 0u);
    for (unsigned i = 1u; i <= 32u; i++) {
        unsigned iv = p1593_wifi_backoff_ms(2u, true, false, false, true, &w_empty);
        if (i < 8u) assert(iv == 2u);
        else if (i < 16u) assert(iv == 4u);
        else if (i < 32u) assert(iv == 8u);
        else assert(iv == 16u);
    }
    assert(p1593_wifi_backoff_ms(2u, true, false, false, false, &w_empty) == 2u);
    assert(w_empty == 0u);

    /* 4. Bluetooth UI-off hardware sleep & awake owner idle backoff */
    unsigned bt_empty = 0u;
    bool gate_hw = false;
    for (unsigned i = 1u; i <= 8u; i++) {
        unsigned w = p1593_bt_idle_wait_ms(true, false, false, &bt_empty, &gate_hw);
        if (i < 8u) { assert(w == 4u && !gate_hw); }
        else { assert(w == 200u && gate_hw); }
    }
    bt_empty = 0u;
    for (unsigned i = 1u; i <= 32u; i++) {
        unsigned w = p1593_bt_idle_wait_ms(true, true, false, &bt_empty, &gate_hw);
        assert(!gate_hw);
        if (i < 8u) assert(w == 1u);
        else if (i < 16u) assert(w == 4u);
        else if (i < 32u) assert(w == 8u);
        else assert(w == 16u);
    }

    /* 5. ABOX silent pause eligibility */
    assert(!p1593_abox_idle_eligible(true, false, true, true, true, 2u, 30000000u, 10000000u, 10000000u));
    assert(p1593_abox_idle_eligible(true, false, true, true, true, 1u, 5000000u, 1000000u, 3500000u));
    assert(!p1593_abox_idle_eligible(true, false, true, true, true, 0u, 15000000u, 10000000u, 10000000u));
    assert(p1593_abox_idle_eligible(true, false, true, true, true, 0u, 25000000u, 6000000u, 6000000u));
    assert(!p1593_abox_idle_eligible(true, false, true, false, true, 1u, 30000000u, 10000000u, 10000000u));

    /* 6. SSP_MAG full BCM4775 GNSS fence (16u | 32u) + p152_ready + 128-step dwell */
    assert(!p1593_mag_gnss_busy(0u));
    assert(p1593_mag_gnss_busy(16u));
    assert(p1593_mag_gnss_busy(32u));
    assert(p1593_mag_gnss_busy(16u | 32u));
    assert(p1592_mag_idle_eligible(true, false, true, true, p1593_mag_gnss_busy(0u), false, false));
    assert(!p1592_mag_idle_eligible(true, false, true, true, p1593_mag_gnss_busy(16u), false, false));
    assert(!p1592_mag_idle_eligible(true, false, true, true, p1593_mag_gnss_busy(32u), false, false));
    unsigned mag_streak = 0u;
    assert(!p1593_mag_dwell_ready(true, false, false, &mag_streak));
    for (unsigned i = 1u; i <= 128u; i++) {
        bool ok = p1593_mag_dwell_ready(true, true, false, &mag_streak);
        if (i < 128u) assert(!ok);
        else assert(ok);
    }
    assert(p1593_mag_dwell_ready(true, true, true, &mag_streak));
    assert(!p1593_mag_dwell_ready(false, true, true, &mag_streak));
    assert(mag_streak == 0u);

    printf("PASS S9 P1593 idle hardware power gate and daemon storm clamp C11 tests\n");
    return 0;
}
