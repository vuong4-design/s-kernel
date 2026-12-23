#ifndef HAKIOS_P1605_PSCI3B2_H
#define HAKIOS_P1605_PSCI3B2_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* P1605 Phase 3B-2 (Step 2 / v6): All 4 BIG cores (BIG0..BIG3, MPIDR 0x100..0x103)
 * continuous core-only C2 powerdown (0x00010000) + per-core wake-bridge/GICv2
 * restore + per-core <4 GB trampoline telemetry + global circuit breaker.
 *
 * Verified silicon facts from CI #46/#47/#48 (putty-Ci48.log):
 * - 48/48 continuous BIG3 C2 cycles passed with 0 errors, 0 timeouts, 0 retries,
 *   229/229 PMU samples at 0x880000 (229.3 s C2 residency, max 65.5 s single
 *   sleep), and BIG3 active in 46/49 post-C2 multi-frame render windows.
 * - Samsung Exynos 9810 register map verified from stock kernel
 *   (flexpmu_cal_cpu_exynos9810.h & flexpmu_cal_powermode_exynos9810.h):
 *   - BIG0..BIG3 (MPIDR 0x100..0x103, slot 0..3):
 *     - CPU_INFORM[4..7]: 0x14060000 + 0x0870 + 4*slot (0x0870..0x087c), C2 = 1
 *     - GRP2_INTR_BID_ENABLE (0x14070200), GRP1/2_UPEND/CLEAR, PMU_EVT_GRP2
 *       (0x14067f08): bit (1u << slot) for slot 0..3 (bits 4..7 are LITTLE, untouched)
 *
 * Hard safety invariants:
 * - Target strictly BIG0..BIG3 (phys_id 0x100..0x103, logical cpu_id != 0):
 *   NEVER cpu 0, NEVER LITTLE A55 (0x000..0x003).
 * - Whitelist ONLY core-level C2 (0x00010000u) + CPU_INFORM_C2 (1). NEVER
 *   cluster powerdown (CPD = 2 / 0x01010000 / MAILBOX_APM2AP bit 24), NEVER
 *   system suspend, NEVER CPU_OFF (sleep_cores=1 stays permanently blocked).
 * - Atomic spinlock protects shared GRP2_INTR_BID_ENABLE / PMU_EVT_GRP2 RMW
 *   across all 4 BIG cores; per-core state & trampoline telemetry occupy
 *   separate 64-byte cache lines (zero false sharing, zero MMU-off races).
 * - Global circuit breaker trips permanently (tripped=1, done=1, armed=0) on
 *   ANY smc_err != 0 or 3 s wakeup timeout on ANY BIG core. */
#define P1605_TRAMP_MAGIC 0x503136303554524DULL /* "P1605TRM" */

enum {
    P1605_TARGET_BIG0_PHYS = 0x100u,
    P1605_TARGET_BIG3_PHYS = 0x103u,
    P1605_BIG_CORES = 4u,
    P1605_PSCI_CPU_SUSPEND64 = 0xc4000001u,
    P1605_PSCI_AFFINITY_INFO64 = 0xc4000004u,
    P1605_STATE_CORE_C2 = 0x00010000u,
    P1605_TRIAL_LIMIT = 0u, /* 0 = continuous BIG0..3 C2 mode with circuit breaker */
    P1605_MIN_IDLE_MS = 5u,
    P1605_BIG3_BIT = (1u << 3),
    P1605_CPU_INFORM_C2 = 1u,
    P1605_LATE_LOG_LIMIT = 5u,
    P1605_LATE_POLL_DIV = 5u,
    P1605_WAKE_RETRY1_MS = 500u,
    P1605_WAKE_RETRY2_MS = 1500u,
    P1605_WAKE_TIMEOUT_MS = 3000u,
    P1605_STRESS_LOG_PERIOD_S = 30u,
    P1605_MAX_CONSEC_ABORTS = 3u,
    P1605_ABORT_LOG_LIMIT = 8u,
    P1605_P152_BLIND = 4u, /* matches P152_BLIND in hakios.p152_policy.h */
    P1605_RC_OK = 0u,
    P1605_RC_TRANSIENT_ABORT = 1u,
    P1605_RC_FATAL = 2u,

    /* <4 GB trampoline page layout & formally carved EXYNOS9810_MEM_PSCI_TRAMP
     * (0xD7FF0000-0xD8000000 in socs/exynos9810/include/hakios.exynos9810_mem.h):
     * +0x00..+0x53: 21-instruction AArch64 trampoline (84 bytes)
     * +0x80..+0x17f: 4 x 64-byte per-BIG-core telemetry blocks (slot 0..3) */
    P1605_TRAMP_RESERVED_PA = 0xD7FF0000u,
    P1605_TRAMP_RESERVED_END = 0xD8000000u,
    P1605_TRAMP_DATA_OFF = 0x80u,
    P1605_TRAMP_SLOT_STRIDE = 0x40u,
    P1605_TRAMP_INSN_COUNT = 21u,

    /* Exynos 9810 PMU / INTR_BID MMIO */
    P1605_PMU_BASE_PA = 0x14060000u,
    P1605_CPU_INFORM_BIG0_OFF = 0x0870u,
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

    /* Warm-reset resume diagnostic stages (read/mark only, BIG3) */
    P1605_STAGE_RESET_VEC = 1u,
    P1605_STAGE_RESUME_IDLE = 2u,
    P1605_STAGE_POST_MMU = 3u,
    P1605_STAGE_ARM_INIT_IDLE = 4u,
    P1605_STAGE_PRE_IDLE_EXIT = 5u,
    P1605_STAGE_IDLE_EXIT_ENTRY = 6u,
    P1605_STAGE_IDLE_EXIT_DONE = 7u
};

/* 64-byte per-core telemetry block at tramp_pa + 0x80 + slot * 0x40 (slot 0..3).
 * Offsets are fixed to match the 21-instruction AArch64 trampoline. */
struct hakios_p1605_tramp_data {
    uint64_t magic;      /* +0x00: P1605_TRAMP_MAGIC */
    uint64_t hits;       /* +0x08: incremented by trampoline on core's entry */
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
 * ONLY while armed == 1 during a P1605 C2 cycle. Offsets are fixed for start.s. */
struct hakios_p1605_resume_trace {
    uint32_t armed;        /* +0x00 */
    uint32_t stage_mask;   /* +0x04 */
    uint32_t last_stage;   /* +0x08 */
    uint32_t reset_hits;   /* +0x0c */
    uint64_t mpidr;        /* +0x10 */
    uint64_t x21_pa;       /* +0x18 */
    uint64_t handler_pa;   /* +0x20 */
    uint64_t sctlr_post;   /* +0x28 */
    uint64_t sp_el1_entry; /* +0x30 */
    uint64_t reserved;     /* +0x38 */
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

/* Per-BIG-core isolated state (64-byte cache-line aligned to prevent false
 * sharing and cross-core CleanPoC_DcacheRegion clobbering). */
struct hakios_p1605_core_state {
    uint32_t in_c2;
    uint32_t wake_bridge_active;
    uint32_t timed_out;
    uint32_t cpu_id;
    uint32_t phys_id;
    uint32_t reset_match;
    uint32_t attempts;
    uint32_t resume_reset_ok;
    uint32_t resume_inline_ok;
    uint32_t late_reset_ok;
    uint32_t smc_err;
    uint32_t rc_valid;
    int32_t last_rc;
    uint32_t smc_aborts;
    uint32_t consec_aborts;
    int32_t last_abort_rc;
    uint32_t sgi_sent;
    uint32_t sup_woke_seq;
    uint32_t wake_natural;
    uint32_t wake_timer_sgi;
    uint32_t wake_unpark_sgi;
    uint32_t wake_retry_sgi;
    uint32_t want_dropped_in_c2;
    uint32_t pmu_samples;
    uint32_t pmu_off_samples;
    uint32_t cpu_inform_before;
    uint32_t cpu_inform_after;
    uint32_t cpu_inform_t6;
    uint32_t pmu_cfg_before;
    uint32_t pmu_cfg_last;
    uint32_t pmu_stat_before;
    uint32_t pmu_stat_last;
    uint32_t pmu_stat_t6;
    uint32_t pmu_stat_after;
    uint32_t gic_saved;
    uint32_t gic_target;
    uint32_t gic_drv_target;
    uint32_t gic_isen0;
    uint32_t gic_spendsgi0;
    uint32_t gicc_ctlr;
    uint32_t gicc_pmr;
    uint32_t gicc_bpr;
    uint32_t gic_iprio[8];
    int64_t aff_on_trip;
    uint64_t c2_deadline;
    uint64_t c2_enter_ticks;
    uint64_t c2_dur_min;
    uint64_t c2_dur_sum;
    uint64_t c2_dur_max;
    uint64_t reset_handler;
    uint32_t wake_irq_pending;
    uint32_t wake_irq_sgi;
    uint32_t wake_irq_ppi;
    uint32_t wake_irq_spi;
    uint32_t wake_irq_last;
    uint32_t wake_intid[4];
    uint32_t wake_intid_cnt[4];
    uint32_t timer_mig_ok;
    uint32_t timer_mig_moved;
    uint32_t timer_mig_early;
    uint32_t timer_mig_local;
    uint32_t timer_mig_empty;
    uint32_t spi_moved;
} __attribute__((aligned(64)));

_Static_assert((sizeof(struct hakios_p1605_core_state) % 64u) == 0u,
    "per-core state must be a multiple of 64-byte cache line");

struct hakios_p1605_3b2_state {
    uint32_t armed;
    uint32_t done;
    uint32_t tripped;
    uint32_t trip_slot;
    volatile uint32_t bridge_lock;
    uint32_t mmio_ready;
    uint32_t mmio_err;
    uint32_t tramp_src;
    uint32_t tramp_err;
    uint32_t tramp_corrupt;
    uint32_t meta_logged;
    uint32_t logged;
    uint32_t bid_en_before;
    uint32_t bid_en_after;
    uint32_t pmu_evt_before;
    uint32_t pmu_evt_after;
    uint32_t bid_g1en_t6;
    uint32_t bid_g2en_t6;
    uint32_t bid_g1up_t6;
    uint32_t bid_g2up_t6;
    uint32_t pmu_noncpu_last;
    uint32_t pmu_all4_samples;
    uint32_t pmu_all4_off_samples;
    uint32_t pmu_disp_off_all4_samples;
    uint32_t pmu_disp_off_all4_off_samples;
    uint64_t min_ticks;
    uint64_t wake_retry1_ticks;
    uint64_t wake_retry2_ticks;
    uint64_t wake_timeout_ticks;
    uint64_t entry_pa;        /* <4 GB trampoline PA passed to PSCI_CPU_SUSPEND64 */
    uint64_t tramp_target_pa; /* 64-bit LowResetVectorBase PA branched to by trampoline */
    uint64_t resume_idle_pa;
    uintptr_t tramp_va;
    uintptr_t pmu_base_va;
    uintptr_t pmu_evt_va;
    uintptr_t intr_bid_va;
    uintptr_t gicd_va;
    uintptr_t gicc_va;
    struct hakios_p1605_core_state cores[P1605_BIG_CORES];
};

/* P1605-v8/v9: First-time MMIO/trampoline setup waits for screen-ON boot settle
 * (display_requested_on == 1). Once initialized, allow core-only C2 on parked
 * BIG cores during BOTH screen-ON (1) and screen-OFF (0) idle, as well as
 * thermal-throttled upper BIG slots (BIG2..3 at L2/L3, BIG1..3 at L4). */
enum {
    P1606_GPU_DVS_FLOOR_UV = 700000u,  /* 700 mV floor (+100 mV over 600 mV APM @ 260 MHz) */
    P1606_GPU_DVS_MARGIN_UV = 37500u,  /* +37.5 mV safety margin over Samsung APM table */
    P1606_GPU_DVS_MIN_APM_UV = 550000u,
    P1606_GPU_DVS_MAX_APM_UV = 900000u,
    P1606_GPU_DVS_MIN_VSEL = 0x40u     /* 300 + 64 * 6.25 = 700 mV */
};

static inline bool
p1606_gpu_dvs_uv_valid(uint32_t apm_uv)
{
    return apm_uv >= (uint32_t)P1606_GPU_DVS_MIN_APM_UV &&
           apm_uv <= (uint32_t)P1606_GPU_DVS_MAX_APM_UV &&
           (apm_uv + (uint32_t)P1606_GPU_DVS_MARGIN_UV) <= 950000u;
}

static inline uint8_t
p1606_gpu_dvs_vsel(uint32_t apm_uv)
{
    uint32_t uv = apm_uv + (uint32_t)P1606_GPU_DVS_MARGIN_UV;
    if (uv < (uint32_t)P1606_GPU_DVS_FLOOR_UV)
        uv = (uint32_t)P1606_GPU_DVS_FLOOR_UV;
    if (uv > 950000u)
        uv = 950000u;
    uint32_t vsel = (uv - 300000u + 6249u) / 6250u;
    if (vsel < (uint32_t)P1606_GPU_DVS_MIN_VSEL)
        vsel = (uint32_t)P1606_GPU_DVS_MIN_VSEL;
    if (vsel > 0x68u)
        vsel = 0x68u;
    return (uint8_t)vsel;
}

/* Thermal BIG recommended-core cap using P1592's hysteresis-protected ladder:
 * L0/L1 (<75 C): 4 BIG; L2/L3 (75..84 C): 2 BIG (BIG2..3 enter C2);
 * L4 (>=85 C): 1 BIG (BIG1..3 enter C2). */
static inline uint32_t
p1606_therm_big_core_cap(unsigned therm_level, uint32_t all_big_cores)
{
    if (all_big_cores == 0u)
        return 0u;
    if (therm_level >= 4u)
        return (all_big_cores > 1u) ? 1u : all_big_cores;
    if (therm_level >= 2u)
        return (all_big_cores > 2u) ? 2u : all_big_cores;
    return all_big_cores;
}

/* P1605-v10: First-time init still waits for P152_NORMAL (p152_ready == true)
 * so boot settle is untouched. Once MMIO/trampoline is initialized, keep BIG
 * core-only C2 eligible across WARM/HOT/RISING/CRITICAL thermal states so
 * thermally capped BIG slots (BIG2..3 at L2/L3, BIG1..3 at L4) actually enter
 * hardware C2 while hot, failing closed only if TMU is P152_BLIND. */
static inline bool
p1605_p152_c2_ready(bool p152_ready, unsigned p152_state, bool mmio_ready)
{
    if (p152_ready)
        return true;
    return mmio_ready && p152_state != (unsigned)P1605_P152_BLIND;
}

/* P1605-v10: Classify inline PSCI_CPU_SUSPEND64 SMC return values.
 * - rc == 0: benign early wakeup (inline_ok).
 * - Standard ARM DEN0022 PSCI error codes (-1..-9): immediate fatal trip.
 * - Non-standard vendor EL3 inline-abort (e.g. Exynos 9810 0xC0220000):
 *   bounded transient abort (fall back to WFI for this cycle), escalating to
 *   fatal trip once consec_aborts_after reaches P1605_MAX_CONSEC_ABORTS (3). */
static inline uint32_t
p1605_smc_rc_action(int32_t rc, uint32_t consec_aborts_after)
{
    if (rc == 0)
        return (uint32_t)P1605_RC_OK;
    if (rc <= -1 && rc >= -9)
        return (uint32_t)P1605_RC_FATAL;
    if (consec_aborts_after >= (uint32_t)P1605_MAX_CONSEC_ABORTS)
        return (uint32_t)P1605_RC_FATAL;
    return (uint32_t)P1605_RC_TRANSIENT_ABORT;
}

/* P1605-v11 (Optimization A): Record the very first acknowledged GIC INTID on
 * a BIG core right after C2 exit (SGI <16, PPI 16..31, SPI >=32) into a small
 * 4-slot histogram so live silicon reveals exact wakeup sources (e.g. BIG2). */
static inline void
p1605_record_wake_irq(struct hakios_p1605_core_state *cs, uint32_t intid)
{
    if (cs == NULL)
        return;
    cs->wake_irq_last = intid;
    if (intid < 16u)
        cs->wake_irq_sgi++;
    else if (intid < 32u)
        cs->wake_irq_ppi++;
    else
        cs->wake_irq_spi++;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (cs->wake_intid_cnt[i] > 0u && cs->wake_intid[i] == intid) {
            cs->wake_intid_cnt[i]++;
            return;
        }
        if (cs->wake_intid_cnt[i] == 0u) {
            cs->wake_intid[i] = intid;
            cs->wake_intid_cnt[i] = 1u;
            return;
        }
    }
}

/* P1605-v12: Record timer_queue_migrate() outcome on an armed BIG core
 * before C2 entry so PPI 27 timer-wakeup elimination is observable live.
 * >0: migrated N timers to master_cpu; 0: local deadline earlier than
 * master_cpu; -3: TIMER_CALL_LOCAL present; -1/-2/-4: queue empty/skip. */
static inline void
p1605_record_timer_mig(struct hakios_p1605_core_state *cs, int mig_rc)
{
    if (cs == NULL)
        return;
    if (mig_rc > 0) {
        cs->timer_mig_ok++;
        cs->timer_mig_moved += (uint32_t)mig_rc;
    } else if (mig_rc == 0) {
        cs->timer_mig_early++;
    } else if (mig_rc == -3) {
        cs->timer_mig_local++;
    } else {
        cs->timer_mig_empty++;
    }
}

/* P1606-B (Optimization B): Active thermal bus relief for warm non-touch
 * sustained workloads (e.g. Safari YouTube video playback at >=75 C / L2+).
 * Steps MIF 1794 -> 1014 MHz (600 mV, 16.2 GB/s) and INT 534 -> 336 MHz
 * (656 mV, well above 178 MHz ECT MINLOCK), leaving FSYS0 untouched at 336 MHz
 * (so routine UFS I/O and 5 s var-flush never wake P1606-B) and DISP untouched
 * at 400 MHz (0 underrun risk). Strictly obeys ECT MINLOCK ordering (MIF down
 * while INT == 534 MHz; INT -> 534 MHz before MIF -> 1794 MHz). */
enum {
    P1606_BUS_MIF_KHZ = 1014000u,
    P1606_BUS_INT_KHZ = 336000u,
    P1606_BUS_FSYS0_KHZ = 336000u,
    P1606_BUS_DISP_KHZ = 400000u,
    P1606_BUS_QUIET_WINDOWS = 2u,
    P1606_BUS_LOG_LIMIT = 8u,
    P1606_BIG_CAP_L2_KHZ = 858000u, /* active thermal non-touch BIG cap at L2 (75..79 C) */
    P1606_BIG_CAP_L3_KHZ = 741000u, /* active thermal non-touch BIG cap at L3 (80..84 C) */
    P1606_LIT_CAP_L2_KHZ = 715000u, /* active thermal non-touch LITTLE cap at L2 (75..79 C) */
    P1606_LIT_CAP_L3_KHZ = 598000u  /* active thermal non-touch LITTLE cap at L3+ (>=80 C) */
};

struct p1606_active_bus_state {
    bool scaled;
    bool fault;
    uint32_t quiet_windows;
    uint32_t enters;
    uint32_t wakes;
    int last_err;
    uint32_t mif_khz;
    uint32_t int_khz;
    uint32_t fsys0_khz;
};

static inline bool
p1606_active_bus_eligible(bool start_done, bool acpm_clean, bool static_bus_scaled,
    bool any_fault, unsigned therm_level, uint32_t fingers,
    int display_requested_on, bool ufs_busy_on_enter)
{
    if (!start_done || !acpm_clean || static_bus_scaled || any_fault)
        return false;
    if (display_requested_on != 1 || fingers != 0u || ufs_busy_on_enter)
        return false;
    return therm_level >= 2u;
}

/* Returns: 0 = no-op, 1 = enter active thermal bus relief, 2 = restore awake. */
static inline uint32_t
p1606_active_bus_eval(struct p1606_active_bus_state *st, bool eligible, bool force_wake)
{
    if (st == NULL)
        return 0u;
    if (st->fault) {
        st->quiet_windows = 0u;
        return st->scaled ? 2u : 0u;
    }
    if (force_wake || !eligible) {
        st->quiet_windows = 0u;
        return st->scaled ? 2u : 0u;
    }
    if (st->scaled)
        return 0u;
    if (st->quiet_windows < (uint32_t)P1606_BUS_QUIET_WINDOWS)
        st->quiet_windows++;
    return (st->quiet_windows >= (uint32_t)P1606_BUS_QUIET_WINDOWS) ? 1u : 0u;
}

/* P1606-C: Active thermal non-touch BIG frequency ceiling paired with
 * P1606-B. Lowers BIG ceiling from 1066->858 MHz at L2 (75..79 C, proven
 * smooth for 24 fps video in CI #53) and 858->741 MHz at L3 (80..84 C)
 * while P1606-B is scaled with no touch; lifts immediately on any touch
 * or wake request, and leaves L4 (650 MHz) strictly to P1592. */
static inline uint32_t
p1606_active_big_cap_khz(bool bus_active, unsigned therm_level,
    uint32_t fingers, bool touch_held, bool wake_req)
{
    if (!bus_active || wake_req || fingers != 0u || touch_held)
        return 0u;
    if (therm_level == 2u)
        return (uint32_t)P1606_BIG_CAP_L2_KHZ;
    if (therm_level == 3u)
        return (uint32_t)P1606_BIG_CAP_L3_KHZ;
    return 0u;
}

/* P1606-C (LITTLE): Active thermal non-touch LITTLE frequency ceiling paired
 * with P1606-B. Prevents LITTLE from climbing to 949..1053 MHz once BIG is
 * capped at 858 MHz (observed in CI #56), capping LITTLE at 715 MHz (L2) and
 * 598 MHz (L3+, safely >= 598 MHz attainable floor). Lifts immediately on
 * touch, wake_req, or P1533 UFS activity. */
static inline uint32_t
p1606_active_lit_cap_khz(bool bus_active, unsigned therm_level,
    uint32_t fingers, bool touch_held, bool wake_req, bool ufs_busy)
{
    if (!bus_active || wake_req || fingers != 0u || touch_held || ufs_busy)
        return 0u;
    if (therm_level == 2u)
        return (uint32_t)P1606_LIT_CAP_L2_KHZ;
    if (therm_level >= 3u)
        return (uint32_t)P1606_LIT_CAP_L3_KHZ;
    return 0u;
}

static inline uint32_t
p1605_want_big_c2_mask(bool p152_ready, bool big_parked, uint32_t active_big_cores,
    uint32_t cpu_exit_mask, int display_requested_on, bool mmio_ready)
{
    if (!p152_ready || cpu_exit_mask != 0u)
        return 0u;
    if (display_requested_on != 1 && display_requested_on != 0)
        return 0u;
    if (!mmio_ready && display_requested_on != 1)
        return 0u;
    if (big_parked || active_big_cores == 0u)
        return 0xfu;
    if (active_big_cores >= P1605_BIG_CORES)
        return 0u;
    return 0xfu & ~((1u << active_big_cores) - 1u);
}

static inline bool
p1605_want_big_c2(bool p152_ready, bool big_parked, uint32_t cpu_exit_mask,
    int display_requested_on, bool mmio_ready)
{
    return p1605_want_big_c2_mask(p152_ready, big_parked,
        big_parked ? 0u : P1605_BIG_CORES, cpu_exit_mask,
        display_requested_on, mmio_ready) != 0u;
}

static inline int
p1605_big_core_slot(uint32_t phys_id)
{
    if (phys_id < P1605_TARGET_BIG0_PHYS || phys_id > P1605_TARGET_BIG3_PHYS)
        return -1;
    return (int)(phys_id - P1605_TARGET_BIG0_PHYS);
}

static inline uint32_t
p1605_big_slot_bit(uint32_t slot)
{
    return (slot < P1605_BIG_CORES) ? (1u << slot) : 0u;
}

static inline uint32_t
p1605_big_slot_cpu_inform_off(uint32_t slot)
{
    return P1605_CPU_INFORM_BIG0_OFF + (slot * 4u);
}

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

/* Strictly validate that a low-DRAM fallback range matches the compile-time
 * reserved EXYNOS9810_MEM_PSCI_TRAMP slot from hakios.exynos9810_mem.h. */
static inline bool
p1605_tramp_reserved_valid(uint64_t pa, uint64_t end)
{
    if (!p1605_tramp_pa_valid(pa))
        return false;
    if (pa != (uint64_t)P1605_TRAMP_RESERVED_PA || end != (uint64_t)P1605_TRAMP_RESERVED_END)
        return false;
    return end > pa && (end - pa) >= 0x1000ull;
}

/* Emit exact 21-instruction multi-core-safe AArch64 <4 GB trampoline at
 * page+0x00. Each BIG core (slot = MPIDR_EL1 & 3) writes ONLY to its private
 * 64-byte cache line at page + 0x80 + slot * 0x40, flushes it to PoC, sets
 * x0=0 (sanitizing EL3's non-zero x0), and branches to 64-bit target_pa. */
static inline bool
p1605_build_trampoline(uint32_t out[P1605_TRAMP_INSN_COUNT], uint64_t target_pa)
{
    if (out == NULL || target_pa == 0ull || (target_pa & 0xfffu) != 0ull)
        return false;
    uint32_t hw0 = (uint32_t)((target_pa >> 0) & 0xffffu);
    uint32_t hw1 = (uint32_t)((target_pa >> 16) & 0xffffu);
    uint32_t hw2 = (uint32_t)((target_pa >> 32) & 0xffffu);
    uint32_t hw3 = (uint32_t)((target_pa >> 48) & 0xffffu);
    out[0]  = 0xd53800abu; /* mrs  x11, MPIDR_EL1                   */
    out[1]  = 0x9240056cu; /* and  x12, x11, #3       (slot 0..3)   */
    out[2]  = 0x100003c9u; /* adr  x9,  #0x78         (+0x08->0x80) */
    out[3]  = 0x8b0c1929u; /* add  x9,  x9, x12, lsl #6 (+slot*64)  */
    out[4]  = 0xf940052au; /* ldr  x10, [x9, #8]      (hits)        */
    out[5]  = 0x9100054au; /* add  x10, x10, #1                     */
    out[6]  = 0xf900052au; /* str  x10, [x9, #8]                    */
    out[7]  = 0xd538424au; /* mrs  x10, CurrentEL                   */
    out[8]  = 0xf900092au; /* str  x10, [x9, #16]                   */
    out[9]  = 0xf9000d2bu; /* str  x11, [x9, #24]     (MPIDR_EL1)   */
    out[10] = 0xd538100au; /* mrs  x10, SCTLR_EL1                   */
    out[11] = 0xf900112au; /* str  x10, [x9, #32]                   */
    out[12] = 0xf9001520u; /* str  x0,  [x9, #40]     (x0_in)       */
    out[13] = 0xd50b7e29u; /* dc   civac, x9                        */
    out[14] = 0xd5033f9fu; /* dsb  sy                               */
    out[15] = 0xd2800000u; /* movz x0, #0                           */
    out[16] = 0xd2800010u | (0u << 21) | (hw0 << 5); /* movz x16, hw0, lsl #0  */
    out[17] = 0xf2800010u | (1u << 21) | (hw1 << 5); /* movk x16, hw1, lsl #16 */
    out[18] = 0xf2800010u | (2u << 21) | (hw2 << 5); /* movk x16, hw2, lsl #32 */
    out[19] = 0xf2800010u | (3u << 21) | (hw3 << 5); /* movk x16, hw3, lsl #48 */
    out[20] = 0xd61f0200u; /* br   x16                              */
    return true;
}

/* Restore ONLY `bit_mask` to the value saved in `initial_reg`, leaving all
 * other bits of `current_reg` intact. */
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
 * (instantiated independently per BIG core slot 0..3). */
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

/* Strictly admit ONLY BIG0..BIG3 (MPIDR 0x100..0x103, cpu_id 1..7, never cpu 0,
 * never LITTLE 0x000..0x003), with <4 GB trampoline PA and verified reset_handler. */
static inline bool
p1605_big_c2_admit(bool armed, uint32_t cpu_id, uint32_t phys_id,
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
    if (cpu_id == 0u || cpu_id >= 8u || p1605_big_core_slot(phys_id) < 0)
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
