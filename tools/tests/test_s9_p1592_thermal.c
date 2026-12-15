#include <assert.h>
#include <stdio.h>
#include "../../drivers/power/exynos/hakios.p1592_thermal.h"
#include "../../drivers/power/max77705/hakios.p1591_charger.h"

static void test_thermal_ladder(void) {
    struct p1592_therm_state s = {0};
    assert(p1592_therm_step(&s, true, 65000) == 0u);
    assert(p1592_therm_big_cap_khz(0u) == 0u && p1592_therm_lit_cap_khz(0u) == 0u);

    /* Trip L1 at 70 C */
    assert(p1592_therm_step(&s, true, 70000) == 1u);
    assert(p1592_therm_big_cap_khz(1u) == 1261000u && p1592_therm_lit_cap_khz(1u) == 0u);
    assert(s.trips == 1u);

    /* Invalid temp must fail-safe (keep level 1) */
    assert(p1592_therm_step(&s, true, -273000) == 1u);

    /* Cool at 64 C: must hold at least 20 ticks before release */
    for (unsigned i = 0; i < 19u; i++)
        assert(p1592_therm_step(&s, true, 64000) == 1u);
    assert(p1592_therm_step(&s, true, 64000) == 0u);
    assert(s.releases == 1u);

    /* Jump directly to L4 at 85 C */
    assert(p1592_therm_step(&s, true, 85000) == 4u);
    assert(p1592_therm_big_cap_khz(4u) == 650000u && p1592_therm_lit_cap_khz(4u) == 1053000u);

    /* 79.1 C is above 79 C release -> never steps down even after 30 ticks */
    for (unsigned i = 0; i < 30u; i++)
        assert(p1592_therm_step(&s, true, 79100) == 4u);
    /* 79.0 C for 7 ticks not enough (dwell=8), 8th steps down to L3 */
    for (unsigned i = 0; i < 7u; i++)
        assert(p1592_therm_step(&s, true, 79000) == 4u);
    assert(p1592_therm_step(&s, true, 79000) == 3u);
    assert(p1592_therm_big_cap_khz(3u) == 858000u && p1592_therm_lit_cap_khz(3u) == 1248000u);

    /* L2 caps check */
    assert(p1592_therm_big_cap_khz(2u) == 1066000u && p1592_therm_lit_cap_khz(2u) == 1456000u);

    /* Disabled resets cleanly */
    assert(p1592_therm_step(&s, false, 90000) == 0u);
}

static void test_idle_park(void) {
    struct p1592_idle_park_state p = {0};
    /* Not quiet enough (< 3000 ms) */
    assert(p1592_idle_big_cores(&p, true, 2999u, 0u, false, 0u, 10u, 20u, 4u) == 4u);
    /* 3 quiet windows -> park to 0 */
    assert(p1592_idle_big_cores(&p, true, 3000u, 0u, false, 0u, 10u, 35u, 4u) == 4u);
    assert(p1592_idle_big_cores(&p, true, 3040u, 0u, false, 0u, 12u, 30u, 4u) == 4u);
    assert(p1592_idle_big_cores(&p, true, 3080u, 0u, false, 0u, 15u, 25u, 4u) == 0u);
    assert(p.parked && p.parks == 1u);

    /* Remains parked at moderate background load (< 55 / < 60) */
    assert(p1592_idle_big_cores(&p, true, 4000u, 0u, false, 0u, 54u, 59u, 4u) == 0u);

    /* Unparks immediately on LITTLE load >= 55 */
    assert(p1592_idle_big_cores(&p, true, 4040u, 0u, false, 0u, 55u, 20u, 4u) == 4u);
    assert(!p.parked && p.unparks == 1u);

    /* Re-park then unpark on finger touch via boost force_unpark */
    for (unsigned i = 0; i < 3u; i++)
        (void)p1592_idle_big_cores(&p, true, 5000u + i * 40u, 0u, false, 0u, 10u, 10u, 4u);
    assert(p.parked && p.parks == 2u);
    p1592_idle_force_unpark(&p);
    assert(!p.parked && p.unparks == 2u);

    /* Never parks while touch/frame/boost or ineligible */
    for (unsigned i = 0; i < 5u; i++)
        assert(p1592_idle_big_cores(&p, true, 9000u, 1u, true, 1469000u, 5u, 5u, 4u) == 4u);
    assert(!p.parked);
}

static void test_little_floor_and_mag(void) {
    assert(p1592_little_idle_floor(1053000u, true, true, true, false, false) == 598000u);
    assert(p1592_little_idle_floor(1053000u, true, true, true, true, false) == 1053000u);
    assert(p1592_little_idle_floor(1053000u, true, true, false, false, false) == 1053000u);
    assert(p1592_little_idle_floor(1053000u, true, false, true, false, false) == 1053000u);
    assert(p1592_little_idle_floor(1053000u, true, true, true, false, true) == 1053000u);
    assert(p1592_little_idle_floor(1053000u, false, true, true, false, false) == 1053000u);
    assert(p1592_little_idle_floor(598000u, true, true, true, false, false) == 598000u);

    assert(p1592_mag_idle_eligible(true, false, true, true, false, false, false));
    assert(!p1592_mag_idle_eligible(true, true, true, true, false, false, false));
    assert(!p1592_mag_idle_eligible(true, false, false, true, false, false, false));
    assert(!p1592_mag_idle_eligible(true, false, true, false, false, false, false));
    assert(!p1592_mag_idle_eligible(true, false, true, true, true, false, false));
    assert(!p1592_mag_idle_eligible(true, false, true, true, false, true, false));
    assert(!p1592_mag_idle_eligible(true, false, true, true, false, false, true));
}

static void test_charger_hysteresis(void) {
    struct p1592_chg_hyst h = {0};
    /* Reject non-thermal rollback */
    assert(!p1592_chg_hyst_should_rearm(&h, 10000u, false, 60000, 3400, true, true));
    /* Start cooling timer at t=10000 */
    assert(!p1592_chg_hyst_should_rearm(&h, 10000u, true, 64000, 3700, true, true));
    /* Too early at t=24999 */
    assert(!p1592_chg_hyst_should_rearm(&h, 24999u, true, 64000, 3700, true, true));
    /* Warm blip resets timer */
    assert(!p1592_chg_hyst_should_rearm(&h, 25000u, true, 64100, 3700, true, true));
    assert(h.cool_since_ms == 0u);
    /* Restart at t=30000; battery > 37C blocks */
    assert(!p1592_chg_hyst_should_rearm(&h, 30000u, true, 60000, 3701, true, true));
    /* AICL sag blocks */
    assert(!p1592_chg_hyst_should_rearm(&h, 31000u, true, 60000, 3500, false, true));
    /* Sustained 15 s cool + healthy AICL rearms */
    assert(!p1592_chg_hyst_should_rearm(&h, 40000u, true, 62000, 3500, true, true));
    assert(!p1592_chg_hyst_should_rearm(&h, 54999u, true, 62000, 3500, true, true));
    assert(p1592_chg_hyst_should_rearm(&h, 55000u, true, 62000, 3500, true, true));
    assert(h.rearms == 1u);
    /* Cap at 16 rearms per boot */
    h.rearms = P1592_CHG_REARM_MAX;
    assert(!p1592_chg_hyst_should_rearm(&h, 80000u, true, 50000, 3000, true, true));
    assert(!p1592_chg_hyst_should_rearm(&h, 100000u, true, 50000, 3000, true, true));
}

int main(void) {
    test_thermal_ladder();
    test_idle_park();
    test_little_floor_and_mag();
    test_charger_hysteresis();
    printf("PASS test_s9_p1592_thermal\n");
    return 0;
}
