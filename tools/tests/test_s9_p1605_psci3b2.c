#include <assert.h>
#include <stdio.h>
#include "../../drivers/power/exynos/hakios.p1605_psci3b2.h"

static uint64_t
decode_tramp_target(const uint32_t insns[P1605_TRAMP_INSN_COUNT])
{
    uint64_t hw0 = (insns[14] >> 5) & 0xffffull;
    uint64_t hw1 = (insns[15] >> 5) & 0xffffull;
    uint64_t hw2 = (insns[16] >> 5) & 0xffffull;
    uint64_t hw3 = (insns[17] >> 5) & 0xffffull;
    return hw0 | (hw1 << 16) | (hw2 << 32) | (hw3 << 48);
}

int main(void) {
    /* Only core C2 (0x00010000) is whitelisted; standby/cluster/system/CPU_OFF rejected */
    assert(p1605_c2_state_allowed(0x00010000u));
    assert(!p1605_c2_state_allowed(0x00000000u));
    assert(!p1605_c2_state_allowed(0x01000000u));
    assert(!p1605_c2_state_allowed(0x01010000u));
    assert(!p1605_c2_state_allowed(0x02010000u));
    assert(!p1605_c2_state_allowed(0x84000002u));

    /* LowResetVectorBase PA validation */
    assert(p1605_entry_pa_valid(0x8834ca000ull, 0x8834ca000ull));
    assert(!p1605_entry_pa_valid(0ull, 0x8834ca000ull));
    assert(!p1605_entry_pa_valid(0x8834ca004ull, 0x8834ca004ull));
    assert(!p1605_entry_pa_valid(0x8834cb000ull, 0x8834ca000ull));

    /* Option A: <4 GB trampoline PA validation */
    assert(p1605_tramp_pa_valid(0x80200000ull));
    assert(p1605_tramp_pa_valid(P1605_TRAMP_FALLBACK_PA));
    assert(p1605_tramp_pa_valid(0xfffff000ull));
    assert(!p1605_tramp_pa_valid(0ull));
    assert(!p1605_tramp_pa_valid(0x14060000ull)); /* MMIO below DRAM rejected */
    assert(!p1605_tramp_pa_valid(0x7ffff000ull)); /* below DRAM rejected */
    assert(!p1605_tramp_pa_valid(0x100000000ull)); /* >= 4 GB rejected */
    assert(!p1605_tramp_pa_valid(0x8834ca000ull)); /* 36-bit > 4 GB rejected */
    assert(!p1605_tramp_pa_valid(0xd7fff004ull));  /* unaligned rejected */

    /* Option A: AArch64 trampoline code generation & exact instruction verification */
    {
        uint32_t insns[P1605_TRAMP_INSN_COUNT];
        assert(!p1605_build_trampoline(NULL, 0x8834ca000ull));
        assert(!p1605_build_trampoline(insns, 0ull));
        assert(!p1605_build_trampoline(insns, 0x8834ca004ull));
        assert(p1605_build_trampoline(insns, 0x8834ca000ull));
        assert(insns[0]  == 0x10000409u); /* adr x9, #0x80 */
        assert(insns[1]  == 0xf940052au); /* ldr x10, [x9, #8] */
        assert(insns[2]  == 0x9100054au); /* add x10, x10, #1 */
        assert(insns[3]  == 0xf900052au); /* str x10, [x9, #8] */
        assert(insns[4]  == 0xd538424au); /* mrs x10, CurrentEL */
        assert(insns[5]  == 0xf900092au); /* str x10, [x9, #16] */
        assert(insns[6]  == 0xd53800aau); /* mrs x10, MPIDR_EL1 */
        assert(insns[7]  == 0xf9000d2au); /* str x10, [x9, #24] */
        assert(insns[8]  == 0xd538100au); /* mrs x10, SCTLR_EL1 */
        assert(insns[9]  == 0xf900112au); /* str x10, [x9, #32] */
        assert(insns[10] == 0xf9001520u); /* str x0, [x9, #40] */
        assert(insns[11] == 0xd50b7e29u); /* dc civac, x9 */
        assert(insns[12] == 0xd5033f9fu); /* dsb sy */
        assert(insns[13] == 0xd2800000u); /* movz x0, #0 */
        assert(insns[14] == 0xd2940010u); /* movz x16, #0xa000 */
        assert(insns[15] == 0xf2b06990u); /* movk x16, #0x834c, lsl #16 */
        assert(insns[16] == 0xf2c00110u); /* movk x16, #0x0008, lsl #32 */
        assert(insns[17] == 0xf2e00010u); /* movk x16, #0x0000, lsl #48 */
        assert(insns[18] == 0xd61f0200u); /* br x16 */
        assert(decode_tramp_target(insns) == 0x8834ca000ull);

        assert(p1605_build_trampoline(insns, 0x123456789abc000ull));
        assert(decode_tramp_target(insns) == 0x123456789abc000ull);
    }

    /* Bug 2 fix: wake-bridge & CPU_INFORM restore must preserve initial state */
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
    assert(P1605_CPU_INFORM_C2 == 1u);
    assert(p1605_reg_needs_write(0u, P1605_CPU_INFORM_C2));
    assert(!p1605_reg_needs_write(P1605_CPU_INFORM_C2, P1605_CPU_INFORM_C2));
    assert(p1605_reg_needs_write(P1605_CPU_INFORM_C2, 0u));

    /* Post-timeout keep-armed & late-resume change detector (incl. tramp_hits) */
    assert(!p1605_should_disarm_trace(true));
    assert(p1605_should_disarm_trace(false));
    assert(!p1605_late_trace_changed(0u, 0u, 0u, 0u, 0u, 0u, 0ull, 0ull, 0ull, 0ull, 0u, 0u, 0u, 0u, 0u, 0u));
    assert(p1605_late_trace_changed(0u, 2u, 0u, 0u, 0u, 0u, 0ull, 0ull, 0ull, 0ull, 0u, 0u, 0u, 0u, 0u, 0u));
    assert(p1605_late_trace_changed(0u, 0u, 0u, 1u, 0u, 0u, 0ull, 0ull, 0ull, 0ull, 0u, 0u, 0u, 0u, 0u, 0u));
    assert(p1605_late_trace_changed(0u, 0u, 0u, 0u, 0u, 1u, 0ull, 0ull, 0ull, 0ull, 0u, 0u, 0u, 0u, 0u, 0u));
    assert(p1605_late_trace_changed(0u, 0u, 0u, 0u, 0u, 0u, 0ull, 1ull, 0ull, 0ull, 0u, 0u, 0u, 0u, 0u, 0u));
    assert(p1605_late_trace_changed(0u, 0u, 0u, 0u, 0u, 0u, 0ull, 0ull, 0ull, 1ull, 0u, 0u, 0u, 0u, 0u, 0u));
    assert(p1605_late_trace_changed(0u, 0u, 0u, 0u, 0u, 0u, 0ull, 0ull, 0ull, 0ull, 0u, 1u, 0u, 0u, 0u, 0u));
    assert(p1605_late_trace_changed(0u, 0u, 0u, 0u, 0u, 0u, 0ull, 0ull, 0ull, 0ull, 0u, 0u, 0u, 1u, 0u, 0u));
    assert(p1605_late_trace_changed(0u, 0u, 0u, 0u, 0u, 0u, 0ull, 0ull, 0ull, 0ull, 0u, 0u, 0u, 0u, 0u, 1u));

    /* Bug 1 fix: supervisor MUST keep monitoring & enforcing timeout if want drops while in_c2==true */
    {
        uint32_t wt = 0u;
        bool arm = true;
        uint32_t a1 = p1605_supervisor_step(false, true, true, &wt, &arm);
        assert(!arm && wt == 1u);
        assert((a1 & (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI)) == (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI));
        assert((a1 & P1605_SUP_TIMEOUT) == 0u);
        uint32_t a2 = p1605_supervisor_step(false, true, true, &wt, &arm);
        assert(!arm && wt == 2u && (a2 & (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI)) == (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI));
        uint32_t a3 = p1605_supervisor_step(false, true, true, &wt, &arm);
        assert(!arm && wt == 3u && (a3 & (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI)) == (P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI));
        assert(p1605_supervisor_step(false, true, true, &wt, &arm) == P1605_SUP_NOOP && wt == 4u && !arm);
        assert(p1605_supervisor_step(false, true, true, &wt, &arm) == P1605_SUP_NOOP && wt == 5u && !arm);
        uint32_t a6 = p1605_supervisor_step(false, true, true, &wt, &arm);
        assert(!arm && wt == 6u && (a6 & (P1605_SUP_SAMPLE | P1605_SUP_TIMEOUT)) == (P1605_SUP_SAMPLE | P1605_SUP_TIMEOUT));
    }

    /* P1605-v5: fast_wake_step natural sleep, broadcast timer, unpark, ABA safety & 3s circuit breaker */
    {
        struct hakios_p1605_wake_watch w = {0};
        bool arm = false;
        /* Peaceful deep sleep while want==true and now < deadline (or EndOfAllTime): NO forced SGI */
        assert(p1605_fast_wake_step(true, true, false, true, 1u, 1000ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && arm && !w.active);
        assert(p1605_fast_wake_step(true, true, false, true, 1u, 1000ull, 2000ull,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && arm && !w.active);

        /* Broadcast timer fires when now >= rtcPop deadline while want==true */
        assert(p1605_fast_wake_step(true, true, false, true, 1u, 2000ull, 2000ull,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_TIMER_SGI && arm && w.active && w.seq == 1u);
        /* Before 500ms retry: NOOP */
        assert(p1605_fast_wake_step(true, true, false, true, 1u, 2400ull, 2000ull,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && w.retries == 0u);
        /* ABA safety: BIG3 finished seq=1 and entered seq=2 -> watch resets cleanly, no false retry/timeout! */
        assert(p1605_fast_wake_step(true, true, false, true, 2u, 6000ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && arm && !w.active);

        /* Unpark wakeup when want drops to false while in_c2==true -> UNPARK_SGI, arm=false, retries, then 3s TRIP */
        assert(p1605_fast_wake_step(false, true, false, true, 2u, 10000ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_UNPARK_SGI && !arm && w.active && w.seq == 2u);
        assert(p1605_fast_wake_step(false, true, false, true, 2u, 10500ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_RETRY_SGI && !arm && w.retries == 1u);
        assert(p1605_fast_wake_step(false, true, false, true, 2u, 11500ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_RETRY_SGI && !arm && w.retries == 2u);
        assert(p1605_fast_wake_step(false, true, false, true, 2u, 12999ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && !arm);
        assert(p1605_fast_wake_step(false, true, false, true, 2u, 13000ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_TRIP_TIMEOUT && !arm);

        /* Tripped state permanently forces arm=false and NOOP */
        assert(p1605_fast_wake_step(true, true, true, true, 2u, 20000ull, 1000ull,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && !arm && !w.active);

        /* Exiting C2 clears watch cleanly */
        assert(p1605_fast_wake_step(true, true, false, false, 3u, 21000ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && arm && !w.active);
    }

    /* Admission strictly requires BIG3 (0x103), <4 GB tramp_entry_pa, target == low_reset_pa */
    assert(P1605_TRIAL_LIMIT == 0u);
    /* Continuous mode (trial_limit == 0): admits cycle 0, 3, and 1000 */
    assert(p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 1000u, 0u, 0u,
        1000ull, ~0ULL, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Bounded mode (trial_limit == 3): rejects at 3 */
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 3u, 3u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Reject >4 GB entry_pa directly */
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Reject target mismatch */
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834cb000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Disarm / done_or_tripped / !mmio_ready / irq_pending / smc_err / non-BIG3 */
    assert(!p1605_big3_c2_admit(false, 6u, 0x103u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, true, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, false, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, true, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 6u, 0x103u, false, true, false, 1u, 0u, 1u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 0u, 0x103u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big3_c2_admit(true, 3u, 0x100u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));

    /* Exact Exynos 9810 register constants */
    assert(P1605_TRAMP_FALLBACK_PA == 0xd7fff000u && P1605_TRAMP_DATA_OFF == 0x80u);
    assert(P1605_PMU_BASE_PA == 0x14060000u && P1605_CPU_INFORM_BIG3_OFF == 0x087cu);
    assert(P1605_PMU_EVT_PAGE_PA == 0x14067000u && P1605_PMU_EVT_GRP2_OFF == 0x0f08u);
    assert(P1605_INTR_BID_PA == 0x14070000u && P1605_GRP1_ENABLE_OFF == 0x0100u && P1605_GRP2_ENABLE_OFF == 0x0200u);
    assert(P1605_GICD_PA == 0x10101000u && P1605_GICC_PA == 0x10102000u);
    assert(P1605_GICD_ITARGETSR0_OFF == 0x0800u && P1605_GICD_SPENDSGIR0_OFF == 0x0f20u);
    assert(P1605_BIG3_BIT == (1u << 3));

    printf("PASS test_s9_p1605_psci3b2\n");
    return 0;
}
