#ifndef HAKIOS_P1603_LITTLE_IDLE_H
#define HAKIOS_P1603_LITTLE_IDLE_H
#include <stdbool.h>
#include <stdint.h>

/* P1603 1B: Qualified LITTLE CPUCL0 455 MHz (593.75 mV) deep-idle floor.
 * Official Exynos 9810 FVMAP level (598 MHz / 637.5 mV -> 455 MHz / 593.75 mV,
 * -43.75 mV). Active only when c68=1, scion governor active, post-boot settled,
 * UFS safe and idle, input quiet, BIG parked, no fingers/interactive/boost,
 * LITTLE load <= 35%, no pilot busy, and no prior APM fault.
 * Any APM error permanently latches fallback to 598 MHz. */
/* Asymmetric load hysteresis prevents 455 <-> 598 MHz ping-pong:
 * at 598 MHz idle load ~28-32% scales by 598/455 = 1.314x to ~37-42% upon
 * entering 455 MHz. Enter <= 40% (from 598 MHz); stay <= 58% (while at 455 MHz,
 * still below scion TARGET_PCT = 60%). */
enum {
    P1603_LIT_DEEP_IDLE_KHZ = 455000u,
    P1603_LIT_FALLBACK_KHZ = 598000u,
    P1603_LIT_LOAD_ENTER_MAX = 40u,
    P1603_LIT_LOAD_STAY_MAX = 58u
};

static inline uint32_t
p1603_little_idle_floor_khz(uint32_t current_floor, bool p1603_enabled,
    bool gov_scion, bool p152_settled, bool p152_ready,
    bool ufs_safe, bool ufs_block, bool ufs_busy,
    bool input_quiet, bool big_parked, unsigned fingers_down,
    bool interactive_now, uint32_t boost_floor, unsigned lit_load,
    bool currently_at_455, bool pilot_busy, bool faulted)
{
    unsigned max_load;
    if (!p1603_enabled || !gov_scion || !p152_settled || !p152_ready)
        return current_floor;
    if (!ufs_safe || ufs_block || ufs_busy)
        return current_floor;
    if (!input_quiet || !big_parked || fingers_down != 0 ||
        interactive_now || boost_floor != 0)
        return current_floor;
    max_load = currently_at_455 ? P1603_LIT_LOAD_STAY_MAX : P1603_LIT_LOAD_ENTER_MAX;
    if (lit_load > max_load || pilot_busy || faulted)
        return current_floor;
    if (current_floor > P1603_LIT_FALLBACK_KHZ)
        return current_floor;
    return P1603_LIT_DEEP_IDLE_KHZ;
}

static inline bool
p1603_little_rate_admitted(uint32_t khz, bool p1603_enabled,
    bool p1603_floor_active, bool ufs_block, bool ufs_busy,
    bool pilot_busy, bool faulted)
{
    if (khz != P1603_LIT_DEEP_IDLE_KHZ)
        return false;
    if (!p1603_enabled || !p1603_floor_active)
        return false;
    if (ufs_block || ufs_busy || pilot_busy || faulted)
        return false;
    return true;
}

/* Phase 3A: Strict read-only PSCI capability query whitelist.
 * Allows ONLY PSCI_VERSION (0x84000000), PSCI_FEATURES (0x8400000a) for
 * feature queries, and PSCI_AFFINITY_INFO64 (0xc4000004) for MPIDR 0x100.
 * Never permits invoking any power-state transition SMC. */
enum {
    P1603_PSCI_VERSION_ID = 0x84000000u,
    P1603_PSCI_FEATURES_ID = 0x8400000au,
    P1603_PSCI_AFFINITY_INFO64_ID = 0xc4000004u,
    P1603_PSCI_Q_CPU_SUSPEND64 = 0xc4000001u,
    P1603_PSCI_Q_CPU_OFF = 0x84000002u,
    P1603_PSCI_Q_SYSTEM_SUSPEND64 = 0xc400000eu,
    P1603_PSCI_Q_STAT_RESIDENCY64 = 0xc4000010u,
    P1603_PSCI_MPIDR_BIG0 = 0x100u
};

static inline bool
p1603_psci_ro_allowed(uint32_t id, uint64_t arg1, uint64_t arg2)
{
    if (arg2 != 0)
        return false;
    if (id == P1603_PSCI_VERSION_ID)
        return arg1 == 0;
    if (id == P1603_PSCI_FEATURES_ID)
        return arg1 == P1603_PSCI_Q_CPU_SUSPEND64 ||
               arg1 == P1603_PSCI_Q_CPU_OFF ||
               arg1 == P1603_PSCI_Q_SYSTEM_SUSPEND64 ||
               arg1 == P1603_PSCI_Q_STAT_RESIDENCY64;
    if (id == P1603_PSCI_AFFINITY_INFO64_ID)
        return arg1 == P1603_PSCI_MPIDR_BIG0;
    return false;
}
#endif
