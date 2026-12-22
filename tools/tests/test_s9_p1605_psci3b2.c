#include <assert.h>
#include <stdio.h>
#include "../../drivers/power/exynos/hakios.p1605_psci3b2.h"

int main(void) {
    /* Only core C2 (0x00010000) is whitelisted; standby/cluster/system/CPU_OFF rejected */
    assert(p1605_c2_state_allowed(0x00010000u));
    assert(!p1605_c2_state_allowed(0x00000000u));
    assert(!p1605_c2_state_allowed(0x01000000u));
    assert(!p1605_c2_state_allowed(0x01010000u));
    assert(!p1605_c2_state_allowed(0x02010000u));
    assert(!p1605_c2_state_allowed(0x84000002u));

    /* Entry PA must be non-zero, page-aligned, and match LowResetVectorBase_pa */
    assert(p1605_entry_pa_valid(0x8834ca000ull, 0x8834ca000ull));
    assert(!p1605_entry_pa_valid(0ull, 0x8834ca000ull));
    assert(!p1605_entry_pa_valid(0x8834ca004ull, 0x8834ca004ull));
    assert(!p1605_entry_pa_valid(0x8834cb000ull, 0x8834ca000ull));

    /* Admission strictly targets BIG3 (0x103), cpu_id != 0, mmio_ready, reset_match, bounded 3 trials */
    assert(p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Disarm / done / !mmio_ready / irq_pending */
    assert(!p1605_big3_c2_admit(false, 6u, 0x103u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, true, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, false, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, true, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Bounded 3 trials & halt on SMC error */
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 3u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 1u, 1u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Never core 0, never LITTLE 0x000..0x003, never BIG0..2 */
    assert(!p1605_big3_c2_admit(true, 0u, 0x103u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 3u, 0x100u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 4u, 0x101u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 5u, 0x102u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 1u, 0x000u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Entry / reset_handler mismatch rejected */
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834ce000ull, 0x8834cd000ull));

    /* Exact Exynos 9810 register constants */
    assert(P1605_PMU_EVT_PAGE_PA == 0x14067000u && P1605_PMU_EVT_GRP2_OFF == 0x0f08u);
    assert(P1605_INTR_BID_PA == 0x14070000u && P1605_GRP2_ENABLE_OFF == 0x0200u);
    assert(P1605_GICD_PA == 0x10101000u && P1605_GICC_PA == 0x10102000u);
    assert(P1605_BIG3_BIT == (1u << 3));

    printf("PASS test_s9_p1605_psci3b2\n");
    return 0;
}
