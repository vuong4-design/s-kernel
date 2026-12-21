#define HAKIOS_SOC_FIXED
/*
 * Touch input for the Galaxy S9 (starlte, Exynos 9810): a Samsung S6SY761 at 0x48 on the I2C bus of USI03
 * (HSI2C at 0x104B0000). Its records reach /dev/hakios-touch (sys/hakios.input.h). Enabled by boot-arg s6sy761=1;
 * every address in this file belongs to this phone.
 *
 * The chip's supplies are boot-on in the device tree and the boot loader leaves them on; nothing here turns them
 * on at first. The PMIC is reached through ACPM over SPEEDY, and only if the chip does not answer (power_cycle()).
 *
 * The bus is an Exynos HSI2C in auto mode, polled (drivers/soc/exynos/hakios.exynos_hsi2c.c). The clock gates,
 * the USI block's I2C mode and the two pins' I2C function are set up before the first transfer, as Linux's drivers
 * and the WoA port do. Silicium has no I2C for this SoC, so the UEFI does none of it.
 *
 * Sources for these facts: the phone's device tree (hsi2c@104B0000, touchscreen@48, gpa1, the PERIC0 system
 * register); Linux's i2c-exynos5.c and usi_v2.c; the Exynos 9810 CMU tables; sec_ts (read for these facts, not
 * copied); mainline Linux's s6sy761.c; and the WoA port's HSI2C and touch drivers (github.com/ntdevlabs/exynos9810-woa),
 * which run on the S9+ with the same bus, address and supplies.
 */
#include <kern/clock.h>
#if __has_include(<kern/hakios_p125.h>)
#include <kern/hakios_p125.h>
#else
#define P126_TOUCH 0u
#define P126_TOUCH_LEEWAY 0u
static inline unsigned hakios_p126_active(unsigned bit){(void)bit;return 0;}
static inline void hakios_p126_hit(unsigned index){(void)index;}
#endif
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <os/atomic_private.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.exynos_acpm.h>
#include <sys/hakios.exynos_hsi2c.h>
#include <sys/hakios.exynos_soc.h>
#include <sys/hakios.input.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/hakios.log.h>
#include <sys/hakios.xnu.h>
#include "hakios.p1602_touch_quiet.h"
extern unsigned hakios_p1568_requested(void);
extern unsigned hakios_p152_ready(void);
extern bool hakios_p123_input_quiet(uint64_t now);


/* (every line also goes to the loader's log, as in the other drivers: see drivers/input/hakios.buttons.c) */

/* ---- where things are ---- */
#define ALIVE_PA                0x14050000UL
#define GPA1                    0x040
#define IRQ_PIN                 0
#define CHIP                    0x48
/*
 * The wakeup EINT registers of the ALIVE block (Linux's pinctrl-exynos.h: EXYNOS7_WKUP_*). gpa1 is the
 * second bank, +0x04 in each register; one pin is four bits in CON, one bit in MASK and PEND. SPI 44 is
 * gpa1-0 of the Exynos 9810's device tree (the gpa1 bank's first interrupt, level low).
 */
#define EINT_CON                0x700
#define EINT_MASK               0x900
#define EINT_PEND               0xa00
#define EINT_GPA1               0x04
#define TOUCH_SPI               44
#define TOUCH_INTID             (32u + TOUCH_SPI)

/*
 * Addresses:
 *   HSI2C (USI03)      0x104B0000
 *   SYSREG_PERIC0      0x1041101C   USI03's mode: 4 = I2C
 *   CMU_PERIC0         0x10400000   gates +0x2018, +0x206C, +0x20DC, +0x20E0 (bit 20 manual, bit 21 on), Q-channel
 *                                   +0x3038 (bits 0-1); the IP clock's divider +0x1810 [3:0] (of 400 MHz) and mux +0x120
 *   PERIC0 GPIO        0x10430020   gpp1: pins 4 (SCL) and 5 (SDA), function 2
 *   the touch's IRQ    0x14050044   gpa1 pin 0 of the ALIVE block, low while the chip has events
 */
static struct hakios_hsi2c bus = {
	.name = "s6sy761",
	.regs_pa = EXYNOS_PERIC0_USI03_HSI2C_PA,                  /* hsi2c@104B0000: USI03 of PERIC0 */
	.usi_mode_pa = EXYNOS_PERIC0_USI03_MODE_PA,              /* SYSREG_PERIC0: USI03's mode */
	.cmu_pa = EXYNOS_CMU_PERIC0_PA, .cmu_size = 0x4000,       /* CMU_PERIC0 */
	.gates = { 0x2018, 0x206C, 0x20DC, 0x20E0 }, .ngates = 4,
	.qch = 0x3038, .div = 0x1810, .mux = 0x0120,
	.pins_pa = EXYNOS_GPIO_PERIC0_PA + 0x20,                  /* PERIC0 GPIO, bank gpp1: SCL pin 4, SDA pin 5 */
	.pins_mask = 0xffu << 16, .pins_want = 0x22u << 16,
	.ipclk_mhz = 400, .bus_hz = 400000,       /* CMU divider 0 on the 400 MHz branch, as seen on the phone */
};

/* ---- the chip ---- */

/*
 * The chip's protocol: a command byte, with data if any, is written; or it is written and the answer is read.
 *   0x55 boot status (BOOT_APPLICATION: its application runs)
 *   0x52 id
 *   0x23 panel size: X and Y resolution, big-endian
 *   0x21 firmware check
 *   0x10 sense on
 *   0x62 empty the event queue
 *   0x60 one event (8 bytes); 0x61 the rest of the queue
 * An event's byte 0: [1:0] kind (0 coordinate, 1 status), [5:2] the finger (from 1), [7:6] 1 down, 2 moved, 3 up.
 * X = b1 << 4 | b3 >> 4, Y = b2 << 4 | b3 & 15. Byte 7 [5:0]: how many more events are waiting.
 */
#define CMD_SENSE_ON            0x10
#define CMD_SENSE_OFF           0x11
#define CMD_FW_CHECK            0x21
#define CMD_PANEL_INFO          0x23
#define CMD_READ_ID             0x52
#define CMD_BOOT_STATUS         0x55
#define CMD_ONE_EVENT           0x60
#define CMD_ALL_EVENTS          0x61
#define CMD_CLEAR_EVENTS        0x62
#define BOOT_APPLICATION        0x20
#define EVENT_SIZE              8
#define EVENTS_MOST             31      /* most events read in one batch; more than this empties the queue */
#define FINGERS                 10

#define POLL_MS                 4       /* the IRQ pin is polled this often without s6sy761_irq=1 */
#define MINUTE_TICKS            (60 * 1000 / POLL_MS)
#define IRQ_MINUTE_TICKS        60      /* s6sy761_irq=1: the polling thread checks once a second */

static vm_offset_t alive;
static uint32_t res_x = 4096, res_y = 4096;
static uint32_t ldo_cycles = 1;       /* s6sy761_ldo=0: never switch the chip's supplies */
static bool irq_wanted;               /* s6sy761_irq=1: use gpa1-0's SPI instead of polling */
/* P9: opt-in, bounded fallback polling reduction only while screen is OFF.
 * IRQ mode remains unchanged; an active finger always uses original 4ms. */
static uint32_t p9_touch_off_ms;
static uint32_t p148_touch_request,p148_touch_dark,p148_touch_offs,p148_touch_ons,p148_touch_fault;
static uint64_t p149_touch_at,p149_touch_ticks,p149_touch_slow_n,p149_touch_slow_ms;
extern bool hakios_p148_guarded_off(void);
extern int hakios_display_requested_on(void);
static volatile bool irq_attached;    /* the GIC's SPI 44 and the pin's EINT are set up */
static volatile bool irq_running;     /* the IRQ thread is reading the queue */
static uint32_t irq_pending;          /* the line has fired, the IRQ thread has not read the queue yet */
static uint64_t irqs;                 /* interrupts taken (for the minute line and the log) */
/* P6.1: source-specific IRQ handler and 4ms polling invocation counts;
 * neither is proof that a particular CPU exited WFI/CPD. */
static uint64_t p6_touch_irq_handlers, p6_touch_poll_checks;
static uint64_t p69_touch_pin_low, p69_touch_event_reads;
static thread_t irq_thread;
static struct {
	uint64_t events, downs;
} stats;
static bool finger_down[FINGERS];

static inline uint32_t
rd(vm_offset_t base, uint32_t off)
{
	return *(volatile uint32_t *)(base + off);
}

static inline void
wr(vm_offset_t base, uint32_t off, uint32_t value)
{
	*(volatile uint32_t *)(base + off) = value;
}

/* write a command byte and its data to the chip */
static uint32_t
chip_write(uint8_t cmd, const uint8_t *data, uint32_t len)
{
	uint8_t buf[8] = { cmd };

	if (len > sizeof(buf) - 1) {
		return 1;
	}
	memcpy(buf + 1, data, len);
	return hakios_hsi2c_message(&bus, CHIP, false, buf, 1 + len, true);
}

/*
 * write a command byte, then read its answer. Tried twice: the first transfer after a reset may be lost.
 * The two transfers are separate messages, with a STOP between them (stop-after-trans in the device tree).
 */
static uint32_t
chip_read(uint8_t cmd, uint8_t *answer, uint32_t len)
{
	uint32_t error = 0;

	for (int attempt = 0; attempt < 2; attempt++) {
		error = hakios_hsi2c_message(&bus, CHIP, false, &cmd, 1, true);
		if (error == 0) {
			error = hakios_hsi2c_message(&bus, CHIP, true, answer, len, true);
		}
		if (error == 0) {
			break;
		}
	}
	return error;
}

/* ---- events ---- */

extern kern_return_t kernel_thread_start_priority(thread_continue_t continuation, void *parameter, integer_t priority,
    thread_t *new_thread);

/* s6sy761_trace=N: say the first N finger events, with their time (ms, from the 24 MHz counter), to measure the rate */
static uint32_t trace_left;

/* kern.hakios.touch_events: finger events read from the chip since boot; the first-boot report (userland/src/selftest.c) prints it */
static uint32_t touch_events;
SYSCTL_DECL(_kern_hakios);
SYSCTL_UINT(_kern_hakios, OID_AUTO, touch_events, CTLFLAG_RD | CTLFLAG_LOCKED, &touch_events, 0,
    "finger events read from the S6SY761");
SYSCTL_QUAD(_kern_hakios, OID_AUTO, p6_touch_irqs, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN,
    &p6_touch_irq_handlers, "P6 count of S6SY761 GIC handler invocations; IRQ mode only");
SYSCTL_QUAD(_kern_hakios, OID_AUTO, p6_touch_polls, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN,
    &p6_touch_poll_checks, "P6 S6SY761 periodic IRQ-pin poll checks; fallback mode only");
SYSCTL_QUAD(_kern_hakios, OID_AUTO, p69_touch_pin_low, CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,
    &p69_touch_pin_low, "P6.9 fallback 4ms polls that observed IRQ GPIO low");
SYSCTL_QUAD(_kern_hakios, OID_AUTO, p69_touch_event_reads, CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,
    &p69_touch_event_reads, "P6.9 fallback poll rounds that invoked read_events");

static int
p9_touch_off_ms_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    int v = (int)__atomic_load_n(&p9_touch_off_ms, __ATOMIC_RELAXED);
    int err = sysctl_io_number(req, v, sizeof(v), &v, NULL);
    if (err || req->newptr == USER_ADDR_NULL) return err;
    if (v != 0 && v != 16 && v != 32 && v != 64) return EINVAL;
    __atomic_store_n(&p9_touch_off_ms, (uint32_t)v, __ATOMIC_RELEASE);
    say("p9-touch: fallback_screen_off_poll_ms=%d screen_on_poll_ms=4 "
        "IRQ_mode_unmodified=1 wake_touch_poll_preserved=1\n", v);
    return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, p9_touch_off_ms,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN, NULL, 0,
    p9_touch_off_ms_sysctl, "I", "P9 fallback touchscreen poll interval when display OFF, 0/16/32/64ms");

/* Explicit opt-in: screen-off touch wake is unavailable while sensing
 * is disabled. Only the polling worker owns the bus; IRQ path unchanged. */
static int p148_touch_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p148_touch_request,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(hakios_display_requested_on()!=1)return EBUSY;
    if(v && (irq_wanted || irq_attached || __atomic_load_n(&p148_touch_fault,__ATOMIC_ACQUIRE)))return EPERM;
    __atomic_store_n(&p148_touch_request,(uint32_t)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_touch_sense,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p148_touch_ctl,"I","Opt-in guarded OFF sensing stop (power button wake only); fallback poll mode");
static int p148_touch_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    uint64_t ns=0;absolutetime_to_nanoseconds(__atomic_load_n(&p149_touch_ticks,__ATOMIC_RELAXED),&ns);
    char out[300];snprintf(out,sizeof(out),"version=1 request=%u dark=%u offs=%u ons=%u fault=%u sense_off_ms=%llu slow_polls=%llu requested_slow_ms=%llu",
        __atomic_load_n(&p148_touch_request,__ATOMIC_ACQUIRE),__atomic_load_n(&p148_touch_dark,__ATOMIC_ACQUIRE),
        __atomic_load_n(&p148_touch_offs,__ATOMIC_RELAXED),__atomic_load_n(&p148_touch_ons,__ATOMIC_RELAXED),
        __atomic_load_n(&p148_touch_fault,__ATOMIC_ACQUIRE),(unsigned long long)(ns/NSEC_PER_MSEC),
        (unsigned long long)__atomic_load_n(&p149_touch_slow_n,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p149_touch_slow_ms,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_touch_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p148_touch_stats,"A","Touch sensing command acknowledgements; verify actual touch after wake");

/* tell the CPU governor how many fingers are down: its touch boost is held while any is (gov_policy=2) */
static void
fingers_changed(void)
{
	uint32_t down = 0;

	for (uint32_t f = 0; f < FINGERS; f++) {
		down += finger_down[f] ? 1 : 0;
	}
	hakios_exynos_cpufreq_fingers(down);
}

/* lift every finger that is down: for when the chip's event stream was lost or reset */
static void
all_up(void)
{
	for (uint32_t f = 0; f < FINGERS; f++) {
		if (finger_down[f]) {
			finger_down[f] = false;
			hakios_touch_post(HAKIOS_TOUCH_UP, f, 0, 0);
		}
	}
	fingers_changed();
}

static void
handle_event(const uint8_t *e)
{
	uint32_t kind = e[0] & 3;

	if (kind == 0) {
		uint32_t id = (e[0] >> 2) & 0xf, state = e[0] >> 6;
		uint32_t x = (uint32_t)e[1] << 4 | e[3] >> 4, y = (uint32_t)e[2] << 4 | (e[3] & 0xf);
		uint32_t nx, ny;

		if (id == 0 || id > FINGERS || state == 0) {
			return;
		}
		id--;
		/* the CPU governor's touch boost (cpufreq_gov=1): a stamp, and at the first event its thread is woken; no wait */
		hakios_exynos_cpufreq_touch();
		touch_events++;
		if (trace_left > 0) {
			trace_left--;
			say("s6sy761: t %llu ms: finger %u %s at %u,%u\n", (unsigned long long)(mach_absolute_time() / 24000), id,
			    state == 3 ? "up" : (finger_down[id] ? "moved" : "down"), x, y);
		}
		nx = x >= res_x - 1 ? 65535 : x * 65535 / (res_x - 1);
		ny = y >= res_y - 1 ? 65535 : y * 65535 / (res_y - 1);
		stats.events++;
		if (state == 3) {
			if (finger_down[id]) {
				finger_down[id] = false;
				fingers_changed();
				hakios_touch_post(HAKIOS_TOUCH_UP, id, nx, ny);
			}
		} else if (!finger_down[id]) {
			finger_down[id] = true;
			fingers_changed();
			stats.downs++;
			hakios_touch_post(HAKIOS_TOUCH_DOWN, id, nx, ny);
		} else {
			hakios_touch_post(HAKIOS_TOUCH_MOVE, id, nx, ny);
		}
	} else if (kind == 1) {
		uint32_t type = (e[0] >> 2) & 0xf, sid = e[1];

		if ((type == 2 || type == 7) && sid == 0 && e[2] == BOOT_APPLICATION) {
			/* the chip restarted itself (its watchdog); sensing is off again */
			say("s6sy761: the chip restarted itself: sense on again\n");
			all_up();
			(void)chip_write(CMD_SENSE_ON, NULL, 0);
		} else if (type == 1 && sid == 1) {
			say("s6sy761: the chip's event queue was full: emptied, every finger up\n");
			all_up();
			(void)chip_write(CMD_CLEAR_EVENTS, NULL, 0);
		}
	}
}

/*
 * Read the queue: one event, then the rest that its byte 7 says are waiting.
 * A lost read can be a finger's "up" (seen on the phone: about 3 failed transfers a minute), so each read is
 * tried once more; chip_read() has already retried inside.
 */
static void
read_events(void)
{
	uint8_t one[EVENT_SIZE], rest[EVENT_SIZE * EVENTS_MOST];
	uint32_t left;

	if ((chip_read(CMD_ONE_EVENT, one, sizeof(one)) != 0 && chip_read(CMD_ONE_EVENT, one, sizeof(one)) != 0) || one[0] == 0) {
		return;
	}
	handle_event(one);
	left = one[7] & 0x3f;
	if (left == 0) {
		return;
	}
	if (left > EVENTS_MOST) {
		say("s6sy761: %u events waiting, more than %u: the queue emptied, every finger up\n", left, EVENTS_MOST);
		all_up();
		(void)chip_write(CMD_CLEAR_EVENTS, NULL, 0);
		return;
	}
	if (chip_read(CMD_ALL_EVENTS, rest, left * EVENT_SIZE) != 0 && chip_read(CMD_ALL_EVENTS, rest, left * EVENT_SIZE) != 0) {
		return;
	}
	for (uint32_t i = 0; i < left; i++) {
		handle_event(rest + i * EVENT_SIZE);
	}
}

static bool
irq_low(void)
{
	return ((rd(alive, GPA1 + 4) >> IRQ_PIN) & 1) == 0;
}

/* ---- the interrupt: gpa1-0, SPI 44 -------------------------------------------------------------- */

/*
 * The same line the poller looks at, as an interrupt: the pin's CON function 0xF (external interrupt),
 * EINT_CON level low (0), EINT_PEND write-one-to-clear, EINT_MASK 1 masked. The GIC's SPI 44 is attached
 * level-triggered (the device tree's gpa1-bank interrupts are level high; the EINT block makes the low
 * level an assertion), the SPI masked in interrupt context and the thread below told. It reads the queue
 * until the pin is high, clears EINT_PEND, and unmasks the SPI: if the chip still holds the line low,
 * the level fires again at once and the next read continues. A failed attach leaves the poller in place.
 */
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid),
    void *context);
extern void gic_v3_spi_mask(uint32_t intid);
extern void gic_v3_spi_unmask(uint32_t intid);
extern void gic_v3_spi_detach(uint32_t intid);

static void
irq_arrived(__unused void *context, uint32_t intid)
{
	__atomic_fetch_add(&p6_touch_irq_handlers, 1, __ATOMIC_RELAXED);
	gic_v3_spi_mask(intid);
	os_atomic_store(&irq_pending, 1, release);
	thread_wakeup((event_t)&irq_pending);
}

static void
irq_runs(__unused void *parameter, __unused wait_result_t result)
{
	for (;;) {
		for (;;) {
			assert_wait((event_t)&irq_pending, THREAD_UNINT);
			if (os_atomic_xchg(&irq_pending, 0, acquire) != 0) {
				clear_wait(current_thread(), THREAD_AWAKENED);
				break;
			}
			thread_block(THREAD_CONTINUE_NULL);
		}
		if (!irq_attached) {
			break;
		}
		irq_running = true;
		/* at most eight rounds per interrupt: a queue that stays full fires again after the unmask */
		for (int rounds = 0; rounds < 8 && irq_low(); rounds++) {
			read_events();
		}
		wr(alive, EINT_PEND + EINT_GPA1, 1u << IRQ_PIN);
		irqs++;
		irq_running = false;
		if (irq_attached) {
			gic_v3_spi_unmask(TOUCH_INTID);
		}
	}
	thread_terminate(current_thread());
}

static void
irq_pin_input(void)
{
	wr(alive, GPA1, rd(alive, GPA1) & ~(0xfu << (4 * IRQ_PIN)));
}

static bool
irq_start(void)
{
	kern_return_t kr;
	uint32_t con;

	wr(alive, EINT_MASK + EINT_GPA1, rd(alive, EINT_MASK + EINT_GPA1) | (1u << IRQ_PIN));
	wr(alive, EINT_PEND + EINT_GPA1, 1u << IRQ_PIN);
	con = rd(alive, EINT_CON + EINT_GPA1) & ~(0xfu << (4 * IRQ_PIN));
	wr(alive, EINT_CON + EINT_GPA1, con);                 /* level low */
	wr(alive, GPA1, (rd(alive, GPA1) & ~(0xfu << (4 * IRQ_PIN))) | (0xfu << (4 * IRQ_PIN)));
	if (kernel_thread_start_priority((thread_continue_t)irq_runs, NULL, 92, &irq_thread) != KERN_SUCCESS) {
		say("s6sy761: no thread for the IRQ: polling\n");
		irq_pin_input();
		return false;
	}
	thread_deallocate(irq_thread);
	irq_attached = true;
	if ((kr = gic_v3_spi_attach(TOUCH_INTID, false, irq_arrived, NULL)) != KERN_SUCCESS) {
		say("s6sy761: the GIC refuses SPI %u (%d)\n", TOUCH_SPI, kr);
		irq_attached = false;
		os_atomic_store(&irq_pending, 1, release);      /* the new thread must see why it ends */
		thread_wakeup((event_t)&irq_pending);
		irq_pin_input();
		return false;
	}
	say("s6sy761: gpa1-0 is SPI %u (INTID %u), level low: CON %x, EINT_CON %x, MASK %x, PEND %x, PUD %x\n", TOUCH_SPI,
	    TOUCH_INTID, rd(alive, GPA1) & 0xf, rd(alive, EINT_CON + EINT_GPA1) & 0xf,
	    rd(alive, EINT_MASK + EINT_GPA1) & 1, rd(alive, EINT_PEND + EINT_GPA1) & 1, rd(alive, GPA1 + 8) & 3);
	wr(alive, EINT_MASK + EINT_GPA1, rd(alive, EINT_MASK + EINT_GPA1) & ~(1u << IRQ_PIN));
	gic_v3_spi_unmask(TOUCH_INTID);
	return true;
}

static void
irq_stop(void)
{
	if (!irq_attached) {
		return;
	}
	irq_attached = false;
	wr(alive, EINT_MASK + EINT_GPA1, rd(alive, EINT_MASK + EINT_GPA1) | (1u << IRQ_PIN));
	gic_v3_spi_mask(TOUCH_INTID);
	os_atomic_store(&irq_pending, 1, release);
	thread_wakeup((event_t)&irq_pending);
	/* the thread may be in the bus; wait for it before the SPI is detached (100 ms at most) */
	for (int ms = 0; ms < 100 && irq_running; ms++) {
		delay_for_interval(1, NSEC_PER_MSEC);
	}
	gic_v3_spi_detach(TOUCH_INTID);
	irq_pin_input();
}

/* ---- the chip's supplies, switched off and on ---- */

/*
 * LDO35 (tsp_io, 1.8 V) and LDO43 (tsp_avdd, 3.0 V) of the S2MPS18, as on the S9 and S9+ (the phone's device tree).
 * Their control registers are 0x6C and 0x74; bits 7:6 are the on mode (0xC0).
 *
 * Why this exists: the mainline Linux port to the S9+ (github.com/SheroAbi/galaxy-s9plus-mainline-linux, s9p-acpm.c;
 * GPL, read for these facts) finds the controller dead after the hand-over from the previous boot stage, until it
 * sees a power-on reset.
 */
#define LDO35_CTRL              0x6c    /* tsp_io */
#define LDO43_CTRL              0x74    /* tsp_avdd */
#define LDO_ON_MODE             0xc0
#define LDO_OFF_MS              2000
#define LDO_AVDD_TO_DVDD_MS     4       /* sec_ts_power(): off, AVDD, then 4 ms, then DVDD */
#define LDO_DVDD_TO_AVDD_MS     1       /* ... on, DVDD, then 1 ms, then AVDD */

/*
 * Set one of the two supplies, through ACPM (drivers/soc/exynos/hakios.exynos_acpm.c). Only those bits of only those
 * two registers are written, and each is read back.
 */
static bool
ldo_set(uint8_t reg, bool on)
{
	uint8_t v = 0;

	if (reg != LDO35_CTRL && reg != LDO43_CTRL) {
		return false;           /* nothing else of the PMIC, ever */
	}
	if (hakios_acpm_pmic_update(HAKIOS_ACPM_PMIC_PMIC, reg, on ? LDO_ON_MODE : 0, LDO_ON_MODE) != 0 ||
	    hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, reg, &v) != 0) {
		say("s6sy761: the PMIC's register %02x could not be %s\n", reg, on ? "switched on" : "switched off");
		return false;
	}
	if (((v & LDO_ON_MODE) == LDO_ON_MODE) != on) {
		say("s6sy761: the PMIC's register %02x reads %02x after it was switched %s\n", reg, v, on ? "on" : "off");
		return false;
	}
	return true;
}

/*
 * Off for LDO_OFF_MS, then on, in Android's order (sec_ts.c sec_ts_power()): LDO43 off, 4 ms, LDO35 off; then
 * LDO35 on, 1 ms, LDO43 on. The I/O supply goes off only once the analog one has: never the chip's analog side
 * powered with its I/O side not. Both come back on whatever happened above: never leave the touch unpowered.
 */
static bool
power_cycle(void)
{
	uint8_t l35 = 0, l43 = 0;
	bool ok;

	if (!hakios_acpm_init(say)) {
		say("s6sy761: no ACPM: its supplies cannot be switched\n");
		return false;
	}
	(void)hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, LDO35_CTRL, &l35);
	(void)hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, LDO43_CTRL, &l43);
	say("s6sy761: its supplies: LDO35 %02x, LDO43 %02x; off for %u ms, then on\n", l35, l43, LDO_OFF_MS);
	ok = ldo_set(LDO43_CTRL, false);
	if (ok) {
		delay_for_interval(LDO_AVDD_TO_DVDD_MS, NSEC_PER_MSEC);
		ok = ldo_set(LDO35_CTRL, false);
	}
	delay_for_interval(LDO_OFF_MS, NSEC_PER_MSEC);
	ok = ldo_set(LDO35_CTRL, true) && ok;
	delay_for_interval(LDO_DVDD_TO_AVDD_MS, NSEC_PER_MSEC);
	ok = ldo_set(LDO43_CTRL, true) && ok;
	return ok;
}

/* ---- the steps ---- */

/*
 * The bring-up is made in steps, each said in the log before it is made. Boot-arg s6sy761_steps=N stops after the
 * first N:
 *   1  map the blocks and read what they are set to          (nothing written)
 *   2  the bus's clocks on, USI03 to I2C, the pins to I2C    (the first writes: clock gates and the mode)
 *   3  the bus reset and set to 400 kHz
 *   4  ask the chip: boot status, id, panel, firmware check  (the first transfers)
 *   5  sense on, the event queue emptied
 *   6  watch it (the default)
 */
static void
p1602_maybe_seed_boot_quiet(void)
{
	static bool seeded;
	if (seeded) return;
	bool any_down = false;
	for (unsigned f = 0; f < FINGERS; f++)
		any_down |= finger_down[f];
	if (stats.downs != 0 || stats.events != 0) {
		seeded = true;
		return;
	}
	if (!p1602_touch_boot_seed_eligible(hakios_p1568_requested() != 0,
	    hakios_p152_ready() != 0, seeded, stats.downs, stats.events,
	    any_down, irq_low(), bus.transfers, bus.errors)) {
		return;
	}
	seeded = true;
	hakios_exynos_cpufreq_touch();
	say("p1602-touch: boot-quiet seed applied (s6sy761 healthy, 0 touches, fingers=0)\n");
}

static void
touch_thread(void *arg, __unused wait_result_t wr_)
{
	uint32_t steps = (uint32_t)(uintptr_t)arg, step = 0, error;
	uint8_t answer[16];

	say("s6sy761: step 1: map the HSI2C, the PERIC0 clocks and system register, the pins\n");
	alive = ml_io_map(ALIVE_PA, 0x1000);
	if (!alive || !hakios_hsi2c_map(&bus, say)) {
		goto out;
	}
	say("s6sy761: the IRQ pin: CON %x, %s\n", rd(alive, GPA1) & 0xf, irq_low() ? "low (events waiting)" : "high");
	if (++step >= steps) {
		goto out;
	}

	say("s6sy761: step 2: the clocks of USI03 on, USI03 to I2C, its pins to I2C\n");
	hakios_hsi2c_power(&bus);
	say("s6sy761: now: USI03 mode %x, gpp1 CON %x\n", *(volatile uint32_t *)bus.usi, *(volatile uint32_t *)bus.pins);
	if (++step >= steps) {
		goto out;
	}

	say("s6sy761: step 3: the bus reset, at %u kHz from %u MHz\n", bus.bus_hz / 1000, bus.ipclk_mhz);
	hakios_hsi2c_reset(&bus);
	if (++step >= steps) {
		goto out;
	}

	say("s6sy761: step 4: ask the chip at 0x%x\n", CHIP);
	error = chip_read(CMD_BOOT_STATUS, answer, 1);
	/* no answer: cycle the supplies, up to three times; after each, ask every 500 ms for 12 s */
	for (uint32_t cycle = 1; error != 0 && ldo_cycles != 0 && cycle <= 3; cycle++) {
		say("s6sy761: no answer (INT_STAT %x): its supplies switched off and on, cycle %u of 3\n", error, cycle);
		if (!power_cycle()) {
			break;
		}
		for (uint32_t probe = 0; probe < 24 && error != 0; probe++) {
			delay_for_interval(500, NSEC_PER_MSEC);
			error = chip_read(CMD_BOOT_STATUS, answer, 1);
		}
		if (error == 0) {
			say("s6sy761: the chip answers after %u cycle(s) of its supplies\n", cycle);
		}
	}
	if (error != 0) {
		say("s6sy761: no answer (INT_STAT %x): the bus is not working, or the chip has no power (its supplies are "
		    "the PMIC's LDO35 and LDO43%s)\n", error, ldo_cycles ? ", cycled without effect" : "; s6sy761_ldo=0 left them");
		goto out;
	}
	say("s6sy761: boot status %x (%s)\n", answer[0], answer[0] == BOOT_APPLICATION ? "its firmware runs" :
	    answer[0] == 0x10 ? "IN ITS BOOT LOADER: no firmware running" : "unknown");
	if (answer[0] != BOOT_APPLICATION) {
		say("s6sy761: not its application: no sensing asked of it (its firmware would have to be written first)\n");
		goto out;
	}
	if (chip_read(CMD_READ_ID, answer, 3) == 0) {
		say("s6sy761: id %02x %02x %02x\n", answer[0], answer[1], answer[2]);
	}
	if (chip_read(CMD_FW_CHECK, answer, 1) == 0) {
		say("s6sy761: firmware check %x (%s)\n", answer[0], (answer[0] & 0x80) ? "good" : "BAD");
	}
	if (chip_read(CMD_PANEL_INFO, answer, 11) == 0) {
		uint32_t x = (uint32_t)answer[0] << 8 | answer[1], y = (uint32_t)answer[2] << 8 | answer[3];

		say("s6sy761: panel: %u x %u, %u TX x %u RX channels\n", x, y, answer[8], answer[9]);
		if (x > 1 && y > 1) {
			res_x = x, res_y = y;
		}
	}
	if (++step >= steps) {
		goto out;
	}

	say("s6sy761: step 5: sense on, the event queue emptied\n");
	if ((error = chip_write(CMD_SENSE_ON, NULL, 0)) != 0) {
		say("s6sy761: sense on failed (%x)\n", error);
		goto out;
	}
	delay_for_interval(10, NSEC_PER_MSEC);
	(void)chip_write(CMD_CLEAR_EVENTS, NULL, 0);
	if (++step >= steps) {
		goto out;
	}

	if (irq_wanted && irq_start()) {
		say("s6sy761: step 6: the IRQ pin is gpa1-0 (SPI %u, level low): the queue is read when it falls; the "
		    "coordinates are 0-%u x 0-%u\n", TOUCH_SPI, res_x - 1, res_y - 1);
		for (unsigned tick = 1;; tick++) {
			delay_for_interval(1000, NSEC_PER_MSEC);
			p1602_maybe_seed_boot_quiet();
			if (tick % IRQ_MINUTE_TICKS == 0) {
				say("s6sy761: a minute: %llu touches, %llu events, %llu transfers, %llu failed (last %x), "
				    "%llu IRQs\n", stats.downs, stats.events, bus.transfers, bus.errors, bus.last_error, irqs);
			}
			/* give up when more than half of at least 1000 transfers have failed */
			if (bus.errors >= 1000 && bus.errors * 2 > bus.transfers) {
				say("s6sy761: more than half of %llu transfers have failed: giving up\n", bus.transfers);
				irq_stop();
				all_up();       /* (no finger left down for good) */
				break;
			}
		}
	} else {
		say("s6sy761: step 6: watching the IRQ pin every %u ms; the coordinates are 0-%u x 0-%u\n", POLL_MS, res_x - 1,
		    res_y - 1);
		/* up to four rounds of reads per tick while the pin is low */
		for (unsigned tick = 1;; tick++) {
            bool dark=__atomic_load_n(&p148_touch_dark,__ATOMIC_ACQUIRE)!=0;
            bool want=__atomic_load_n(&p148_touch_request,__ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&p148_touch_fault,__ATOMIC_ACQUIRE) &&
                hakios_p148_guarded_off();
            if(dark && !want){
                /* An uncertain OFF is treated as needing restoration.
                 * Bounded retries restore sensing, never replay OFF. */
                bool ok=false;
                for(unsigned tries=0;tries<3 && !ok;tries++){
                    if(chip_write(CMD_SENSE_ON,NULL,0)==0){
                        delay_for_interval(10,NSEC_PER_MSEC);
                        ok=chip_write(CMD_CLEAR_EVENTS,NULL,0)==0;
                    }
                }
                if(ok){
                    uint64_t at=__atomic_exchange_n(&p149_touch_at,0,__ATOMIC_ACQ_REL);
                    if(at)__atomic_fetch_add(&p149_touch_ticks,mach_absolute_time()-at,__ATOMIC_RELAXED);
                    __atomic_store_n(&p148_touch_dark,0,__ATOMIC_RELEASE);
                    __atomic_fetch_add(&p148_touch_ons,1,__ATOMIC_RELAXED);
                }else{
                    __atomic_store_n(&p148_touch_fault,1,__ATOMIC_RELEASE);
                    say("p127148-touch: sense restore uncertain; recovery required\n");
                    all_up();break;
                }
            }else if(dark){
                delay_for_interval(32,NSEC_PER_MSEC);continue;
            }
			__atomic_fetch_add(&p6_touch_poll_checks, 1, __ATOMIC_RELAXED);
			for (int rounds = 0; rounds < 4 && irq_low(); rounds++) {
				if (rounds == 0) __atomic_fetch_add(&p69_touch_pin_low, 1, __ATOMIC_RELAXED);
				__atomic_fetch_add(&p69_touch_event_reads, 1, __ATOMIC_RELAXED);
				read_events();
			}
			if (tick % 250 == 0) p1602_maybe_seed_boot_quiet();
			if (tick % MINUTE_TICKS == 0) {
				say("s6sy761: a minute: %llu touches, %llu events, %llu transfers, %llu failed (last %x)\n",
				    stats.downs, stats.events, bus.transfers, bus.errors, bus.last_error);
			}
			/* give up when more than half of at least 1000 transfers have failed */
			if (bus.errors >= 1000 && bus.errors * 2 > bus.transfers) {
				say("s6sy761: more than half of %llu transfers have failed: giving up\n", bus.transfers);
				all_up();               /* (no finger left down for good) */
				break;
			}
			/* Preserve full-rate motion tracking and immediate wake handling:
			 * only idle, screen-OFF fallback polling is relaxed. 4ms stays
			 * the default, and no IRQ/GIC reconfiguration is attempted. */
			uint32_t interval = POLL_MS;
			bool p126_slack=false;
			if (hakios_display_requested_on() == 0) {
				bool active = false;
				for (unsigned f = 0; f < FINGERS; f++)
					active |= finger_down[f];
				if (!active) {
                    if(want && !irq_low() && hakios_p148_guarded_off()){
                        /* Publish uncertainty before sending OFF. Even a
                         * lost ACK takes the restore path on the next tick. */
                        __atomic_store_n(&p148_touch_dark,1,__ATOMIC_RELEASE);
                        if(chip_write(CMD_SENSE_OFF,NULL,0)==0){
                            __atomic_store_n(&p149_touch_at,mach_absolute_time(),__ATOMIC_RELEASE);
                            __atomic_fetch_add(&p148_touch_offs,1,__ATOMIC_RELAXED);
                        }
                        else __atomic_store_n(&p148_touch_fault,1,__ATOMIC_RELEASE);
                        delay_for_interval(32,NSEC_PER_MSEC);continue;
                    }
					uint32_t off_ms = __atomic_load_n(&p9_touch_off_ms, __ATOMIC_ACQUIRE);
					if (off_ms) interval = off_ms;
					if(hakios_p126_active(P126_TOUCH) && !irq_low()){
						interval=16;hakios_p126_hit(3);
					}
					if(hakios_p126_active(P126_TOUCH_LEEWAY) && !irq_low()){
						p126_slack=true;hakios_p126_hit(4);
					}
				}
			} else {
				bool active = false;
				for (unsigned f = 0; f < FINGERS; f++)
					active |= finger_down[f];
				uint32_t on_ms = p1603_touch_screen_on_poll_ms(
				    hakios_p1568_requested() != 0,
				    hakios_p152_ready() != 0,
				    true,
				    hakios_p123_input_quiet(mach_absolute_time()),
				    active,
				    irq_low());
				if (on_ms > interval) {
					interval = on_ms;
					static bool p1603_touch_logged;
					if (!p1603_touch_logged) {
						p1603_touch_logged = true;
						say("p1603-touch: idle_poll_ms=%u active_poll_ms=%u irq_mode=polled_adaptive\n",
						    on_ms, POLL_MS);
					}
				}
			}
            if(interval>POLL_MS){
                __atomic_fetch_add(&p149_touch_slow_n,1,__ATOMIC_RELAXED);
                __atomic_fetch_add(&p149_touch_slow_ms,interval,__ATOMIC_RELAXED);
            }
			if(p126_slack)delay_for_interval_with_leeway(interval,1,NSEC_PER_MSEC);
			else delay_for_interval(interval, NSEC_PER_MSEC);
		}
	}
out:
	if (step < 6 && steps < 6) {
		say("s6sy761: stopping here (s6sy761_steps=%u)\n", steps);
	}
	thread_terminate(current_thread());
}

/*
 * Boot args: s6sy761=1 enables the driver. s6sy761_steps=N (default 6, see touch_thread()). s6sy761_ldo=0 never
 * switches the supplies. s6sy761_ipclk=MHz sets the HSI2C's input clock (default 400; the other drivers assume
 * 200). s6sy761_irq=1 takes gpa1-0 as SPI 44 instead of polling it; if it cannot be attached, the poller stays.
 * s6sy761_trace=N, s6sy761_pri=N: see above.
 */
void
hakios_s6sy761_init(void)
{
	uint32_t enabled = 0, steps = 6, irq = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("s6sy761", &enabled, sizeof(enabled)) || enabled == 0) {
		return;
	}
	PE_parse_boot_argn("s6sy761_steps", &steps, sizeof(steps));
	PE_parse_boot_argn("s6sy761_ldo", &ldo_cycles, sizeof(ldo_cycles));
	PE_parse_boot_argn("s6sy761_ipclk", &bus.ipclk_mhz, sizeof(bus.ipclk_mhz));
	PE_parse_boot_argn("s6sy761_irq", &irq, sizeof(irq));
	irq_wanted = irq != 0;
	if (steps == 0 || bus.ipclk_mhz < 26 || bus.ipclk_mhz > 400) {
		return;
	}
	PE_parse_boot_argn("s6sy761_trace", &trace_left, sizeof(trace_left));
	{
		/*
		 * s6sy761_pri=N: the polling thread's priority. Default 92 (BASEPRI_PREEMPT, as fb_pri, the display's
		 * presenter). At the kernel's default it lost the processors to the window server under load on two cores,
		 * and a finger's moves came in bursts (seen on the phone: scrolling sticky, long presses by mistake).
		 */
		uint32_t pri = 92;

		PE_parse_boot_argn("s6sy761_pri", &pri, sizeof(pri));
		if (kernel_thread_start_priority((thread_continue_t)touch_thread, (void *)(uintptr_t)steps, (integer_t)pri,
		    &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
}
