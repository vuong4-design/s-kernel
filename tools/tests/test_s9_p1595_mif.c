#include <assert.h>
#include <stdio.h>
#include "../../drivers/power/exynos/hakios.p1595_mif.h"

int main(void) {
    /* 1. PosterBoard/runningboardd high-FG burst (92-99% fg, priority 31-37)
     * must NOT unpark BIG M3 or lift storm caps when untouched & static. */
    struct p1592_idle_park_state pk = {false, 0u, 0u, 0u};
    struct p1594_fg_tracker fg = {false, 0u, 0u, 0u, 0u, 0u};
    uint32_t fl = 0u, fb = 0u;
    uint64_t locks = 0u;
    bool ok = false;

    for (unsigned i = 0u; i < 3u; i++) {
        ok = p1594_fg_update(&fg, true, 6u, 0u, &fl, &fb);
        (void)p1595_idle_big_cores(&pk, &fg, ok, fl, fb, true, 4000u, 0u, false, 0u, 15u, 0u, 4u, &locks);
    }
    assert(pk.parked && pk.parks == 1u && pk.unparks == 0u);

    /* Simulate PosterBoard[111] + runningboardd[7] burst at 325 s: fg=92/99%, lit_load=100% */
    for (unsigned i = 0u; i < 20u; i++) {
        ok = p1594_fg_update(&fg, true, 92u, 99u, &fl, &fb);
        assert(ok);
        assert(p1595_idle_big_cores(&pk, &fg, ok, fl, fb, true, 15000u, 0u, false, 0u, 100u, 0u, 4u, &locks) == 0u);
    }
    assert(pk.parked && pk.unparks == 0u && fg.high_fg_streak >= 3u && locks == 20u);

    /* Storm caps remain active despite high_fg_streak >= 3 while untouched */
    assert(p1595_bg_storm_big_cap_khz(true, true, false, 0u) == 598000u);
    assert(p1595_bg_storm_lit_cap_khz(true, true, false, 0u, 100u, 339000u, 55000) == 832000u);
    assert(p1595_bg_storm_lit_cap_khz(true, true, false, 0u, 100u, 339000u, 60000) == 715000u);
    assert(p1595_bg_storm_lit_cap_khz(true, true, false, 0u, 100u, 339000u, 62500) == 598000u);
    assert(p1595_bg_storm_lit_cap_khz(true, true, false, 0u, 30u, 339000u, 60000) == 0u);
    assert(p1595_bg_storm_lit_cap_khz(true, true, false, 0u, 40u, 180000u, 60000) == 0u);
    assert(p1595_bg_storm_lit_cap_khz(true, true, false, 0u, 60u, 180000u, 60000) == 715000u);

    /* Instant 0 ms unpark and cap release on real touch or interactive frame */
    assert(p1595_bg_storm_big_cap_khz(true, true, true, 0u) == 0u);
    assert(p1595_bg_storm_big_cap_khz(true, true, false, 1u) == 0u);
    assert(p1595_bg_storm_lit_cap_khz(true, true, true, 0u, 100u, 339000u, 63000) == 0u);
    assert(p1595_idle_big_cores(&pk, &fg, ok, fl, fb, true, 10u, 1u, true, 1469000u, 50u, 10u, 4u, &locks) == 4u);
    assert(!pk.parked && pk.unparks == 1u);

    /* 2. Conservative MIF OPP whitelist and step sequences */
    assert(p1595_mif_opp_allowed(1794000u));
    assert(p1595_mif_opp_allowed(1539000u));
    assert(p1595_mif_opp_allowed(1352000u));
    assert(p1595_mif_opp_allowed(1014000u));
    assert(!p1595_mif_opp_allowed(2094000u));
    assert(!p1595_mif_opp_allowed(2002000u));
    assert(!p1595_mif_opp_allowed(845000u));
    assert(!p1595_mif_opp_allowed(421000u));

    assert(p1595_mif_next_down(1794000u) == 1539000u);
    assert(p1595_mif_next_down(1539000u) == 1352000u);
    assert(p1595_mif_next_down(1352000u) == 1014000u);
    assert(p1595_mif_next_down(1014000u) == 0u);

    assert(p1595_mif_next_up(1014000u) == 1352000u);
    assert(p1595_mif_next_up(1352000u) == 1539000u);
    assert(p1595_mif_next_up(1539000u) == 1794000u);
    assert(p1595_mif_next_up(1794000u) == 0u);

    puts("test_s9_p1595_mif PASS");
    return 0;
}
