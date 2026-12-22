#include <assert.h>
#include <stdio.h>
#include "../../drivers/power/exynos/hakios.p1604_psci3b1.h"

int main(void) {
    /* GICv2 (Exynos 9810 GIC-400) vs GICv3 sysreg detection */
    assert(!p1604_has_gic_sysreg(0x0000000000112222ull));
    assert(p1604_has_gic_sysreg(0x0000000001112222ull));
    assert(P1604_PROBE_A_LIMIT == 3u && P1604_PROBE_B_LIMIT == 1u);

    /* Strict StateType == 0 standby-only whitelist */
    assert(p1604_standby_state_allowed(0x00000000u));
    assert(p1604_standby_state_allowed(0x01000000u));
    /* Powerdown (bit 16 set) and arbitrary IDs must ALWAYS be rejected */
    assert(!p1604_standby_state_allowed(0x00010000u));
    assert(!p1604_standby_state_allowed(0x01010000u));
    assert(!p1604_standby_state_allowed(0x00010001u));
    assert(!p1604_standby_state_allowed(0x02000000u));
    assert(!p1604_standby_state_allowed(0x84000002u));
    assert(!p1604_standby_state_allowed(0xc4000001u));

    /* Admission strictly targets BIG3 (0x103), cpu_id != 0, deadline >= 5ms */
    assert(p1604_big3_standby_admit(true, 6u, 0x103u, false, false, 1000ull, 130000ull, 120000ull));
    /* Disarm / done / IRQ pending */
    assert(!p1604_big3_standby_admit(false, 6u, 0x103u, false, false, 1000ull, 130000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 6u, 0x103u, true, false, 1000ull, 130000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 6u, 0x103u, false, true, 1000ull, 130000ull, 120000ull));
    /* Never core 0, never LITTLE 0x000..0x003, never BIG0..2 */
    assert(!p1604_big3_standby_admit(true, 0u, 0x103u, false, false, 1000ull, 130000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 8u, 0x103u, false, false, 1000ull, 130000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 1u, 0x000u, false, false, 1000ull, 130000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 2u, 0x001u, false, false, 1000ull, 130000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 3u, 0x100u, false, false, 1000ull, 130000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 4u, 0x101u, false, false, 1000ull, 130000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 5u, 0x102u, false, false, 1000ull, 130000ull, 120000ull));
    /* Deadline must be at least min_ticks in the future */
    assert(!p1604_big3_standby_admit(true, 6u, 0x103u, false, false, 1000ull, 1000ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 6u, 0x103u, false, false, 1000ull, 120999ull, 120000ull));
    assert(!p1604_big3_standby_admit(true, 6u, 0x103u, false, false, 1000ull, 130000ull, 0ull));

    printf("PASS test_s9_p1604_psci3b1\n");
    return 0;
}
