#ifndef HAKIOS_P1608_MALI_IRQ_H
#define HAKIOS_P1608_MALI_IRQ_H
#include <stdbool.h>
#include <stdint.h>

/* P1608-v2: Separate pre-sleep fast-poll / arm-recheck completions from genuine
 * sleep-and-wake IRQ outcomes in wait_job(). Previously, jobs finishing between
 * the 20 us spin loop and the first sleep (or caught by p1586_irq_arm_recheck
 * with clear_wait before blocking) fell into the while() top check with
 * mali_irq_count == gen and incremented mali_irq_late (~10.1-12.5%), retiring
 * mali_irq probation at boot on every run even though SPI 282 delivered ~90% of
 * completions cleanly.
 * - slept == false: caller never blocked waiting for an IRQ -> FAST_POLL
 *   (do not penalize mali_irq_late or mali_irq_missing; do not inflate waits).
 * - slept == true && irq_arrived == true: genuine IRQ wake -> WAKE.
 * - slept == true && irq_arrived == false: watchdog caught completion after
 *   blocking without an IRQ -> LATE (keeps 10% probation gate & 64-miss fallback). */
enum p1608_mali_irq_outcome {
	P1608_MALI_IRQ_FAST_POLL = 0,
	P1608_MALI_IRQ_WAKE = 1,
	P1608_MALI_IRQ_LATE = 2
};

static inline enum p1608_mali_irq_outcome
p1608_mali_irq_classify(bool slept, bool irq_arrived)
{
	if (!slept) {
		return P1608_MALI_IRQ_FAST_POLL;
	}
	return irq_arrived ? P1608_MALI_IRQ_WAKE : P1608_MALI_IRQ_LATE;
}

#endif
