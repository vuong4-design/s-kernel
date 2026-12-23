#include <assert.h>
#include <stdio.h>
#include "../../socs/exynos9810/include/hakios.exynos9810_mem.h"
#include "../../drivers/power/exynos/hakios.p1605_psci3b2.h"

static uint64_t
decode_tramp_target(const uint32_t insns[P1605_TRAMP_INSN_COUNT])
{
    uint64_t hw0 = (insns[16] >> 5) & 0xffffull;
    uint64_t hw1 = (insns[17] >> 5) & 0xffffull;
    uint64_t hw2 = (insns[18] >> 5) & 0xffffull;
    uint64_t hw3 = (insns[19] >> 5) & 0xffffull;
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

    /* Per-BIG-core slot mapping (BIG0..BIG3 = 0x100..0x103 -> slots 0..3; LITTLE rejected) */
    assert(p1605_big_core_slot(0x000u) == -1);
    assert(p1605_big_core_slot(0x001u) == -1);
    assert(p1605_big_core_slot(0x002u) == -1);
    assert(p1605_big_core_slot(0x003u) == -1);
    assert(p1605_big_core_slot(0x0ffu) == -1);
    assert(p1605_big_core_slot(0x100u) == 0);
    assert(p1605_big_core_slot(0x101u) == 1);
    assert(p1605_big_core_slot(0x102u) == 2);
    assert(p1605_big_core_slot(0x103u) == 3);
    assert(p1605_big_core_slot(0x104u) == -1);
    assert(p1605_big_slot_bit(0u) == 0x1u);
    assert(p1605_big_slot_bit(1u) == 0x2u);
    assert(p1605_big_slot_bit(2u) == 0x4u);
    assert(p1605_big_slot_bit(3u) == 0x8u);
    assert(p1605_big_slot_bit(4u) == 0x0u);
    assert(p1605_big_slot_cpu_inform_off(0u) == 0x0870u);
    assert(p1605_big_slot_cpu_inform_off(1u) == 0x0874u);
    assert(p1605_big_slot_cpu_inform_off(2u) == 0x0878u);
    assert(p1605_big_slot_cpu_inform_off(3u) == 0x087cu);

    /* LowResetVectorBase PA validation */
    assert(p1605_entry_pa_valid(0x8834ca000ull, 0x8834ca000ull));
    assert(!p1605_entry_pa_valid(0ull, 0x8834ca000ull));
    assert(!p1605_entry_pa_valid(0x8834ca004ull, 0x8834ca004ull));
    assert(!p1605_entry_pa_valid(0x8834cb000ull, 0x8834ca000ull));

    /* <4 GB trampoline PA & compile-time-locked EXYNOS9810_MEM_PSCI_TRAMP validation */
    assert(p1605_tramp_pa_valid(0x80200000ull));
    assert(p1605_tramp_pa_valid(P1605_TRAMP_RESERVED_PA));
    assert(p1605_tramp_pa_valid(0xfffff000ull));
    assert(!p1605_tramp_pa_valid(0ull));
    assert(!p1605_tramp_pa_valid(0x14060000ull)); /* MMIO below DRAM rejected */
    assert(!p1605_tramp_pa_valid(0x7ffff000ull)); /* below DRAM rejected */
    assert(!p1605_tramp_pa_valid(0x100000000ull)); /* >= 4 GB rejected */
    assert(!p1605_tramp_pa_valid(0x8834ca000ull)); /* 36-bit > 4 GB rejected */
    assert(!p1605_tramp_pa_valid(0xd7ff0004ull));  /* unaligned rejected */
    assert((uint64_t)P1605_TRAMP_RESERVED_PA == EXYNOS9810_MEM_PSCI_TRAMP_PA);
    assert((uint64_t)P1605_TRAMP_RESERVED_END == EXYNOS9810_MEM_PSCI_TRAMP_END);
    assert(EXYNOS9810_MEM_DPU_POOL0_PA + (12ULL << 20) <= EXYNOS9810_MEM_DPU_POOL0_END);
    assert(p1605_tramp_reserved_valid(EXYNOS9810_MEM_PSCI_TRAMP_PA, EXYNOS9810_MEM_PSCI_TRAMP_END));
    assert(!p1605_tramp_reserved_valid(0xd7fff000ull, 0xd8000000ull));
    assert(!p1605_tramp_reserved_valid(0xd7ff0000ull, 0xd7ff0000ull));
    assert(!p1605_tramp_reserved_valid(0xd7000000ull, 0xd8000000ull));
    assert(!p1605_tramp_reserved_valid(0ull, 0ull));

    /* P1605-v6: 21-instruction multi-core-safe AArch64 trampoline verification */
    {
        uint32_t insns[P1605_TRAMP_INSN_COUNT];
        assert(P1605_TRAMP_INSN_COUNT == 21u);
        assert(!p1605_build_trampoline(NULL, 0x8834ca000ull));
        assert(!p1605_build_trampoline(insns, 0ull));
        assert(!p1605_build_trampoline(insns, 0x8834ca004ull));
        assert(p1605_build_trampoline(insns, 0x8834ca000ull));
        assert(insns[0]  == 0xd53800abu); /* mrs  x11, MPIDR_EL1 */
        assert(insns[1]  == 0x9240056cu); /* and  x12, x11, #3 */
        assert(insns[2]  == 0x100003c9u); /* adr  x9, #0x78 (+0x08 -> 0x80) */
        assert(insns[3]  == 0x8b0c1929u); /* add  x9, x9, x12, lsl #6 */
        assert(insns[4]  == 0xf940052au); /* ldr  x10, [x9, #8] */
        assert(insns[5]  == 0x9100054au); /* add  x10, x10, #1 */
        assert(insns[6]  == 0xf900052au); /* str  x10, [x9, #8] */
        assert(insns[7]  == 0xd538424au); /* mrs  x10, CurrentEL */
        assert(insns[8]  == 0xf900092au); /* str  x10, [x9, #16] */
        assert(insns[9]  == 0xf9000d2bu); /* str  x11, [x9, #24] */
        assert(insns[10] == 0xd538100au); /* mrs  x10, SCTLR_EL1 */
        assert(insns[11] == 0xf900112au); /* str  x10, [x9, #32] */
        assert(insns[12] == 0xf9001520u); /* str  x0,  [x9, #40] */
        assert(insns[13] == 0xd50b7e29u); /* dc   civac, x9 */
        assert(insns[14] == 0xd5033f9fu); /* dsb  sy */
        assert(insns[15] == 0xd2800000u); /* movz x0, #0 */
        assert(insns[16] == 0xd2940010u); /* movz x16, #0xa000 */
        assert(insns[17] == 0xf2b06990u); /* movk x16, #0x834c, lsl #16 */
        assert(insns[18] == 0xf2c00110u); /* movk x16, #0x0008, lsl #32 */
        assert(insns[19] == 0xf2e00010u); /* movk x16, #0x0000, lsl #48 */
        assert(insns[20] == 0xd61f0200u); /* br   x16 */
        assert(decode_tramp_target(insns) == 0x8834ca000ull);

        assert(p1605_build_trampoline(insns, 0x123456789abc000ull));
        assert(decode_tramp_target(insns) == 0x123456789abc000ull);
    }

    /* Bug 2 fix: wake-bridge & CPU_INFORM restore must preserve initial state for every BIG slot */
    for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
        uint32_t bit = p1605_big_slot_bit(s);
        assert(p1605_restore_bit(bit, 0x00000000u, bit) == 0x00000000u);
        assert(p1605_restore_bit(0xf0u | bit, 0x00000000u, bit) == 0xf0u);
        assert(p1605_restore_bit(bit, bit, bit) == bit);
        assert(p1605_restore_bit(0xffffffffu, 0xffffffffu, bit) == 0xffffffffu);
        assert(p1605_restore_bit(0xffffffffu ^ bit, 0xffffffffu, bit) == 0xffffffffu);
        assert(!p1605_reg_needs_write(0xffffffffu, p1605_restore_bit(0xffffffffu, 0xffffffffu, bit)));
        assert(p1605_reg_needs_write(0x00000000u, 0x00000000u | bit));
    }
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

    /* Fast-wake step: natural sleep, broadcast timer, unpark, ABA safety & 3s circuit breaker */
    {
        struct hakios_p1605_wake_watch w = {0};
        bool arm = false;
        assert(p1605_fast_wake_step(true, true, false, true, 1u, 1000ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && arm && !w.active);
        assert(p1605_fast_wake_step(true, true, false, true, 1u, 1000ull, 2000ull,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && arm && !w.active);

        assert(p1605_fast_wake_step(true, true, false, true, 1u, 2000ull, 2000ull,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_TIMER_SGI && arm && w.active && w.seq == 1u);
        assert(p1605_fast_wake_step(true, true, false, true, 1u, 2400ull, 2000ull,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && w.retries == 0u);
        assert(p1605_fast_wake_step(true, true, false, true, 2u, 6000ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && arm && !w.active);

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

        assert(p1605_fast_wake_step(true, true, true, true, 2u, 20000ull, 1000ull,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && !arm && !w.active);
        assert(p1605_fast_wake_step(true, true, false, false, 3u, 21000ull, ~0ULL,
            500ull, 1500ull, 3000ull, &w, &arm) == P1605_WAKE_NOOP && arm && !w.active);
    }

    /* Admission strictly requires BIG0..BIG3 (0x100..0x103), cpu_id != 0, <4 GB tramp_entry_pa */
    assert(P1605_TRIAL_LIMIT == 0u);
    for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
        assert(p1605_big_c2_admit(true, 3u + s, 0x100u + s, false, true, false, 0u, 0u, 0u,
            1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
            0x8834cd000ull, 0x8834cd000ull));
        assert(p1605_big_c2_admit(true, 3u + s, 0x100u + s, false, true, false, 1000u, 0u, 0u,
            1000ull, ~0ULL, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
            0x8834cd000ull, 0x8834cd000ull));
    }
    /* Reject ALL LITTLE cores (0x000..0x003), cpu 0, and out-of-range phys_id (0x104) */
    for (uint32_t l = 0u; l < 4u; l++) {
        assert(!p1605_big_c2_admit(true, 1u + l, l, false, true, false, 0u, 0u, 0u,
            1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
            0x8834cd000ull, 0x8834cd000ull));
    }
    assert(!p1605_big_c2_admit(true, 0u, 0x100u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big_c2_admit(true, 7u, 0x104u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    /* Bounded mode, >4 GB PA, target mismatch, disarmed, tripped, !mmio_ready, irq_pending, smc_err */
    assert(!p1605_big_c2_admit(true, 6u, 0x103u, false, true, false, 3u, 3u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big_c2_admit(true, 6u, 0x103u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0x8834ca000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big_c2_admit(true, 6u, 0x103u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834cb000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big_c2_admit(false, 6u, 0x103u, false, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big_c2_admit(true, 6u, 0x103u, true, true, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big_c2_admit(true, 6u, 0x103u, false, false, false, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big_c2_admit(true, 6u, 0x103u, false, true, true, 0u, 0u, 0u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));
    assert(!p1605_big_c2_admit(true, 6u, 0x103u, false, true, false, 1u, 0u, 1u,
        1000ull, 130000ull, 120000ull, 0xd7fff000ull, 0x8834ca000ull, 0x8834ca000ull,
        0x8834cd000ull, 0x8834cd000ull));

    /* Exact Exynos 9810 register constants */
    assert(P1605_TRAMP_RESERVED_PA == 0xd7ff0000u && P1605_TRAMP_RESERVED_END == 0xd8000000u && P1605_TRAMP_DATA_OFF == 0x80u);
    assert(P1605_TRAMP_SLOT_STRIDE == 0x40u && P1605_BIG_CORES == 4u);
    assert(P1605_PMU_BASE_PA == 0x14060000u && P1605_CPU_INFORM_BIG0_OFF == 0x0870u && P1605_CPU_INFORM_BIG3_OFF == 0x087cu);
    assert(P1605_PMU_EVT_PAGE_PA == 0x14067000u && P1605_PMU_EVT_GRP2_OFF == 0x0f08u);
    assert(P1605_INTR_BID_PA == 0x14070000u && P1605_GRP1_ENABLE_OFF == 0x0100u && P1605_GRP2_ENABLE_OFF == 0x0200u);
    assert(P1605_GICD_PA == 0x10101000u && P1605_GICC_PA == 0x10102000u);
    assert(P1605_GICD_ITARGETSR0_OFF == 0x0800u && P1605_GICD_SPENDSGIR0_OFF == 0x0f20u);
    assert(P1605_BIG3_BIT == (1u << 3));

    /* P1605-v8: screen-ON init settle + screen-ON & screen-OFF BIG C2 eligibility */
    assert(p1605_want_big_c2(true, true, 0u, 1, false));
    assert(!p1605_want_big_c2(true, true, 0u, 0, false)); /* first init waits for screen-ON */
    assert(p1605_want_big_c2(true, true, 0u, 1, true));
    assert(p1605_want_big_c2(true, true, 0u, 0, true));   /* screen-OFF allowed after init */
    assert(!p1605_want_big_c2(false, true, 0u, 0, true));
    assert(!p1605_want_big_c2(true, false, 0u, 0, true));
    assert(!p1605_want_big_c2(true, true, 1u, 0, true));
    assert(!p1605_want_big_c2(true, true, 0u, -1, true));
    assert(!p1605_want_big_c2(true, true, 0u, 2, true));

    /* P1605-v9 / P1606 Step 1 (GPU DVS 700 mV floor + 37.5 mV margin) & Step 2 (Thermal BIG core cap + per-slot C2 mask) */
    assert(p1606_gpu_dvs_uv_valid(600000u));
    assert(p1606_gpu_dvs_uv_valid(662500u));
    assert(p1606_gpu_dvs_uv_valid(706250u));
    assert(!p1606_gpu_dvs_uv_valid(0u));
    assert(!p1606_gpu_dvs_uv_valid(500000u));
    assert(!p1606_gpu_dvs_uv_valid(925000u));
    assert(p1606_gpu_dvs_vsel(600000u) == 0x40u); /* 700.00 mV @ 260 MHz */
    assert(p1606_gpu_dvs_vsel(662500u) == 0x40u); /* 700.00 mV @ 455 MHz */
    assert(p1606_gpu_dvs_vsel(700000u) == 0x46u); /* 737.50 mV @ 572 MHz */
    assert(p1606_gpu_dvs_vsel(706250u) == 0x47u); /* 743.75 mV @ 598 MHz */
    assert(p1606_gpu_dvs_vsel(950000u) == 0x68u); /* clamped <= 950 mV */

    assert(p1606_therm_big_core_cap(0u, 4u) == 4u);
    assert(p1606_therm_big_core_cap(1u, 4u) == 4u);
    assert(p1606_therm_big_core_cap(2u, 4u) == 2u);
    assert(p1606_therm_big_core_cap(3u, 4u) == 2u);
    assert(p1606_therm_big_core_cap(4u, 4u) == 1u);
    assert(p1606_therm_big_core_cap(4u, 0u) == 0u);

    assert(p1605_want_big_c2_mask(true, true, 0u, 0u, 1, true) == 0xfu);
    assert(p1605_want_big_c2_mask(true, true, 0u, 0u, 0, true) == 0xfu);
    assert(p1605_want_big_c2_mask(true, false, 4u, 0u, 1, true) == 0x0u);
    assert(p1605_want_big_c2_mask(true, false, 2u, 0u, 1, true) == 0xcu); /* BIG2..BIG3 in C2 */
    assert(p1605_want_big_c2_mask(true, false, 1u, 0u, 1, true) == 0xeu); /* BIG1..BIG3 in C2 */
    assert(p1605_want_big_c2_mask(true, false, 3u, 0u, 1, true) == 0x8u); /* BIG3 only */
    assert(p1605_want_big_c2_mask(true, false, 2u, 0u, 0, false) == 0x0u); /* init waits for screen-ON */
    assert(p1605_want_big_c2_mask(true, false, 2u, 0u, 1, false) == 0xcu);
    assert(p1605_want_big_c2_mask(true, false, 2u, 1u, 1, true) == 0x0u); /* cpu_exit_mask blocks */

    /* P1605-v10: thermal C2 readiness (WARM/HOT/CRITICAL allowed post-init, BLIND blocked) */
    assert(p1605_p152_c2_ready(true, 0u, false));   /* P152_NORMAL init allowed */
    assert(!p1605_p152_c2_ready(false, 2u, false)); /* pre-init still waits for P152_NORMAL */
    assert(p1605_p152_c2_ready(false, 1u, true));   /* P152_RISING post-init allowed */
    assert(p1605_p152_c2_ready(false, 2u, true));   /* P152_WARM (>=70 C) post-init allowed */
    assert(p1605_p152_c2_ready(false, 3u, true));   /* P152_HOT (>=80 C) post-init allowed */
    assert(p1605_p152_c2_ready(false, 5u, true));   /* P152_CRITICAL post-init allowed */
    assert(!p1605_p152_c2_ready(false, 4u, true));  /* P152_BLIND fails closed */

    /* P1605-v10: SMC inline return classification (0xC0220000 transient vs PSCI -1..-9 fatal) */
    assert(p1605_smc_rc_action(0, 0u) == P1605_RC_OK);
    assert(p1605_smc_rc_action(-1, 1u) == P1605_RC_FATAL);
    assert(p1605_smc_rc_action(-2, 1u) == P1605_RC_FATAL);
    assert(p1605_smc_rc_action(-3, 1u) == P1605_RC_FATAL);
    assert(p1605_smc_rc_action(-9, 1u) == P1605_RC_FATAL);
    assert(p1605_smc_rc_action((int32_t)0xc0220000u, 1u) == P1605_RC_TRANSIENT_ABORT);
    assert(p1605_smc_rc_action((int32_t)0xc0220000u, 2u) == P1605_RC_TRANSIENT_ABORT);
    assert(p1605_smc_rc_action((int32_t)0xc0220000u, 3u) == P1605_RC_FATAL);

    /* P1605-v11 (Optimization A): Per-BIG-slot wake-IRQ classification & top-4 histogram */
    struct hakios_p1605_core_state cs_irq = {0};
    p1605_record_wake_irq(&cs_irq, 0u);
    p1605_record_wake_irq(&cs_irq, 0u);
    p1605_record_wake_irq(&cs_irq, 27u);
    p1605_record_wake_irq(&cs_irq, 314u);
    p1605_record_wake_irq(&cs_irq, 314u);
    p1605_record_wake_irq(&cs_irq, 314u);
    assert(cs_irq.wake_irq_sgi == 2u && cs_irq.wake_irq_ppi == 1u && cs_irq.wake_irq_spi == 3u);
    assert(cs_irq.wake_irq_last == 314u);
    assert(cs_irq.wake_intid[0] == 0u && cs_irq.wake_intid_cnt[0] == 2u);
    assert(cs_irq.wake_intid[1] == 27u && cs_irq.wake_intid_cnt[1] == 1u);
    assert(cs_irq.wake_intid[2] == 314u && cs_irq.wake_intid_cnt[2] == 3u);
    assert(cs_irq.wake_intid_cnt[3] == 0u);

    /* P1606-B (Optimization B): Active thermal bus relief eligibility & hysteresis */
    assert(P1606_BUS_MIF_KHZ == 1014000u && P1606_BUS_INT_KHZ == 336000u);
    assert(P1606_BUS_FSYS0_KHZ == 336000u && P1606_BUS_DISP_KHZ == 400000u);
    assert(P1606_BUS_QUIET_WINDOWS == 2u);
    assert(!p1606_active_bus_eligible(true, true, false, false, 1u, 0u, 1, false));
    assert(p1606_active_bus_eligible(true, true, false, false, 2u, 0u, 1, false));
    assert(p1606_active_bus_eligible(true, true, false, false, 4u, 0u, 1, false));
    assert(!p1606_active_bus_eligible(true, true, false, false, 2u, 1u, 1, false));
    assert(!p1606_active_bus_eligible(true, true, true, false, 2u, 0u, 1, false));
    assert(!p1606_active_bus_eligible(true, true, false, true, 2u, 0u, 1, false));
    assert(!p1606_active_bus_eligible(true, true, false, false, 2u, 0u, 0, false));
    assert(!p1606_active_bus_eligible(true, true, false, false, 2u, 0u, 1, true));
    struct p1606_active_bus_state bs = {0};
    assert(p1606_active_bus_eval(&bs, true, false) == 0u && bs.quiet_windows == 1u);
    assert(p1606_active_bus_eval(&bs, true, false) == 1u && bs.quiet_windows == 2u);
    bs.scaled = true;
    assert(p1606_active_bus_eval(&bs, true, false) == 0u);
    assert(p1606_active_bus_eval(&bs, true, true) == 2u);
    assert(p1606_active_bus_eval(&bs, false, false) == 2u);
    bs.scaled = false;
    assert(p1606_active_bus_eval(&bs, false, false) == 0u);
    bs.fault = true;
    assert(p1606_active_bus_eval(&bs, true, false) == 0u);

    /* P1605-v12: BIG C2 pre-entry timer migration telemetry */
    struct hakios_p1605_core_state cs_mig = {0};
    p1605_record_timer_mig(NULL, 1);
    p1605_record_timer_mig(&cs_mig, 3);
    p1605_record_timer_mig(&cs_mig, 1);
    p1605_record_timer_mig(&cs_mig, 0);
    p1605_record_timer_mig(&cs_mig, -3);
    p1605_record_timer_mig(&cs_mig, -1);
    p1605_record_timer_mig(&cs_mig, -2);
    assert(cs_mig.timer_mig_ok == 2u && cs_mig.timer_mig_moved == 4u);
    assert(cs_mig.timer_mig_early == 1u && cs_mig.timer_mig_local == 1u);
    assert(cs_mig.timer_mig_empty == 2u);

    /* P1606-C: Active thermal non-touch BIG frequency ceiling paired with P1606-B */
    assert(P1606_BIG_CAP_L2_KHZ == 858000u && P1606_BIG_CAP_L3_KHZ == 741000u);
    assert(p1606_active_big_cap_khz(false, 2u, 0u, false, false) == 0u);
    assert(p1606_active_big_cap_khz(true, 1u, 0u, false, false) == 0u);
    assert(p1606_active_big_cap_khz(true, 2u, 0u, false, false) == 858000u);
    assert(p1606_active_big_cap_khz(true, 3u, 0u, false, false) == 741000u);
    assert(p1606_active_big_cap_khz(true, 4u, 0u, false, false) == 0u); /* L4 stays 650 MHz */
    assert(p1606_active_big_cap_khz(true, 2u, 1u, false, false) == 0u); /* finger lifts cap */
    assert(p1606_active_big_cap_khz(true, 2u, 0u, true, false) == 0u);  /* touch_held lifts cap */
    assert(p1606_active_big_cap_khz(true, 2u, 0u, false, true) == 0u);  /* wake_req lifts cap */

    /* P1606-C (LITTLE): Active thermal non-touch LITTLE frequency ceiling */
    assert(P1606_LIT_CAP_L2_KHZ == 715000u && P1606_LIT_CAP_L3_KHZ == 598000u);
    assert(p1606_active_lit_cap_khz(false, 2u, 0u, false, false, false) == 0u);
    assert(p1606_active_lit_cap_khz(true, 1u, 0u, false, false, false) == 0u);
    assert(p1606_active_lit_cap_khz(true, 2u, 0u, false, false, false) == 715000u);
    assert(p1606_active_lit_cap_khz(true, 3u, 0u, false, false, false) == 598000u);
    assert(p1606_active_lit_cap_khz(true, 4u, 0u, false, false, false) == 598000u);
    assert(p1606_active_lit_cap_khz(true, 2u, 1u, false, false, false) == 0u); /* finger lifts cap */
    assert(p1606_active_lit_cap_khz(true, 2u, 0u, true, false, false) == 0u);  /* touch_held lifts cap */
    assert(p1606_active_lit_cap_khz(true, 2u, 0u, false, true, false) == 0u);  /* wake_req lifts cap */
    assert(p1606_active_lit_cap_khz(true, 2u, 0u, false, false, true) == 0u);  /* UFS busy lifts cap */

    printf("PASS test_s9_p1605_psci3b2\n");
    return 0;
}
