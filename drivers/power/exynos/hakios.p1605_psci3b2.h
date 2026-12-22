#ifndef HAKIOS_P1605_PSCI3B2_H
#define HAKIOS_P1605_PSCI3B2_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* P1605 Phase 3B-2 (Option 1B): Strictly bounded C2 core powerdown (0x00010000)
 * + Samsung Exynos 9810 CPU_INFORM_C2 hint + mid-C2 INTR_BID/GICv2 observability
 * + post-timeout keep-armed warm-reset resume trace on single BIG3 core (0x103).
 *
 * Verified silicon facts & discipline:
 * - Samsung Exynos 9810 EL3 ignores PSCI StateType bit 16; PSCI_CPU_SUSPEND64
 *   requires entry_point = LowResetVectorBase_pa (0x8834ca000, verified on CI #42).
 * - Exynos 9810 uses GICv2 (GIC-400, MMIO GICD 0x10101000 / GICC 0x10102000),
 *   NOT GICv3 ICC_*_EL1 system registers. On warm-reset resume in
 *   cpu_idle_exit(TRUE), restore banked GICD_ISENABLER0 + GICC_* MMIO.
 * - Samsung Linux pmucal_cpu_disable(7) writes CPU_INFORM_C2 (1) to 0x1406087c
 *   before core13_off + SMC 0xC4000001 and clears it on pmucal_cpu_enable(7).
 *   Option 1B tests this single variable while saving cpu_inform_before and
 *   restoring exact saved values in single-owner hakios_p1605_core13_on().
 * - Wake-bridge cleanup MUST restore each register's saved initial state
 *   (cpu_inform_before / bid_en_before / pmu_evt_before) rather than blindly
 *   clearing bits.
 * - Supervisor MUST continue monitoring, nudging, and enforcing timeout while
 *   in_c2 == 1 even if entry preconditions (`want`) drop to false.
 * - On timeout, keep hakios_p1605_resume_trace.armed == 1 so any late resume
 *   or late exception after 6 s remains observable without log spam.
 *
 * Hard safety invariants:
 * - Target strictly BIG3 (phys_id == 0x103, logical cpu_id != 0): never core 0,
 *   never LITTLE A55 (0x000..0x003), never BIG0..2.
 * - Whitelist ONLY core C2 powerdown (0x00010000u). Never cluster/system
 *   powerdown, never CPU_OFF (sleep_cores=1 stays permanently blocked).
 * - Require page-aligned non-zero entry_pa == low_reset_pa and mmio_ready == 1.
 * - Bounded to 3 trials total, supervised by LITTLE governor with 6-tick timeout. */
enum {
    P1605_TARGET_BIG3_PHYS = 0x103u,
    P1605_PSCI_CPU_SUSPEND64 = 0xc4000001u,
    P1605_PSCI_AFFINITY_INFO64 = 0xc4000004u,
    P1605_STATE_CORE_C2 = 0x00010000u,
    P1605_TRIAL_LIMIT = 3u,
    P1605_MIN_IDLE_MS = 5u,
    P1605_BIG3_BIT = (1u << 3),
    P1605_CPU_INFORM_C2 = 1u,
    P1605_LATE_LOG_LIMIT = 5u,
    P1605_LATE_POLL_DIV = 5u,

    /* Exynos 9810 PMU / INTR_BID MMIO */
    P1605_PMU_BASE_PA = 0x14060000u,
    P1605_CPU_INFORM_BIG3_OFF = 0x087cu,
    P1605_PMU_EVT_PAGE_PA = 0x14067000u,
    P1605_PMU_EVT_GRP2_OFF = 0x0f08u,
    P1605_INTR_BID_PA = 0x14070000u,
    P1605_GRP1_ENABLE_OFF = 0x0100u,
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
    P1605_GICD_ITARGETSR0_OFF = 0x0800u,
    P1605_GICD_SPENDSGIR0_OFF = 0x0f20u,
    P1605_GICC_CTLR_OFF = 0x0000u,
    P1605_GICC_PMR_OFF = 0x0004u,
    P1605_GICC_BPR_OFF = 0x0008u,
    P1605_GICC_APR0_OFF = 0x00d0u,
    P1605_GIC_SGI_SIGNAL = 0u,
    P1605_GIC_SGI_STOP = 1u,
    P1605_GIC_INTID_VTIMER = 27u,
    P1605_GIC_PRIORITY_DEF = 0xa0u,

    /* Supervisor action bitmask returned by p1605_supervisor_step() */
    P1605_SUP_NOOP = 0u,
    P1605_SUP_SAMPLE = (1u << 0),
    P1605_SUP_SEND_SGI = (1u << 1),
    P1605_SUP_TIMEOUT = (1u << 2),
    P1605_SUP_DISARM_IDLE_LIMIT = (1u << 3),

    /* Warm-reset resume diagnostic stages (read/mark only) */
    P1605_STAGE_RESET_VEC = 1u,
    P1605_STAGE_RESUME_IDLE = 2u,
    P1605_STAGE_POST_MMU = 3u,
    P1605_STAGE_ARM_INIT_IDLE = 4u,
    P1605_STAGE_PRE_IDLE_EXIT = 5u,
    P1605_STAGE_IDLE_EXIT_ENTRY = 6u,
    P1605_STAGE_IDLE_EXIT_DONE = 7u
};

/* Cache-line aligned resume-path stage trace written by BIG3 (MMU off & on)
 * ONLY while armed == 1 during a P1605 C2 trial. Offsets are fixed for start.s. */
struct hakios_p1605_resume_trace {
    uint32_t armed;        /* +0x00: 1 while BIG3 C2 trial is active (kept 1 on timeout) */
    uint32_t stage_mask;   /* +0x04: bitmask of reached resume stages (bits 1..7) */
    uint32_t last_stage;   /* +0x08: highest/latest stage reached (0..7) */
    uint32_t reset_hits;   /* +0x0c: count of LowResetVectorBase entries for 0x103 */
    uint64_t mpidr;        /* +0x10: MPIDR_EL1 observed at reset_vector */
    uint64_t x21_pa;       /* +0x18: cpu_data PA matched in start.s */
    uint64_t handler_pa;   /* +0x20: cpu_reset_handler loaded in start.s */
    uint64_t sctlr_post;   /* +0x28: SCTLR_EL1 observed after MMU on (arm_init_tramp) */
    uint64_t sp_el1_entry; /* +0x30: SP observed at arm_init_idle_cpu entry */
    uint64_t reserved;     /* +0x38: pad to 64 bytes (1 cache line) */
} __attribute__((aligned(64)));

_Static_assert(sizeof(struct hakios_p1605_resume_trace) == 64u, "p1605 resume trace must be 1 cache line");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, armed) == 0u, "armed offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, stage_mask) == 4u, "stage_mask offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, last_stage) == 8u, "last_stage offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, reset_hits) == 12u, "reset_hits offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, mpidr) == 16u, "mpidr offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, x21_pa) == 24u, "x21_pa offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, handler_pa) == 32u, "handler_pa offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, sctlr_post) == 40u, "sctlr_post offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_resume_trace, sp_el1_entry) == 48u, "sp_el1_entry offset");

struct hakios_p1605_3b2_state {
    uint32_t armed;
    uint32_t done;
    uint32_t in_c2;
    uint32_t wake_bridge_active;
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
    uint32_t late_reset_ok;
    uint32_t smc_err;
    uint32_t rc_valid;
    int32_t last_rc;
    uint32_t sgi_sent;
    uint32_t wait_ticks;
    uint32_t c2_sampled;
    uint32_t want_dropped_in_c2;
    uint32_t bid_en_before;
    uint32_t bid_en_after;
    uint32_t pmu_evt_before;
    uint32_t pmu_evt_after;
    uint32_t cpu_inform_before;
    uint32_t cpu_inform_after;
    uint32_t cpu_inform_t1;
    uint32_t cpu_inform_t6;
    uint32_t pmu_cfg_before;
    uint32_t pmu_cfg_t1;
    uint32_t pmu_cfg_t6;
    uint32_t pmu_stat_before;
    uint32_t pmu_stat_in_c2;
    uint32_t pmu_stat_t3;
    uint32_t pmu_stat_t6;
    uint32_t pmu_noncpu_in_c2;
    uint32_t pmu_stat_after;
    uint32_t bid_g1en_t1;
    uint32_t bid_g1en_t6;
    uint32_t bid_g2en_t1;
    uint32_t bid_g2en_t6;
    uint32_t bid_g1up_pre;
    uint32_t bid_g1up_post;
    uint32_t bid_g1up_t3;
    uint32_t bid_g1up_t6;
    uint32_t bid_g2up_pre;
    uint32_t bid_g2up_post;
    uint32_t bid_g2up_t3;
    uint32_t bid_g2up_t6;
    uint32_t pmu_evt_t1;
    uint32_t big3_gic_target;
    uint32_t big3_gic_isen0;
    uint32_t big3_gic_spendsgi0;
    uint32_t big3_gicc_ctlr;
    uint32_t big3_gicc_pmr;
    uint32_t gic_drv_target;
    int64_t aff_in_c2;
    uint64_t min_ticks;
    uint64_t entry_pa;
    uint64_t resume_idle_pa;
    uint64_t reset_handler;
    uint64_t c2_enter_ticks;
    uint64_t c2_dur_min;
    uint64_t c2_dur_sum;
    uint64_t c2_dur_max;
    uintptr_t pmu_base_va;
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

/* Restore ONLY `bit_mask` to the value saved in `initial_reg`, leaving all
 * other bits of `current_reg` intact. Never unconditionally clear a bit that
 * was originally 1 (e.g., pmu_evt0 = 0xffffffff). */
static inline uint32_t
p1605_restore_bit(uint32_t current_reg, uint32_t initial_reg, uint32_t bit_mask)
{
    return (current_reg & ~bit_mask) | (initial_reg & bit_mask);
}

static inline bool
p1605_reg_needs_write(uint32_t current_reg, uint32_t target_reg)
{
    return current_reg != target_reg;
}

/* Keep resume trace armed on timeout so late resume or late fault remains observable. */
static inline bool
p1605_should_disarm_trace(bool timed_out)
{
    return !timed_out;
}

static inline bool
p1605_late_trace_changed(uint32_t prev_mask, uint32_t cur_mask,
    uint32_t prev_last, uint32_t cur_last,
    uint32_t prev_hits, uint32_t cur_hits,
    uint64_t prev_fv, uint64_t cur_fv,
    uint32_t prev_late_ok, uint32_t cur_late_ok,
    uint32_t prev_inline_ok, uint32_t cur_inline_ok,
    uint32_t prev_rc_valid, uint32_t cur_rc_valid)
{
    return prev_mask != cur_mask || prev_last != cur_last ||
        prev_hits != cur_hits || prev_fv != cur_fv ||
        prev_late_ok != cur_late_ok || prev_inline_ok != cur_inline_ok ||
        prev_rc_valid != cur_rc_valid;
}

/* Pure supervisor step function shared by kernel and offline unit tests.
 * Invariant: once in_c2 == true, supervision MUST continue (sampling, SGI
 * nudging, and 6-tick timeout enforcement) even if `want` becomes false. */
static inline uint32_t
p1605_supervisor_step(bool want, bool mmio_ready, bool in_c2,
    uint32_t *wait_ticks, bool *arm_out)
{
    if (arm_out)
        *arm_out = (want && mmio_ready && !in_c2);

    if (!mmio_ready || wait_ticks == NULL)
        return P1605_SUP_NOOP;

    if (in_c2) {
        uint32_t wt = ++(*wait_ticks);
        uint32_t act = P1605_SUP_NOOP;
        if (wt == 1u) {
            act |= P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI;
        } else if (wt == 2u && !want) {
            act |= P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI;
        } else if (wt == 3u) {
            act |= P1605_SUP_SAMPLE | P1605_SUP_SEND_SGI;
        } else if (wt >= 6u) {
            act |= P1605_SUP_SAMPLE | P1605_SUP_TIMEOUT;
        }
        return act;
    }

    if (!want) {
        *wait_ticks = 0u;
        return P1605_SUP_NOOP;
    }

    uint32_t wt = ++(*wait_ticks);
    uint32_t act = P1605_SUP_NOOP;
    if (wt == 2u || wt == 5u || wt == 8u)
        act |= P1605_SUP_SEND_SGI;
    if (wt >= 12u)
        act |= P1605_SUP_DISARM_IDLE_LIMIT;
    return act;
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
