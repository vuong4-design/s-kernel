#include <assert.h>
#include <stdio.h>
#include "../../drivers/power/exynos/hakios.p1594_bus.h"

int main(void) {
    /* 1. Sticky foreground tracker prevents p1567 context-switch unpark flicker */
    struct p1592_idle_park_state pk = {false, 0u, 0u, 0u};
    struct p1594_fg_tracker fg = {false, 0u, 0u, 0u, 0u, 0u};
    uint32_t fl = 0u, fb = 0u;
    bool ok = false;

    for (unsigned i = 0u; i < 2u; i++) {
        ok = p1594_fg_update(&fg, true, 6u, 0u, &fl, &fb);
        assert(ok && fl == 6u && fb == 0u);
        assert(p1594_idle_big_cores(&pk, &fg, ok, fl, fb, true, 3500u, 0u, false, 0u, 25u, 2u, 4u) == 4u);
    }
    ok = p1594_fg_update(&fg, true, 6u, 0u, &fl, &fb);
    assert(p1594_idle_big_cores(&pk, &fg, ok, fl, fb, true, 3500u, 0u, false, 0u, 25u, 2u, 4u) == 0u);
    assert(pk.parked && pk.parks == 1u && pk.unparks == 0u);

    /* Simulate PosterBoard + 7 *PosterExtension burst (lit_load = 100%, raw fg_valid = false) */
    for (unsigned i = 0u; i < 25u; i++) {
        ok = p1594_fg_update(&fg, false, 100u, 100u, &fl, &fb);
        assert(ok && fl == 6u && fb == 0u);
        assert(p1594_idle_big_cores(&pk, &fg, ok, fl, fb, true, 12000u, 0u, false, 0u, 100u, 95u, 4u) == 0u);
    }
    assert(pk.parked && pk.unparks == 0u && fg.sticky_saves == 25u);

    /* Even if sticky window expires (50+ invalid windows), non-interactive storm stays parked */
    for (unsigned i = 0u; i < 30u; i++) {
        ok = p1594_fg_update(&fg, false, 100u, 100u, &fl, &fb);
        assert(p1594_idle_big_cores(&pk, &fg, ok, fl, fb, true, 15000u, 0u, false, 0u, 100u, 95u, 4u) == 0u);
    }
    assert(!ok && pk.parked && pk.unparks == 0u);

    /* Instant unpark on real finger touch or moving frames */
    assert(p1594_idle_big_cores(&pk, &fg, ok, fl, fb, true, 10u, 1u, true, 1469000u, 40u, 20u, 4u) == 4u);
    assert(!pk.parked && pk.unparks == 1u);

    /* Re-park, then verify 3 consecutive validated high-FG windows unpark cleanly */
    for (unsigned i = 0u; i < 3u; i++) {
        ok = p1594_fg_update(&fg, true, 5u, 0u, &fl, &fb);
        (void)p1594_idle_big_cores(&pk, &fg, ok, fl, fb, true, 4000u, 0u, false, 0u, 20u, 0u, 4u);
    }
    assert(pk.parked);
    for (unsigned i = 0u; i < 2u; i++) {
        ok = p1594_fg_update(&fg, true, 65u, 0u, &fl, &fb);
        assert(p1594_idle_big_cores(&pk, &fg, ok, fl, fb, true, 5000u, 0u, false, 0u, 70u, 10u, 4u) == 0u);
    }
    ok = p1594_fg_update(&fg, true, 65u, 0u, &fl, &fb);
    assert(p1594_idle_big_cores(&pk, &fg, ok, fl, fb, true, 5000u, 0u, false, 0u, 70u, 10u, 4u) == 4u);
    assert(!pk.parked);

    /* 2. BIG 598 MHz idle floor & 300-470s PosterBoard storm ceiling */
    assert(p1594_big_idle_floor_khz(650000u, true, true, false, 0u) == 598000u);
    assert(p1594_big_idle_floor_khz(650000u, true, false, false, 0u) == 650000u);
    assert(p1594_big_idle_floor_khz(650000u, true, true, true, 0u) == 650000u);
    assert(p1594_big_idle_floor_khz(741000u, true, true, false, 0u) == 741000u);

    assert(p1594_bg_storm_big_cap_khz(true, true, false, 0u, 0u) == 598000u);
    assert(p1594_bg_storm_big_cap_khz(true, true, true, 0u, 0u) == 0u);
    assert(p1594_bg_storm_big_cap_khz(true, true, false, 0u, 3u) == 0u);

    assert(p1594_bg_storm_lit_cap_khz(true, true, false, 0u, 0u, 55u, 340000u, 58000) == 832000u);
    assert(p1594_bg_storm_lit_cap_khz(true, true, false, 0u, 0u, 95u, 340000u, 62000) == 715000u);
    assert(p1594_bg_storm_lit_cap_khz(true, true, false, 0u, 0u, 25u, 340000u, 62000) == 0u);
    assert(p1594_bg_storm_lit_cap_khz(true, true, true, 0u, 0u, 95u, 340000u, 62000) == 0u);

    /* 3. Synchronized static-screen ACPM bus DVFS state machine */
    struct p1594_bus_state bs = {false, false, 0u, 0u, 0u, 534000u, 400000u, 336000u};
    assert(!p1594_bus_raw_eligible(true, true, true, false, 0u, false, 4000u, 500u, true, true, false));
    assert(!p1594_bus_raw_eligible(true, true, true, false, 0u, false, 4000u, 1500u, false, true, false));
    assert(!p1594_bus_raw_eligible(true, true, true, false, 0u, false, 4000u, 1500u, true, true, true));
    assert(p1594_bus_raw_eligible(true, true, true, false, 0u, false, 4000u, 1500u, true, true, false));

    for (unsigned i = 0u; i < 3u; i++)
        assert(p1594_bus_eval(&bs, true, false) == 0u);
    assert(p1594_bus_eval(&bs, true, false) == 1u);
    bs.scaled = true;
    assert(p1594_bus_eval(&bs, true, false) == 0u);
    assert(p1594_bus_eval(&bs, true, true) == 2u);
    bs.scaled = false;
    assert(p1594_bus_eval(&bs, false, false) == 0u);

    /* 4. Near-full warm MAX77705 buck thermal relief & hysteresis rearm */
    assert(p1594_chg_nearfull_warm(true, true, 10004u, 4334000u, 61000, 3700));
    assert(p1594_chg_nearfull_warm(true, true, 9950u, 4320000u, 55000, 3800));
    assert(!p1594_chg_nearfull_warm(true, true, 9500u, 4250000u, 62000, 3700));
    assert(!p1594_chg_nearfull_warm(true, true, 10000u, 4330000u, 52000, 3650));

    assert(!p1594_chg_rearm_eligible(true, 10000u, 59000));
    assert(p1594_chg_rearm_eligible(true, 10000u, 53000));
    assert(p1594_chg_rearm_eligible(true, 9600u, 60000));

    puts("PASS S9 P1594 static-screen bus DVFS, MFC gate and storm containment C11 tests");
    return 0;
}
