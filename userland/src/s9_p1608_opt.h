#ifndef S9_P1608_OPT_H
#define S9_P1608_OPT_H
#include <stdbool.h>
#include <stdint.h>

/* P1608-v1 userland-only optimizations (zero kernel/driver/boot-arg changes):
 * 1. Panfrost GL frame-end flush coalescing & freedreno-only fence skip:
 *    - On OSMesa/Panfrost, my_glFlush() previously flushed before frame_end()
 *      and frame_end() blitted the mirror target then flushed a second time
 *      (2.00 flushes/frame) and ran glFenceSync+glClientWaitSync(FLUSH,0)+
 *      glDeleteSync (a freedreno submit-merging workaround).
 *    - Panfrost's glFlush() calls panfrost_flush_all_batches() synchronously
 *      with zero submit-merging; coalescing the mirror blit before a single
 *      glFlush() cuts flushes 2->1 per frame, and skipping the freedreno-only
 *      syncobj/fd round-trip removes 1 fence/frame on Panfrost while keeping
 *      non-Panfrost paths and glsync=1 override intact.
 * 2. Unrequested magnetometer userland HID dispatch thinning (50 Hz -> 1 Hz):
 *    - When no iOS client has set ReportInterval (interval_us < 0), thin
 *      userland IOHIDEventCreateCompassEvent dispatch to 1,000,000 us (1 Hz)
 *      without touching p1554_period() or writing SSP_CHANGE_DELAY over SPI.
 *    - Explicit ReportInterval > 0 immediately delivers at requested rate;
 *      explicit ReportInterval == 0 remains suppressed. */
enum {
	P1608_MAG_UNREQUESTED_INTERVAL_US = 1000000u,
	P1608_SYNC_OFF = 0,
	P1608_SYNC_AUTO = 1,
	P1608_SYNC_FORCE = 2
};

static inline bool
s9_p1608_should_defer_pre_blit_flush(bool is_panfrost, bool has_drawn_mirror)
{
	return is_panfrost && has_drawn_mirror;
}

static inline bool
s9_p1608_should_emit_fence(int sync_mode, bool is_panfrost)
{
	if (sync_mode <= P1608_SYNC_OFF) {
		return false;
	}
	if (sync_mode >= P1608_SYNC_FORCE) {
		return true;
	}
	return !is_panfrost;
}

static inline bool
s9_p1608_mag_due(int64_t interval_us, uint64_t now_us, uint64_t *sent_us)
{
	if (interval_us == 0) {
		return false;
	}
	uint64_t period_us = interval_us < 0
	    ? (uint64_t)P1608_MAG_UNREQUESTED_INTERVAL_US
	    : (uint64_t)interval_us;
	if (*sent_us != 0 && now_us >= *sent_us &&
	    (now_us - *sent_us) + period_us / 10u < period_us) {
		return false;
	}
	*sent_us = now_us;
	return true;
}

#endif
