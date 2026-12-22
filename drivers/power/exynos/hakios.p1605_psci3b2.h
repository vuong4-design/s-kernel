#ifndef HAKIOS_P1605_PSCI3B2_H
#define HAKIOS_P1605_PSCI3B2_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* P1605 Phase 3B-2 (Option A / v4): Strictly bounded C2 core powerdown
 * (0x00010000) + verified Samsung CPU_INFORM_C2 (1) + <4 GB 32-bit PA
 * trampoline page for PSCI_CPU_SUSPEND64 entry_pa on single BIG3 core (0x103).
 *
 * Verified silicon facts from CI #46 (putty-Ci46.log & putty_Ci46-addon.log):
 * - Writing CPU_INFORM_C2 (1) to 0x1406087c causes APM to clear
 *   CLUSTER1_CPU3_CONFIGURATION (0xf -> 0x0), arm GRP1_INTR_BID_ENABLE bit 3,
 *   and physically power BIG3 OFF (CLUSTER1_CPU3_STATUS = 0x880000).
 * - GICv2 SGI to MPIDR 0x103 (drv_target=0x80 == big3_target=0x80) flips
 *   GRP1_INTR_BID_UPEND bit 3 (0xf7 -> 0xff), and APM physically powers BIG3
 *   back ON (pmu_cfg 0x0 -> 0xf, pmu_t3 = 0x100f0f).
 * - However, passing 36-bit LowResetVectorBase_pa (0x8834ca000 > 4 GB) raw to
 *   PSCI_CPU_SUSPEND64 yielded hits=0 at 0x8834ca000. Carbon-Hypervisor
 *   (psci/psci.c) wraps PSCI_CPU_ON_64 in a <4 GB trampoline (MOVZ/MOVK x16;
 *   BR x16) but forwards PSCI_CPU_SUSPEND_64 raw.
 * - Option A tests a single variable: allocate/map one verified 4 KB page at
 *   tramp_pa < 0x100000000, emit an AArch64 trampoline that records
 *   hits/CurrentEL/MPIDR/SCTLR/x0 into page+0x80 before jumping to
 *   LowResetVectorBase_pa (0x8834ca000), and pass tramp_pa as entry_pa.
 *
 * Hard safety invariants:
 * - Target strictly BIG3 (phys_id == 0x103, logical cpu_id != 0): never core 0,
 *   never LITTLE A55 (0x000..0x003), never BIG0..2.
 * - Whitelist ONLY core C2 powerdown (0x00010000u). Never cluster/system
 *   powerdown, never CPU_OFF (sleep_cores=1 stays permanently blocked).
 * - Require page-aligned tramp_pa in [0x80000000, 0x100000000), readback-
 *   verified trampoline instructions + magic, tramp_target_pa == low_reset_pa,
 *   and mmio_ready == 1.
 * - Bounded to 3 trials total, supervised by LITTLE governor with 6-tick timeout. */
#define P1605_TRAMP_MAGIC 0x503136303554524DULL /* "P1605TRM" */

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

    /* <4 GB trampoline page layout & verified unused low-RAM fallback
     * (top 4 KB of unused 4 MB tail above DPU_POOL0's 12 MB slot, < 0xE0000000) */
    P1605_TRAMP_FALLBACK_PA = 0xD7FFF000u,
    P1605_TRAMP_DATA_OFF = 0x80u,
    P1605_TRAMP_INSN_COUNT = 19u,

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

/* 64-byte telemetry block at tramp_pa + P1605_TRAMP_DATA_OFF (+0x80).
 * Offsets are fixed to match the AArch64 trampoline instructions. */
struct hakios_p1605_tramp_data {
    uint64_t magic;      /* +0x00: P1605_TRAMP_MAGIC */
    uint64_t hits;       /* +0x08: incremented by trampoline on BIG3 entry */
    uint64_t current_el; /* +0x10: MRS CurrentEL (0x4=EL1, 0x8=EL2) */
    uint64_t mpidr;      /* +0x18: MRS MPIDR_EL1 */
    uint64_t sctlr;      /* +0x20: MRS SCTLR_EL1 */
    uint64_t x0_in;      /* +0x28: incoming x0 from EL3 */
    uint64_t rsv0;       /* +0x30 */
    uint64_t rsv1;       /* +0x38 */
} __attribute__((aligned(64)));

_Static_assert(sizeof(struct hakios_p1605_tramp_data) == 64u, "p1605 tramp data must be 1 cache line");
_Static_assert(__builtin_offsetof(struct hakios_p1605_tramp_data, magic) == 0u, "magic offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_tramp_data, hits) == 8u, "hits offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_tramp_data, current_el) == 16u, "current_el offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_tramp_data, mpidr) == 24u, "mpidr offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_tramp_data, sctlr) == 32u, "sctlr offset");
_Static_assert(__builtin_offsetof(struct hakios_p1605_tramp_data, x0_in) == 40u, "x0_in offset");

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
    uint32_t tramp_src;
    uint32_t tramp_err;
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
    uint64_t entry_pa;        /* <4 GB trampoline PA passed to PSCI_CPU_SUSPEND64 */
    uint64_t tramp_target_pa; /* 64-bit LowResetVectorBase PA branched to by trampoline */
    uint64_t resume_idle_pa;
    uint64_t reset_handler;
    uint64_t c2_enter_ticks;
    uint64_t c2_dur_min;
    uint64_t c2_dur_sum;
    uint64_t c2_dur_max;
    uintptr_t tramp_va;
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

/* Strictly validate a <4 GB (32-bit PA) page-aligned DRAM trampoline address. */
static inline bool
p1605_tramp_pa_valid(uint64_t tramp_pa)
{
    if (tramp_pa < 0x80000000ull || tramp_pa >= 0x100000000ull)
        return false;
    return (tramp_pa & 0xfffu) == 0ull;
}

/* Emit exact 19-instruction AArch64 <4 GB trampoline at page+0x00 that logs
 * hits/CurrentEL/MPIDR_EL1/SCTLR_EL1/x0 to page+0x80, flushes cache line to
 * PoC, sets x0=0, and branches to 64-bit target_pa (LowResetVectorBase_pa). */
static inline bool
p1605_build_trampoline(uint32_t out[P1605_TRAMP_INSN_COUNT], uint64_t target_pa)
{
    if (out == NULL || target_pa == 0ull || (target_pa & 0xfffu) != 0ull)
        return false;
    uint32_t hw0 = (uint32_t)((target_pa >> 0) & 0xffffu);
    uint32_t hw1 = (uint32_t)((target_pa >> 16) & 0xffffu);
    uint32_t hw2 = (uint32_t)((target_pa >> 32) & 0xffffu);
    uint32_t hw3 = (uint32_t)((target_pa >> 48) & 0xffffu);
    out[0]  = 0x10000409u; /* adr  x9, #0x80              */
    out[1]  = 0xf940052au; /* ldr  x10, [x9, #8]  (hits)  */
    out[2]  = 0x9100054au; /* add  x10, x10, #1           */
    out[3]  = 0xf900052au; /* str  x10, [x9, #8]          */
    out[4]  = 0xd538424au; /* mrs  x10, CurrentEL         */
    out[5]  = 0xf900092au; /* str  x10, [x9, #16]         */
    out[6]  = 0xd53800aau; /* mrs  x10, MPIDR_EL1         */
    out[7]  = 0xf9000d2au; /* str  x10, [x9, #24]         */
    out[8]  = 0xd538100au; /* mrs  x10, SCTLR_EL1         */
    out[9]  = 0xf900112au; /* str  x10, [x9, #32]         */
    out[10] = 0xf9001520u; /* str  x0,  [x9, #40]         */
    out[11] = 0xd50b7e29u; /* dc   civac, x9              */
    out[12] = 0xd5033f9fu; /* dsb  sy                     */
    out[13] = 0xd2800000u; /* movz x0, #0                 */
    out[14] = 0xd2800010u | (0u << 21) | (hw0 << 5); /* movz x16, hw0, lsl #0  */
    out[15] = 0xf2800010u | (1u << 21) | (hw1 << 5); /* movk x16, hw1, lsl #16 */
    out[16] = 0xf2800010u | (2u << 21) | (hw2 << 5); /* movk x16, hw2, lsl #32 */
    out[17] = 0xf2800010u | (3u << 21) | (hw3 << 5); /* movk x16, hw3, lsl #48 */
    out[18] = 0xd61f0200u; /* br   x16                    */
    return true;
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
    uint64_t prev_tramp_hits, uint64_t cur_tramp_hits,
    uint64_t prev_fv, uint64_t cur_fv,
    uint32_t prev_late_ok, uint32_t cur_late_ok,
    uint32_t prev_inline_ok, uint32_t cur_inline_ok,
    uint32_t prev_rc_valid, uint32_t cur_rc_valid)
{
    return prev_mask != cur_mask || prev_last != cur_last ||
        prev_hits != cur_hits || prev_tramp_hits != cur_tramp_hits ||
        prev_fv != cur_fv || prev_late_ok != cur_late_ok ||
        prev_inline_ok != cur_inline_ok || prev_rc_valid != cur_rc_valid;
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
    uint64_t tramp_entry_pa, uint64_t tramp_target_pa, uint64_t low_reset_pa,
    uint64_t reset_handler, uint64_t resume_idle_pa)
{
    if (!armed || done || !mmio_ready || irq_pending)
        return false;
    if (attempts >= P1605_TRIAL_LIMIT || smc_err != 0u)
        return false;
    if (cpu_id == 0u || cpu_id >= 8u || phys_id != P1605_TARGET_BIG3_PHYS)
        return false;
    if (min_ticks == 0ull || deadline <= now || (deadline - now) < min_ticks)
        return false;
    if (!p1605_tramp_pa_valid(tramp_entry_pa))
        return false;
    if (!p1605_entry_pa_valid(tramp_target_pa, low_reset_pa))
        return false;
    if (resume_idle_pa == 0ull || reset_handler != resume_idle_pa)
        return false;
    return true;
}
#endif
