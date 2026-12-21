#ifndef HAKIOS_P1602_TOUCH_QUIET_H
#define HAKIOS_P1602_TOUCH_QUIET_H
#include <stdbool.h>
#include <stdint.h>

/* P1602 Fix 2: Once-per-boot touch-quiet seed for s6sy761.
 * hakios_p123_input_quiet() requires touch_last != 0 as proof that the touch
 * controller is online before trusting fingers == 0. When a user boots and
 * leaves the phone untouched, touch_last stays 0 indefinitely, blocking both
 * p1547-gpu-auto (GPU OFF) and p1601-shub (accel 20 -> 200 ms).
 * Once s6sy761 has probed cleanly into step 6, the I2C bus is healthy,
 * c68=1 is active, post-boot p152_ready() is settled, no real touch has
 * occurred yet, no finger is down, and IRQ is idle, seed touch_last once via
 * hakios_exynos_cpufreq_touch() without posting any HID event to iOS. */
static inline bool
p1602_touch_boot_seed_eligible(bool c68_enabled, bool p152_ready,
    bool already_seeded, uint64_t downs, uint64_t events,
    bool any_finger_down, bool irq_asserted,
    uint64_t bus_transfers, uint64_t bus_errors)
{
    if (!c68_enabled || !p152_ready || already_seeded)
        return false;
    if (downs != 0 || events != 0 || any_finger_down || irq_asserted)
        return false;
    if (bus_errors >= 1000 && bus_errors * 2 > bus_transfers)
        return false;
    return true;
}
#endif
