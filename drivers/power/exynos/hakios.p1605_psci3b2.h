#ifndef HAKIOS_P1605_PSCI3B2_H
#define HAKIOS_P1605_PSCI3B2_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* P1605 Phase 3B-2 (Step 1 / v5): Continuous BIG3-only C2 core powerdown
 * stress test with automatic circuit breaker and real IRQ/timer/unpark wakeup.
 *
 * Verified silicon facts from CI #46 & CI #47 (putty_Ci47.log):
 * - CPU_INFORM_C2 (1) at 0x1406087c + core13_off/on physically powers BIG3 OFF
 *   (CLUSTER1_CPU3_STATUS = 0x880000) and back ON (0x100f0f).
 * - <4 GB trampoline page (0xd7fff000, src=2) + movz x0, #0 (sanitizing
 *   Samsung EL3's non-zero x0=0xbffff024 at EL1) passed 3/3 warm-reset resumes
 *   (mask=0xfe, last=7, fault=0, BIG3 back on cpus 0x78 in 4/4 render windows).
 *
 * P1605-v5 (Step 1) changes:
 * - Remove the 3-trial cap on BIG3 (P1605_TRIAL_LIMIT = 0 -> continuous mode)
 *   while keeping all hard safety invariants (BIG3 0x103 only, C2 0x00010000
 *   only, never LITTLE, never cpu 0, never cluster powerdown, never CPU_OFF).
 * - Replace 1-second forced SGI nudging with natural sleep + fast 20-40 ms
 *   software broadcast-timer (for BIG3's local rtcPop when VTIMER is powered
 *   off) + unpark wakeup + 3 s wake-watchdog circuit breaker (tripped=1,
 *   done=1 permanently on any smc_err != 0 or 3 s wakeup timeout).
 * - Save and bit-exact restore BIG3 banked GIC-400 state (IPRIORITYR0..7,
 *   ISENABLER0, GICC_PMR, GICC_BPR) on every warm-reset resume. */
#define P1605_TRAMP_MAGIC 0x503136303554524DULL /* "P1605TRM" */

enum {
    P1605_TARGET_BIG3_PHYS = 0x103u,
    P1605_PSCI_CPU_SUSPEND64 = 0xc4000001u,
    P1605_PSCI_AFFINITY_INFO64 = 0xc4000004u,
    P1605_STATE_CORE_C2 = 0x00010000u,
    P1605_TRIAL_LIMIT = 0u, /* 0 = continuous BIG3 stress mode with circuit breaker */
    P1605_MIN_IDLE_MS = 5u,
    P1605_BIG3_BIT = (1u << 3),
    P1605_CPU_INFORM_C2 = 1u,
    P1605_LATE_LOG_LIMIT = 5u,
    P1605_LATE_POLL_DIV = 5u,
    P1605_WAKE_RETRY1_MS = 500u,
    P1605_WAKE_RETRY2_MS = 1500u,
    P1605_WAKE_TIMEOUT_MS = 3000u,
    P1605_STRESS_LOG_PERIOD_S = 30u,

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

    /* Legacy 1 s supervisor action bitmask (kept for unit-test compatibility) */
    P1605_SUP_NOOP = 0u,
    P1605_SUP_SAMPLE = (1u << 0),
    P1605_SUP_SEND_SGI = (1u << 1),
    P1605_SUP_TIMEOUT = (1u << 2),
    P1605_SUP_DISARM_IDLE_LIMIT = (1u << 3),

    /* Fast-loop broadcast-timer / unpark / wake-watchdog action bitmask */
    P1605_WAKE_NOOP = 0u,
    P1605_WAKE_UNPARK_SGI = (1u << 0),
    P1605_WAKE_TIMER_SGI = (1u << 1),
    P1605_WAKE_RETRY_SGI = (1u << 2),
    P1605_WAKE_TRIP_TIMEOUT = (1u << 3),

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

/* Pure wake-watchdog state (ABA-safe via monotonic c2 sequence number). */
struct hakios_p1605_wake_watch {
    uint32_t active;
    uint32_t seq;
    uint32_t retries;
    uint64_t req_ticks;
};

struct hakios_p1605_3b2_state {
    uint32_t armed;
    uint32_t done;
    uint32_t tripped;
    uint32_t in_c2;
    uint32_t wake_bridge_active;
    uint32_t mmio_ready;
    uint32_t mmio_err;
    uint32_t tramp_src;
    uint32_t tramp_err;
    uint32_t meta_logged;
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
    uint32_t sup_woke_seq;
    uint32_t wake_natural;
    uint32_t wake_timer_sgi;
    uint32_t wake_unpark_sgi;
    uint32_t wake_retry_sgi;
    uint32_t pmu_samples;
    uint32_t pmu_off_samples;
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
    uint32_t big3_gic_saved;
    uint32_t big3_gic_target;
    uint32_t big3_gic_isen0;
    uint32_t big3_gic_spendsgi0;
    uint32_t big3_gicc_ctlr;
    uint32_t big3_gicc_pmr;
    uint32_t big3_gicc_bpr;
    uint32_t big3_gic_iprio[8];
    uint32_t gic_drv_target;
    int64_t aff_in_c2;
    uint64_t min_ticks;
    uint64_t wake_retry1_ticks;
    uint64_t wake_retry2_ticks;
    uint64_t wake_timeout_ticks;
    uint64_t c2_deadline;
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

/* Pure fast-loop broadcast-timer + unpark wakeup + 3 s wake-watchdog step
 * for P1605-v5 continuous BIG3 stress mode.
 * - While want == true and now < deadline (or deadline == ~0ULL): sends NO SGI
 *   so BIG3 stays genuinely powered OFF until a real XNU SGI/IPI, local rtcPop
 *   expiry, or touch/unpark arrives.
 * - ABA-safe via monotonic `cur_seq`: a new sleep resets any prior watch cleanly.
 * - If BIG3 stays in_c2 with the same `cur_seq` after a wakeup SGI, retries at
 *   500 ms and 1500 ms, then trips the permanent circuit breaker at 3000 ms. */
static inline uint32_t
p1605_fast_wake_step(bool want, bool mmio_ready, bool tripped,
    bool in_c2, uint32_t cur_seq, uint64_t now, uint64_t deadline,
    uint64_t retry1_ticks, uint64_t retry2_ticks, uint64_t timeout_ticks,
    struct hakios_p1605_wake_watch *w, bool *arm_out)
{
    if (arm_out)
        *arm_out = (want && mmio_ready && !tripped);

    if (!mmio_ready || tripped || w == NULL) {
        if (w != NULL) {
            w->active = 0u;
            w->seq = 0u;
            w->retries = 0u;
            w->req_ticks = 0ull;
        }
        return P1605_WAKE_NOOP;
    }

    if (!in_c2) {
        w->active = 0u;
        w->seq = 0u;
        w->retries = 0u;
        w->req_ticks = 0ull;
        return P1605_WAKE_NOOP;
    }

    if (w->active && w->seq != cur_seq) {
        w->active = 0u;
        w->retries = 0u;
        w->req_ticks = 0ull;
    }

    if (!w->active) {
        bool need_unpark = !want;
        bool need_timer = (deadline != 0ull && deadline != ~0ULL && now >= deadline);
        if (!need_unpark && !need_timer)
            return P1605_WAKE_NOOP;
        w->active = 1u;
        w->seq = cur_seq;
        w->retries = 0u;
        w->req_ticks = now;
        return need_unpark ? P1605_WAKE_UNPARK_SGI : P1605_WAKE_TIMER_SGI;
    }

    uint64_t dt = (now >= w->req_ticks) ? (now - w->req_ticks) : 0ull;
    if (timeout_ticks > 0ull && dt >= timeout_ticks)
        return P1605_WAKE_TRIP_TIMEOUT;
    if (w->retries == 0u && retry1_ticks > 0ull && dt >= retry1_ticks) {
        w->retries = 1u;
        return P1605_WAKE_RETRY_SGI;
    }
    if (w->retries == 1u && retry2_ticks > 0ull && dt >= retry2_ticks) {
        w->retries = 2u;
        return P1605_WAKE_RETRY_SGI;
    }
    return P1605_WAKE_NOOP;
}

/* Legacy bounded 1 s supervisor step (kept for regression tests). */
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
    bool done_or_tripped, bool mmio_ready, bool irq_pending,
    uint32_t attempts, uint32_t trial_limit, uint32_t smc_err,
    uint64_t now, uint64_t deadline, uint64_t min_ticks,
    uint64_t tramp_entry_pa, uint64_t tramp_target_pa, uint64_t low_reset_pa,
    uint64_t reset_handler, uint64_t resume_idle_pa)
{
    if (!armed || done_or_tripped || !mmio_ready || irq_pending)
        return false;
    if ((trial_limit != 0u && attempts >= trial_limit) || smc_err != 0u)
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
