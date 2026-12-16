#include <assert.h>
#include <stdio.h>
#include "../../drivers/power/exynos/hakios.p1596_mif676.h"

int main(void) {
    assert(p1596_mif_opp_allowed(1794000u));
    assert(p1596_mif_opp_allowed(1539000u));
    assert(p1596_mif_opp_allowed(1352000u));
    assert(p1596_mif_opp_allowed(1014000u));
    assert(p1596_mif_opp_allowed(845000u));
    assert(p1596_mif_opp_allowed(676000u));
    assert(!p1596_mif_opp_allowed(546000u));
    assert(!p1596_mif_opp_allowed(421000u));
    assert(!p1596_mif_opp_allowed(2093000u));

    uint32_t cur = P1596_MIF_AWAKE_KHZ;
    uint32_t expected_down[5] = { 1539000u, 1352000u, 1014000u, 845000u, 676000u };
    for (int i = 0; i < 5; i++) {
        cur = p1596_mif_next_down(cur);
        assert(cur == expected_down[i]);
    }
    assert(p1596_mif_next_down(cur) == 0u);

    uint32_t expected_up[5] = { 845000u, 1014000u, 1352000u, 1539000u, 1794000u };
    for (int i = 0; i < 5; i++) {
        cur = p1596_mif_next_up(cur);
        assert(cur == expected_up[i]);
    }
    assert(p1596_mif_next_up(cur) == 0u);

    assert(!p1596_ufs_should_wake_bus(0u));
    assert(!p1596_ufs_should_wake_bus(4096u));
    assert(!p1596_ufs_should_wake_bus(65536u));
    assert(!p1596_ufs_should_wake_bus(262143u));
    assert(p1596_ufs_should_wake_bus(262144u));
    assert(p1596_ufs_should_wake_bus(1048576u));

    struct p1594_bus_state b = { 0 };
    assert(p1596_bus_eval(&b, true, false) == 0u);
    assert(b.quiet_windows == 1u);
    assert(p1596_bus_eval(&b, true, false) == 1u);
    b.scaled = true;
    assert(p1596_bus_eval(&b, true, false) == 0u);
    assert(p1596_bus_eval(&b, true, true) == 2u);
    assert(b.quiet_windows == 0u);
    b.scaled = false;

    assert(p1596_bg_storm_lit_cap_khz(true, true, false, 0u, 90u, 341000u, 61000) == 598000u);
    assert(p1596_bg_storm_lit_cap_khz(true, true, false, 0u, 40u, 341000u, 55000) == 598000u);
    assert(p1596_bg_storm_lit_cap_khz(true, true, false, 0u, 40u, 341000u, 54000) == 715000u);
    assert(p1596_bg_storm_lit_cap_khz(true, true, false, 0u, 20u, 341000u, 61000) == 0u);
    assert(p1596_bg_storm_lit_cap_khz(true, true, true, 0u, 100u, 341000u, 65000) == 0u);
    assert(p1596_bg_storm_lit_cap_khz(true, true, false, 1u, 100u, 341000u, 65000) == 0u);
    assert(p1596_bg_storm_lit_cap_khz(true, true, false, 0u, 60u, 180000u, 58000) == 715000u);
    assert(p1596_bg_storm_lit_cap_khz(true, true, false, 0u, 60u, 180000u, 54000) == 832000u);

    puts("PASS test_s9_p1596_mif676");
    return 0;
}
