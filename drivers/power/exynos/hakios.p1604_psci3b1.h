#ifndef HAKIOS_P1604_PSCI3B1_H
#define HAKIOS_P1604_PSCI3B1_H
#include <stdbool.h>
#include <stdint.h>

/* P1604-v2 Phase 3B-1: Strictly bounded, zero-context-loss PSCI CPU_SUSPEND64
 * standby/retention (StateType == 0) probe on single BIG3 core (MPIDR 0x103)
 * plus GICv2-safe read-only capture of warm-reset vector & EL1 architectural
 * state needed to qualify Phase 3B-2 (C2 0x00010000 powerdown).
 *
 * Hard safety invariants:
 * - Target strictly BIG3 (phys_id == 0x103, logical cpu_id != 0): never core 0,
 *   never LITTLE A55 (0x000..0x003), never BIG0..2.
 * - Whitelist ONLY StateType == 0 standby/retention (0x00000000 core,
 *   0x01000000 cluster). Bit 16 (StateType == 1 powerdown) is ALWAYS refused.
 * - Exynos 9810 uses GICv2 (GIC-400, MMIO GICC_*), NOT GICv3 ICC_*_EL1 system
 *   registers; NEVER execute MRS on ICC_*_EL1 (which traps ESR 0x02000000).
 * - Bounded: at most 3 core-standby trials + 1 cluster-standby trial, then
 *   permanently disarmed (done = 1) with zero ongoing overhead. */
enum {
    P1604_TARGET_BIG3_PHYS = 0x103u,
    P1604_PSCI_CPU_SUSPEND64 = 0xc4000001u,
    P1604_STATE_CORE_STANDBY = 0x00000000u,
    P1604_STATE_CLUSTER_STANDBY = 0x01000000u,
    P1604_PROBE_A_LIMIT = 3u,
    P1604_PROBE_B_LIMIT = 1u,
    P1604_MIN_IDLE_MS = 5u
};

struct hakios_p1604_3b1_state {
    uint32_t armed;
    uint32_t done;
    uint32_t meta_captured;
    uint32_t meta_logged;
    uint32_t first_logged;
    uint32_t logged;
    uint32_t big3_cpu;
    uint32_t big3_phys;
    uint32_t reset_match;
    uint32_t gic_sysreg;
    uint32_t core_attempts;
    uint32_t core_ok;
    uint32_t core_err;
    int32_t core_last_rc;
    uint32_t clus_attempts;
    uint32_t clus_ok;
    uint32_t clus_err;
    int32_t clus_last_rc;
    uint64_t min_ticks;
    uint64_t reset_handler;
    uint64_t resume_idle_pa;
    uint64_t low_reset_pa;
    uint64_t id_aa64pfr0;
    uint64_t sctlr;
    uint64_t tcr;
    uint64_t cntv_ctl;
    uint64_t core_ticks_sum;
    uint64_t core_ticks_min;
    uint64_t core_ticks_max;
    uint64_t clus_ticks;
};

static inline bool
p1604_has_gic_sysreg(uint64_t id_aa64pfr0)
{
    return ((id_aa64pfr0 >> 24) & 0xfu) != 0u;
}

static inline bool
p1604_standby_state_allowed(uint32_t state)
{
    if ((state & (1u << 16)) != 0u)
        return false;
    return state == P1604_STATE_CORE_STANDBY ||
           state == P1604_STATE_CLUSTER_STANDBY;
}

static inline bool
p1604_big3_standby_admit(bool armed, uint32_t cpu_id, uint32_t phys_id,
    bool done, bool irq_pending, uint64_t now, uint64_t deadline,
    uint64_t min_ticks)
{
    if (!armed || done || irq_pending)
        return false;
    if (cpu_id == 0u || cpu_id >= 8u || phys_id != P1604_TARGET_BIG3_PHYS)
        return false;
    if (min_ticks == 0u || deadline <= now || (deadline - now) < min_ticks)
        return false;
    return true;
}
#endif
