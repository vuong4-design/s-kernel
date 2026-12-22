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

    /* Bug 2 fix: wake-bridge restore must preserve initial bit state (never blindly clear) */
    assert(p1605_restore_bit(0x00000008u, 0x00000000u, P1605_BIG3_BIT) == 0x00000000u);
    assert(p1605_restore_bit(0x00000018u, 0x00000000u, P1605_BIG3_BIT) == 0x00000010u);
    assert(p1605_restore_bit(0x00000008u, 0x00000008u, P1605_BIG3_BIT) == 0x00000008u);
    assert(p1605_restore_bit(0x00000018u, 0x00000008u, P1605_BIG3_BIT) == 0x00000018u);
    assert(p1605_restore_bit(0xffffffffu, 0xffffffffu, P1605_BIG3_BIT) == 0xffffffffu);
    assert(p1605_restore_bit(0xfffffff7u, 0xffffffffu, P1605_BIG3_BIT) == 0xffffffffu);
    assert(!p1605_reg_needs_write(0xffffffffu, p1605_restore_bit(0xffffffffu, 0xffffffffu, P1605_BIG3_BIT)));
    assert(!p1605_reg_needs_write(0xffffffffu, 0xffffffffu | P1605_BIG3_BIT));
    assert(p1605_reg_needs_write(0x00000000u, 0x00000000u | P1605_BIG3_BIT));
    assert(p1605_reg_needs_write(0x00000008u, p1605_restore_bit(0x00000008u, 0x00000000u, P1605_BIG3_BIT)));

    /* Bug 1 fix: supervisor MUST keep monitoring & enforcing timeout if want drops while in_c2==true */
    {
        uint32_t wt = 0u;
        bool arm = true;
        uint32_t a1 = p1605_supervisor_step(false, true, true, &wt, &arm);
        assert(!arm && wt == 1u);
        assert((a1 & (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI)) == (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI));
        assert((a1 & P1605_SUP_TIMEOUT) == 0u);

        /* Tick 2 with want==false triggers prompt wakeup SGI + sample */
        uint32_t a2 = p1605_supervisor_step(false, true, true, &wt, &arm);
        assert(!arm && wt == 2u);
        assert((a2 & (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI)) == (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI));

        /* Tick 3 sends SGI + sample */
        uint32_t a3 = p1605_supervisor_step(false, true, true, &wt, &arm);
        assert(!arm && wt == 3u);
        assert((a3 & (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI)) == (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI));

        /* Ticks 4 & 5 wait, Tick 6 enforces timeout even though want stayed false */
        assert(p1605_supervisor_step(false, true, true, &wt, &arm) == P1605_SUP_NOOP && wt == 4u && !arm);
        assert(p1605_supervisor_step(false, true, true, &wt, &arm) == P1605_SUP_NOOP && wt == 5u && !arm);
        uint32_t a6 = p1605_supervisor_step(false, true, true, &wt, &arm);
        assert(!arm && wt == 6u);
        assert((a6 & (P1605_SUP_SAMPLE | P1605_SUP_TIMEOUT)) == (P1605_SUP_SAMPLE | P1605_SUP_TIMEOUT));
    }

    /* Normal in_c2==true with want==true: arm stays false, samples at 1/3/6, timeout at 6 */
    {
        uint32_t wt = 0u;
        bool arm = true;
        assert((p1605_supervisor_step(true, true, true, &wt, &arm) & (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI)) == (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI));
        assert(!arm && wt == 1u);
        assert(p1605_supervisor_step(true, true, true, &wt, &arm) == P1605_SUP_NOOP && wt == 2u && !arm);
        assert((p1605_supervisor_step(true, true, true, &wt, &arm) & (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI)) == (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI));
        assert(!arm && wt == 3u);
        assert(p1605_supervisor_step(true, true, true, &wt, &arm) == P1605_SUP_NOOP && wt == 4u);
        assert(p1605_supervisor_step(true, true, true, &wt, &arm) == P1605_SUP_NOOP && wt == 5u);
        assert((p1605_supervisor_step(true, true, true, &wt, &arm) & (P1605_SUP_SAMPLE | P1605_SUP_TIMEOUT)) == (P1605_SUP_SAMPLE | P1605_SUP_TIMEOUT));
        assert(!arm && wt == 6u);
    }

    /* Not in C2: want==false resets wait_ticks and disarms; want==true arms and nudges at 2/5/8, disarms at 12 */
    {
        uint32_t wt = 5u;
        bool arm = true;
        assert(p1605_supervisor_step(false, true, false, &wt, &arm) == P1605_SUP_NOOP);
        assert(!arm && wt == 0u);

        for (uint32_t t = 1u; t <= 12u; t++) {
            uint32_t act = p1605_supervisor_step(true, true, false, &wt, &arm);
            assert(arm && wt == t);
            if (t == 2u || t == 5u || t == 8u)
                assert(act == P1605_SUP_SEND_SGI);
            else if (t == 12u)
                assert(act == P1605_SUP_DISARM_IDLE_LIMIT);
            else
                assert(act == P1605_SUP_NOOP);
        }
    }

    /* mmio_ready==false never arms or runs actions */
    {
        uint32_t wt = 0u;
        bool arm = true;
        assert(p1605_supervisor_step(true, false, true, &wt, &arm) == P1605_SUP_NOOP);
        assert(!arm && wt == 0u);
    }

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
    assert(P1605_PMU_BASE_PA == 0x14060000u && P1605_CPU_INFORM_BIG3_OFF == 0x087cu);
    assert(P1605_PMU_EVT_PAGE_PA == 0x14067000u && P1605_PMU_EVT_GRP2_OFF == 0x0f08u);
    assert(P1605_INTR_BID_PA == 0x14070000u && P1605_GRP2_ENABLE_OFF == 0x0200u);
    assert(P1605_GICD_PA == 0x10101000u && P1605_GICC_PA == 0x10102000u);
    assert(P1605_BIG3_BIT == (1u << 3));

    printf("PASS test_s9_p1605_psci3b2\n");
    return 0;
}
