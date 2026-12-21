#ifndef HAKIOS_P1601_GPU_GRACE_H
#define HAKIOS_P1601_GPU_GRACE_H
#include <stdbool.h>
#include <stdint.h>
#include "hakios.p1597_gpu_idle.h"

/* P1601 Package 2B: Non-interactive single-frame GPU idle grace/cooldown trim
 * (e.g. 60 s status-bar / Clock minute tick) from 5000/6000 ms down to the
 * existing 1500 ms Mali hardware floor when input is quiet and prior OFF/wake
 * health is proven. Interactive wakes keep full P1597 grace untouched. */
enum {
    P1601_GPU_QUIET_GRACE_MS = 1500u
};

static inline unsigned
p1601_gpu_grace_trim(unsigned base_grace_ms, bool input_quiet,
    uint64_t off_ns, uint64_t gpu_wake_ns, uint64_t total_wake_ns)
{
    if (!input_quiet)
        return base_grace_ms;
    if (base_grace_ms > P1597_GPU_GRACE_WARM_MS)
        return base_grace_ms;
    if (off_ns < P1597_GPU_LONG_OFF_NS ||
        gpu_wake_ns > P1597_GPU_WAKE_FAST_NS ||
        total_wake_ns > P1597_GPU_TOTAL_WAKE_FAST_NS)
        return base_grace_ms;
    return (unsigned)P1601_GPU_QUIET_GRACE_MS;
}
#endif
