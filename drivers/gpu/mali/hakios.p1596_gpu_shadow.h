/* P1596 read-only 5s counterfactual at a successfully observed OFF endpoint. */
#ifndef HAKIOS_P1596_GPU_SHADOW_H
#define HAKIOS_P1596_GPU_SHADOW_H
#include <stdint.h>

#define P1596_GPU_SHADOW_MS 5000u
#define P1596_GPU_SHADOW_ACTIVITY_MS 250u
#define P1596_GPU_SHADOW_CAP 24u

struct p1596_gpu_shadow_result {
    const char *reason;
    uint64_t gain_ms;
    uint64_t delayed_activity;
};

/* Approximation uses whole ms only. Both horizons keep the actual cooldown.
 * No sample of the real hardware/queue at the earlier hypothetical endpoint
 * is implied. Workload attribution is never attempted in the kernel. */
static inline struct p1596_gpu_shadow_result
p1596_gpu_shadow_eval(uint64_t first_job_age, uint64_t quiet_age,
    uint64_t wake_age, unsigned grace_ms, unsigned cooldown_ms)
{
    struct p1596_gpu_shadow_result out = {"unknown_timing", 0, 0};
    if (first_job_age == UINT64_MAX || quiet_age == UINT64_MAX ||
        wake_age == UINT64_MAX || !first_job_age || !quiet_age || !wake_age ||
        quiet_age > first_job_age || first_job_age > wake_age ||
        quiet_age < grace_ms || wake_age < cooldown_ms)
        return out;
    out.delayed_activity = first_job_age - quiet_age;
    if (out.delayed_activity > P1596_GPU_SHADOW_ACTIVITY_MS) {
        out.reason = "held_later_activity";
        return out;
    }
    if (grace_ms <= P1596_GPU_SHADOW_MS) {
        out.reason = "no_shorter_grace";
        return out;
    }
    uint64_t cooldown_slack = wake_age - cooldown_ms;
    uint64_t actual_slack = quiet_age - grace_ms;
    uint64_t shadow_slack = quiet_age - P1596_GPU_SHADOW_MS;
    if (actual_slack > cooldown_slack) actual_slack = cooldown_slack;
    if (shadow_slack > cooldown_slack) shadow_slack = cooldown_slack;
    out.gain_ms = shadow_slack - actual_slack;
    out.reason = out.gain_ms ? "timing_only_unqualified" : "held_cooldown";
    return out;
}
#endif
