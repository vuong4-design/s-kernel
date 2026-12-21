#ifndef HAKIOS_P1601_SHUB_H
#define HAKIOS_P1601_SHUB_H
#include <stdbool.h>
#include <stdint.h>

/* P1601 Package 2A: Exynos 9810 SHUB stationary accelerometer idle throttle
 * (20 ms / 50 Hz -> 200 ms / 5 Hz) and steady-state 'shub: hub says:' UART
 * debug spam suppression.
 * Preserves P1555, P1592, and P1593 SSP_MAG contracts untouched. Restores
 * 20 ms immediately on touch, motion (> ~0.06g), second sensor client, GNSS,
 * rate request, or fault. */
enum {
    P1601_ACCEL_IDLE_MS = 200u,
    P1601_ACCEL_BOOT_SENTINEL = 0xFFFFFFFFu,
    P1601_ACCEL_STILL_DELTA = 180,
    P1601_ACCEL_MOVE_DELTA = 240
};

#define P1601_ACCEL_STILL_NS 3000000000ULL

struct p1601_accel_motion {
    bool have_ref;
    int32_t ref[3];
    uint64_t still_since_ns;
};

static inline int32_t
p1601_abs32(int32_t v)
{
    return v < 0 ? -v : v;
}

/* Feed one raw SSP_ACCEL sample (4096 LSB/g at 8g range). Returns true once
 * device has stayed within P1601_ACCEL_STILL_DELTA for >= 3 s continuously. */
static inline bool
p1601_accel_sample(struct p1601_accel_motion *m, int32_t x, int32_t y, int32_t z,
    uint64_t now_ns)
{
    if (!m->have_ref || now_ns < m->still_since_ns) {
        m->have_ref = true;
        m->ref[0] = x;
        m->ref[1] = y;
        m->ref[2] = z;
        m->still_since_ns = now_ns;
        return false;
    }
    int32_t delta = p1601_abs32(x - m->ref[0]) +
                    p1601_abs32(y - m->ref[1]) +
                    p1601_abs32(z - m->ref[2]);
    if (delta > (int32_t)P1601_ACCEL_MOVE_DELTA) {
        m->ref[0] = x;
        m->ref[1] = y;
        m->ref[2] = z;
        m->still_since_ns = now_ns;
        return false;
    }
    if (delta > (int32_t)P1601_ACCEL_STILL_DELTA) {
        m->still_since_ns = now_ns;
        return false;
    }
    return now_ns - m->still_since_ns >= P1601_ACCEL_STILL_NS;
}

static inline bool
p1601_accel_idle_eligible(bool enabled, bool ready, bool fault,
    bool sole_backboard, bool gnss_busy, bool cmd_busy, bool input_quiet,
    bool stationary, uint32_t req_ms, bool sensor_enabled,
    uint32_t cur_rate_ms, bool active)
{
    if (!enabled || !ready || fault || !sole_backboard ||
        gnss_busy || cmd_busy || !input_quiet || !stationary || !sensor_enabled)
        return false;
    if (req_ms != (uint32_t)P1601_ACCEL_BOOT_SENTINEL && req_ms != 20u)
        return false;
    if (!active && (cur_rate_ms == 0u || cur_rate_ms >= (uint32_t)P1601_ACCEL_IDLE_MS))
        return false;
    return true;
}

static inline bool
p1601_str_eq(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    while (*a && *b) {
        if (*a != *b)
            return false;
        a++;
        b++;
    }
    return *a == *b;
}

static inline bool
p1601_str_has(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle)
        return false;
    for (const char *p = hay; *p; p++) {
        const char *h = p;
        const char *n = needle;
        while (*h && *n && *h == *n) {
            h++;
            n++;
        }
        if (!*n)
            return true;
    }
    return false;
}

/* Suppress high-frequency periodic SHUB MCU debug prints once post-boot settled
 * (unless shub_log=1). Always keep boot logs and any error/fault/reset text. */
static inline bool
p1601_hub_text_suppress(bool enabled, bool ready, bool verbose_log,
    const char *what, const char *text)
{
    if (!enabled || !ready || verbose_log || !what || !text)
        return false;
    bool is_says = p1601_str_eq(what, "says");
    bool is_log = p1601_str_eq(what, "log");
    if (!is_says && !is_log)
        return false;
    if (p1601_str_has(text, "ERR") || p1601_str_has(text, "FAIL") ||
        p1601_str_has(text, "Reset") || p1601_str_has(text, "Panic") ||
        p1601_str_has(text, "WDT") || p1601_str_has(text, "Crash") ||
        p1601_str_has(text, "ASSERT") || p1601_str_has(text, "Assert"))
        return false;
    /* P1602 Fix 1B: suppress high-rate steady-state SHUB_RPC_LOG UART flood
     * post-boot unless shub_log=1. gnss_post() already ran before text_rpc(). */
    if (is_log)
        return true;
    return p1601_str_has(text, "Sensor_") ||
           p1601_str_has(text, "MG-") ||
           p1601_str_has(text, "CPUART:") ||
           p1601_str_has(text, "[SSP_MCU]");
}
#endif
