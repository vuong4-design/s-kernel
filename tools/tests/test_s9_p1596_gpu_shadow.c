#include <assert.h>
#include <string.h>
#include "../../drivers/gpu/mali/hakios.p1596_gpu_shadow.h"

static void verify(uint64_t first, uint64_t quiet, uint64_t wake, unsigned grace,
    unsigned floor, const char *reason, uint64_t gain, uint64_t later)
{
    struct p1596_gpu_shadow_result row = p1596_gpu_shadow_eval(first, quiet, wake, grace, floor);
    assert(!strcmp(row.reason, reason) && row.gain_ms == gain && row.delayed_activity == later);
}

int main(void)
{
    /* v4-B #4: tiny observed first upload, followed much later by activity. */
    verify(97784, 15001, 97792, 15000, 15000, "held_later_activity", 0, 82783);
    /* Typical first job finishes 7 ms after wake; preserve the 15 s floor. */
    verify(15021, 15021, 15028, 15000, 15000, "timing_only_unqualified", 7, 0);
    verify(15000, 15000, 15000, 15000, 15000, "held_cooldown", 0, 0);
    verify(15251, 15000, 15252, 15000, 15000, "held_later_activity", 0, 251);
    verify(15000, 15000, 15000, 15000, 10000, "timing_only_unqualified", 5000, 0);
    verify(15000, 15000, 15100, 15000, 5000, "timing_only_unqualified", 10000, 0);
    verify(5000, 5000, 5010, 5000, 5000, "no_shorter_grace", 0, 0);
    verify(UINT64_MAX, 15000, 15010, 15000, 15000, "unknown_timing", 0, 0);
    verify(15000, UINT64_MAX, 15010, 15000, 15000, "unknown_timing", 0, 0);
    verify(15000, 15000, UINT64_MAX, 15000, 15000, "unknown_timing", 0, 0);
    verify(15000, 15001, 15010, 15000, 15000, "unknown_timing", 0, 0);
    verify(15002, 15000, 15001, 15000, 15000, "unknown_timing", 0, 0);
    verify(4999, 4999, 5005, 15000, 15000, "unknown_timing", 0, 0);
    /* Safe arithmetic, range, and cooldown invariants across profile grids. */
    for (unsigned grace = 5000; grace <= 15000; grace += 1000)
        for (unsigned extra = 0; extra <= 15000; extra += 37) {
            struct p1596_gpu_shadow_result row = p1596_gpu_shadow_eval(grace, grace,
                grace + extra, grace, grace);
            assert(row.gain_ms <= grace - P1596_GPU_SHADOW_MS && row.gain_ms <= extra);
        }
    return 0;
}
