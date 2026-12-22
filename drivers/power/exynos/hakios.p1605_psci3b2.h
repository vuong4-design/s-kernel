#ifndef HAKIOS_P1605_PSCI3B2_H
#define HAKIOS_P1605_PSCI3B2_H
#include <stdbool.h>
#include <stdint.h>

/* P1605 Phase 3B-2: Strictly bounded C2 core powerdown (0x00010000) + warm-reset
 * resume verification on single BIG3 core (MPIDR 0x103, cpu_id != 0).
 *
 * Verified silicon facts from CI #41/#42 and Samsung Exynos 9810 stock kernel:
 * - Samsung Exynos 9810 EL3 ignores PSCI StateType bit 16 (@type: not used);
 *   every PSCI_CPU_SUSPEND64 is a hardware powerdown requiring entry_point =
 *   LowResetVectorBase_pa (0x8834ca000, verified reset_match=1 on CI #42).
 * - Exynos 9810 PMU/APM requires Samsung's 3-register wake-bridge sequence
 *   (flexpmu_cal_cpu_exynos9810.h core13_off / core13_on, bit 3):
 *     GRP2_INTR_BID_ENABLE (0x14070200), GRP1/2_INTR_BID_CLEAR (0x1407010c/20c),
 *     PMU_EVENT_INTERRUPT_ENABLE_GRP2 (0x14067f08).
 * - Exynos 9810 uses GICv2 (GIC-400, MMIO GICD 0x10101000 / GICC 0x10102000),
 *   NOT GICv3 ICC_*_EL1 system registers. On warm-reset resume in
 *   cpu_idle_exit(TRUE), restore banked GICD_ISENABLER0 + GICC_* MMIO.
 *
 * Hard safety invariants:
 * - Target strictly BIG3 (phys_id == 0x103, logical cpu_id != 0): never core 0,
 *   never LITTLE A55 (0x000..0x003), never BIG0..2.
 * - Whitelist ONLY core C2 powerdown (0x00010000u). Never cluster/system
 *   powerdown, never CPU_OFF (sleep_cores=1 stays permanently blocked).
 * - Require page-aligned non-zero entry_pa == low_reset_pa and mmio_ready == 1.
 * - Bounded to 3 trials total, supervised by LITTLE governor with 6s timeout. */
enum {
    P1605_TARGET_BIG3_PHYS = 0x103u,
    P1605_PSCI_CPU_SUSPEND64 = 0xc4000001u,
    P1605_PSCI_AFFINITY_INFO64 = 0xc4000004u,
    P1605_STATE_CORE_C2 = 0x00010000u,
    P1605_TRIAL_LIMIT = 3u,
    P1605_MIN_IDLE_MS = 5u,
    P1605_BIG3_BIT = (1u << 3),

    /* Exynos 9810 PMU / INTR_BID MMIO */
    P1605_PMU_EVT_PAGE_PA = 0x14067000u,
    P1605_PMU_EVT_GRP2_OFF = 0x0f08u,
    P1605_INTR_BID_PA = 0x14070000u,
    P1605_GRP1_UPEND_OFF = 0x0108u,
    P1605_GRP1_CLEAR_OFF = 0x010cu,
    P1605_GRP2_ENABLE_OFF = 0x0200u,
    P1605_GRP2_UPEND_OFF = 0x0208u,
    P1605_GRP2_CLEAR_OFF = 0x020cu,

    /* Exynos 9810 GIC-400 (GICv2) MMIO */
    P1605_GICD_PA = 0x10101000u,
    P1605_GICC_PA = 0x10102000u,
    P1605_GICD_CTLR_OFF = 0x0000u,
    P1605_GICD_ISENABLER0_OFF = 0x0100u,
    P1605_GICD_IPRIORITYR_OFF = 0x0400u,
    P1605_GICC_CTLR_OFF = 0x0000u,
    P1605_GICC_PMR_OFF = 0x0004u,
    P1605_GICC_BPR_OFF = 0x0008u,
    P1605_GICC_APR0_OFF = 0x00d0u,
    P1605_GIC_SGI_SIGNAL = 0u,
    P1605_GIC_SGI_STOP = 1u,
    P1605_GIC_INTID_VTIMER = 27u,
    P1605_GIC_PRIORITY_DEF = 0xa0u
};

struct hakios_p1605_3b2_state {
    uint32_t armed;
    uint32_t done;
    uint32_t in_c2;
    uint32_t mmio_ready;
    uint32_t mmio_err;
    uint32_t logged;
    uint32_t timed_out;
    uint32_t big3_cpu;
    uint32_t big3_phys;
    uint32_t reset_match;
    uint32_t attempts;
    uint32_t resume_reset_ok;
    uint32_t resume_inline_ok;
    uint32_t smc_err;
    int32_t last_rc;
    uint32_t sgi_sent;
    uint32_t wait_ticks;
    uint32_t c2_sampled;
    uint32_t bid_en_before;
    uint32_t pmu_evt_before;
    uint32_t pmu_cfg_before;
    uint32_t pmu_stat_before;
    uint32_t pmu_stat_in_c2;
    uint32_t pmu_noncpu_in_c2;
    uint32_t pmu_stat_after;
    int64_t aff_in_c2;
    uint64_t min_ticks;
    uint64_t entry_pa;
    uint64_t resume_idle_pa;
    uint64_t reset_handler;
    uint64_t c2_enter_ticks;
    uint64_t c2_dur_min;
    uint64_t c2_dur_sum;
    uint64_t c2_dur_max;
    uintptr_t pmu_evt_va;
    uintptr_t intr_bid_va;
    uintptr_t gicd_va;
    uintptr_t gicc_va;
};

static inline bool
p1605_c2_state_allowed(uint32_t state)
{
    return state == P1605_STATE_CORE_C2;
}

static inline bool
p1605_entry_pa_valid(uint64_t entry_pa, uint64_t expected_low_reset_pa)
{
    if (entry_pa == 0ull || expected_low_reset_pa == 0ull)
        return false;
    if ((entry_pa & 0xfffu) != 0ull)
        return false;
    return entry_pa == expected_low_reset_pa;
}

static inline bool
p1605_big3_c2_admit(bool armed, uint32_t cpu_id, uint32_t phys_id,
    bool done, bool mmio_ready, bool irq_pending, uint32_t attempts,
    uint32_t smc_err, uint64_t now, uint64_t deadline, uint64_t min_ticks,
    uint64_t entry_pa, uint64_t low_reset_pa, uint64_t reset_handler,
    uint64_t resume_idle_pa)
{
    if (!armed || done || !mmio_ready || irq_pending)
        return false;
    if (attempts >= P1605_TRIAL_LIMIT || smc_err != 0u)
        return false;
    if (cpu_id == 0u || cpu_id >= 8u || phys_id != P1605_TARGET_BIG3_PHYS)
        return false;
    if (min_ticks == 0ull || deadline <= now || (deadline - now) < min_ticks)
        return false;
    if (!p1605_entry_pa_valid(entry_pa, low_reset_pa))
        return false;
    if (resume_idle_pa == 0ull || reset_handler != resume_idle_pa)
        return false;
    return true;
}
#endif
