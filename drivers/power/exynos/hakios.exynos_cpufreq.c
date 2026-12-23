#define HAKIOS_SOC_FIXED
/*
 * The Galaxy S9's CPU frequency governor: the A55s' (cpucl0) and the M3s' (cpucl1) rates moved with the load, inside
 * the limits Samsung's own kernel keeps, and lowered when the TMU says the cores are hot. Only with cpufreq_gov=1; without
 * it the fixed rates of cpufreq_lit= and cpufreq_big= stay (drivers/soc/exynos/hakios.exynos_acpm.c), as before.
 *
 * How a rate is set. A DVFS request to the APM's ACPM firmware names a domain (2 cpucl0, 3 cpucl1) and a rate in kHz,
 * nothing else (hakios_acpm_dvfs_set; Samsung's cal_dfs_set_rate -> exynos_acpm_set_rate sends the same three words).
 * The voltage is the APM's: it keeps a table of rate and voltage per level ("fvmap", the ASV voltages already in it) and
 * applies the voltage with the rate. Samsung's kernel never sends a voltage for the CPU clusters; it reads the table
 * once (cal-if/fvmap.c) and adds a margin to it only when its command line asks. Neither does this file: it reads the
 * table, logs it, asks only for rates that are in it, and reads each rate back.
 *
 * The levels. From the APM's table when it can be read (hakios_acpm_dvfs_table), else the device tree's (the dm
 * constraints' mif-perf tables of Samsung's tree and the phone's own, which list every level of each cluster):
 *   cpucl0  1950000 1794000 1690000 1456000 1248000 1053000 949000 832000 715000 598000 455000
 *   cpucl1  2886000 2860000 2704000 2652000 2496000 2314000 2106000 2002000 1924000 1794000 1690000 1586000 1469000
 *           1261000 1170000 1066000 962000 858000 741000 650000 598000
 *
 * The limits, as Samsung's kernel keeps them on this phone:
 *   cpucl0  min-freq 455000, max-freq 1950000 (Samsung's tree; the phone's own has no max-freq: the CAL's, the table's top)
 *   cpucl1  min-freq 650000; max-freq 2314000 and policy-max 1794000 in Samsung's tree, max-freq 1794000 in the phone's
 *           own; and by how many M3s are online (the hotplug governor's single/dual/triple/quad_freq, of which the
 *           driver takes the triple's for three): 1 or 2 online 2314000, 3 or 4 online 1794000
 * So stock Android on this phone never runs the M3s above 1794000 with all four online, and above 2314000 never at all
 * (2704000, the S9's advertised top, and 2886000 are in the table and nowhere allowed). The ceiling here: for the M3s
 * the online count's limit, and by default no more than 1794000 in any case (the phone's tree's max-freq;
 * cpufreq_gov_big_max= may raise it as far as the online count's limit, never further); for the A55s 1794000 by default
 * (cpufreq_gov_lit_max= up to 1950000). The floors: the M3s' min-freq; the A55s' 1053000 by default, not 455000, because
 * core 0, which runs the loader's UFS service, is an A55 the scheduler does not see: its load is not counted here.
 *
 * The heat, as Samsung's thermal zones treat it: BIG cooled from 83 C (big-control-temp, the power allocator, polled
 * every 50 ms once there) and its cores taken away at 96 (hotplug_out_threshold, back at 91); LITTLE's first frequency
 * trip at 76 (little-alert1); "hot" at 115 for both. The frequencies of each trip are in the bootloader's ECT, not in the
 * source, so this file has its own, in the same places: every second, a zone at its control point (83 BIG, 76 LITTLE)
 * or above loses one level of its cluster's ceiling, and gets one back once 5 degrees under it (the trips' hysteresis);
 * at 96 or above the cluster goes to its lowest level at once (the slowest at or above min-freq: never under what
 * Samsung's kernel uses). The temperatures are the TMU driver's, asked of it directly (hakios_exynos_tmu_zone_mc(): its
 * last reading of the BIG and LITTLE zones, with tmu=1 or more). They were read through kern.hakios.temp.big_mc and
 * little_mc (kernel_sysctlbyname) at first, which on the phone gave nothing ("temp big - lit - C" all through main-1102
 * while the TMU logged 90 C and more); the sysctl's answer is still logged once, beside the direct reading. Without
 * temperatures (no tmu=, or not read yet) the M3s stay at or below 1794000 whatever the online count. tmu=3 ends the run
 * at 110 C as before; this changes nothing there.
 *
 * The load. Every cpufreq_gov_ms (40 ms by default, 20 to 200) each core's idle time from the scheduler
 * (ml_cpu_idle_time, as cpuload= reads it); a cluster's load is its busiest core's share of the window it was not idle.
 * The rate wanted is the one at which that core would be 60% busy (the current rate times load / 60; gov_target=), rounded
 * up to a level. Up at once, and a core 90% busy or more (its real need unknown: it had no time left to show it) goes at
 * least to the cluster's touch-boost rate in one step (Android's interactive governor's hispeed_freq); down only after
 * five windows in a row want less (about 200 ms; gov_down=). It was 75% and three windows: on the phone the
 * M3s sat at 650 MHz with 20 to 40% load, and the display's presenter took 4.2 ms to copy a frame instead of 1.6 ms.
 *
 * The boosts. What the load cannot see coming, raised before the load shows it:
 *   touch  every finger event of the touch screen (hakios.s6sy761.c, its polling thread, hakios_exynos_cpufreq_touch())
 *          holds the M3s at 1469000 or more and the A55s at 1690000 or more until gov_boost_ms (300) after the last one;
 *   frames while the display's presenter is given frames (MiniIOMobileFramebuffer.cpp present(),
 *          hakios_exynos_cpufreq_frame()), a frame in the last 100 ms: the M3s at 1261000 or more (gov_frame_big=).
 * The caller only stamps the time, counts, and wakes this file's thread (thread_wakeup) when no boost of its kind was
 * running; it never asks the APM itself, never waits, never takes a lock. The thread, woken between its windows, raises
 * whichever cluster is under its boost at once, then goes back to waiting out the window; the load is measured over the
 * whole window as before. A boost is a floor only: it is clamped by everything that clamps the load's rate -- the
 * ceiling, the online count's limit, 1794000 without temperatures, the thermal ceiling, the lowest level at 96 C -- and
 * when it ends the rate comes down as the load's would (the down windows).
 * A core that has never been idle
 * since start is taken as not started (a core the kernel was not given, or not yet: the loader's core 0 until its
 * handover with core0=1): it counts neither for the load nor as online. Every change is read back from the APM (hakios_acpm_dvfs_get); a rate read back above the ceiling is logged
 * and the next level down asked for. The APM of the S9 answers FREQ_GET with 0 for both CPU domains (main-1102 and the
 * fixed-rate runs before it: "dvfs: the M3s (cpucl1): 0 kHz (0) -> asked 2106000 kHz (0) -> now 0 kHz (0)"; Samsung's
 * own cpufreq driver reads its rate from the CAL's cache, never from the APM). Taken as a rate, that 0 stopped the
 * governor dead: decide() skips a cluster whose rate is 0, so nothing after the first request was ever asked for, the
 * thermal ceilings included. A 0 is therefore "not said": the rate asked for is the rate, the APM's answer to the
 * request itself is logged (its four words, for the first changes), and the rate the cores really run at is measured
 * once a log line (measure_mhz(): a chain of dependent additions, one a cycle on both the A55 and the M3, timed on a
 * core of each cluster with interrupts off for a fraction of a millisecond).
 *
 * The log: at start the table, the limits and the rates found; then once a second (cpufreq_gov_log=SECONDS; 0: none)
 *   cpufreq_gov: 12 s: lit 1248 MHz load 31% (avg 22%, 2 online, 1794 max, measured 1251) | big 1586 MHz load 64% (avg
 *       58%, 4 online, 1794 max, measured 1590) | temp big 52.1 lit 48.0 C | 9 changes | boost: 41 touch, 58 frames, 2
 *       raised, touch on
 * (a rate is "asked" when the APM does not say it, "?" measured when no core of the cluster could be measured; the boost
 * part: the touch events and frames of that second, how many times a boost raised a cluster, which boosts hold now --
 * "touch", "frames", both, or "off" -- so boosts are said once a second at most, never one line each)
 * to the loader's log (loader_log_line), which printf does not reach.
 *
 * The scion governor (gov_policy=3; hakios.scion_gov.c has its control law, EXYNOS_SCION_GOV in the SoC's table its numbers):
 * what usb-1104.log said (a second per line, 12,000 seconds of use) is that with a finger moving the M3s are at 1794000
 * already, 93% of the seconds, the busiest core 78% busy there, and that heat never moved that ceiling (78 C at most). So what
 * is left is the first moments of a gesture and what stock allows above 1794000: 2314000 with at most two M3s running. Here
 * the other two are parked (no longer recommended to the scheduler, in WFI: stock powers them off, which this kernel cannot do
 * yet, so their leakage stays and the temperature has the last word). gov_policy=2 is the same law without parking.
 * gov_policy=4 is 2 with the frames setting the M3s' touch floor (scion_pace()): the display's presenter is the one place that
 * sees a frame miss its refresh, and iOS does not report its frames' deadlines here (kernel PR 210). A frame over LATE_MS after the
 * last is late; content that moves at 30 frames a second under a finger reads as late too and takes the floor to the ceiling, for as long as the finger stays.
 * A finger coming down (hakios_exynos_cpufreq_fingers()) puts the M3s at their ceiling for 120 ms; the touch floor holds while
 * a finger is down, however still, at most 5 s after its last event. The frame floor is for frames under 50 ms apart: an idle
 * screen presents ten a second, and policy 1 held the M3s at 1261000 for them. The window is 20 ms while a boost holds.
 *
 * The numbers to compare the policies by, under any of them (gov_stat=0: none), a line after any second with something to say,
 * counted since the line before:
 *   (the log's prefix, then) stat 12 s: policy 2 | big ms 310 40 90 560 0, lit ms 900 100 | sat big 3 lit 0 of 41 | rev big 1 lit 0 | sum big
 *       140% lit 6% | raise 1 avg 410 us max 410 | top 1 avg 2 ms max 2, 0 missed | acpm 6 avg 180 us max 310 | fingers 420 ms | few 0 ms | cooled 0
 * "big ms": time below 1261 MHz, below 1469, below 1794, at 1794, above it; "lit ms": at 1053 MHz or below, above. "sat": windows
 * with a core 90% busy or more while the cluster was below its ceiling, of all windows (the governor behind the load).
 * "rev": rates raised within 300 ms of falling. "sum": the cores' busy shares added up (a thread moving among the cores shows
 * less on the busiest than it needs). "raise": from a gesture's first event to the M3s at its floor; "top": to their ceiling
 * ("missed": not within a second). "acpm": time in each change's requests. "fingers": time with a finger down. "few": with M3s parked. "cooled": thermal ceiling moves.
 *
 * Status: the load governor run on the phone (ACPM takes the requests, the measured MHz match them, the temperatures are
 * read), with the touch and frame boosts, the 60% target and the five down windows (kernel PR 158): the S9's default,
 * cpufreq_gov=1.
 *
 * Boot-args:
 *   cpufreq_gov=1            run it (0, or none: the fixed rates of cpufreq_lit= and cpufreq_big=)
 *   cpufreq_gov_ms=<ms>      the load window (20 to 200; 40)
 *   cpufreq_gov_log=<s>      a summary line this often (0: none; 1)
 *   cpufreq_gov_lit_max=<kHz>, cpufreq_gov_big_max=<kHz>   the ceilings (at most 1950000 and the online count's limit)
 *   cpufreq_gov_lit_min=<kHz>, cpufreq_gov_big_min=<kHz>   the floors (at least 455000 and 650000)
 *   gov_boost_big=<kHz>      the M3s' floor while touched (1469000; 0: no touch boost for them)
 *   gov_boost_lit=<kHz>      the A55s' floor while touched (1690000; 0: none)
 *   gov_boost_ms=<ms>        how long the touch boost holds after the last finger event (300; 0: no touch boost)
 *   gov_frame_big=<kHz>      the M3s' floor while frames come (1261000; 0: no frame boost)
 *   gov_frame_ms=<ms>        a frame this recent keeps the frame boost on (100; 20 to 1000)
 *   gov_target=<percent>     the busiest core's share wanted at the new rate (60; 30 to 95)
 *   gov_down=<windows>       windows in a row that want less before the rate comes down (5; 1 to 50)
 *   gov_wake=1               a finger coming down asks for the GPU's frame floor at once, before the first frame needs it (off)
 *   gov_policy=<n>           1 the policy above; 3 the scion governor; 2 scion without parking; 4 that with frame pacing (1 for now)
 *   gov_stat=<n>             the line of numbers to compare by (1; 0: none)
 *   cpufreq_ocp=1            the PMIC's CPU over-current warning on, and with it Samsung's star2lte limits for the M3s:
 *                            1924000 with three or four online, 2314000 with one or two (see big_online_limit()'s OCP note)
 *   cpufreq_gov_big_oc=<kHz> with cpufreq_ocp=1: the M3s' ceiling whatever the number online, past Samsung (at most 2704000)
 *
 * Sources (Samsung's kernel for the S9, Scion-Project/android_kernel_samsung_exynos9810, lineage-24.0 at e5906667068e,
 * and Silicium's Resources/DTBs/starlte.dts, the phone's own tree): arch/arm64/boot/dts/exynos/
 * exynos9810-starlte_eur_open_26.dts (cpufreq { domain@0, domain@1 }: min-freq, max-freq, policy-max, the mif-perf
 * tables; hotplug_governor: single/dual/triple/quad_freq; thermal-zones BIG and LITTLE; BIG@10070000's hotplug
 * thresholds; acpm's fvmap_offset), drivers/cpufreq/exynos-acme.c (init_domain: max-freq over the CAL's; init_table: the
 * levels outside the limits left out; set_policy), drivers/soc/samsung/exynos-hotplug_governor.c (get_hpgov_maxfreq: the
 * limit per online count), drivers/soc/samsung/cal-if/cal-if.c (cal_dfs_set_rate), acpm_dvfs.c (exynos_acpm_set_rate:
 * domain, rate, FREQ_REQ), fvmap.c and fvmap.h (the table and its layout), exynos9810/acpm_dvfs_exynos9810.h (the
 * indexes), drivers/soc/samsung/acpm/acpm.c (plugins_init) and fw_header/ (the plugin and initdata layouts). All GPL:
 * read for these facts, not one line copied.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/hakios_p125.h>
#include <sys/proc.h>
#include <sys/random.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.exynos_acpm.h>
#include <sys/hakios.exynos_soc.h>
#include <sys/hakios.scion_gov.h>
#include "hakios.p12_thermal.h"
#include "hakios.p12781_active.h"
#include "hakios.p12713_floor.h"
#include "hakios.thermal_provider.h"
#include "hakios.p1563_window.h"
extern void hakios_p1566_account_enable(void);
extern unsigned hakios_p1567_account_read(unsigned cpu,uint64_t *ticks,uint64_t *epoch);
extern uint64_t hakios_p1567_shadow_info(bool calls);
extern void hakios_p1566_shadow_config(uint32_t bigmask,bool boosted);
extern uint64_t hakios_p1566_shadow_count(unsigned which,bool diff);
#include "hakios.p12714_policy.h"
#include "hakios.p152_policy.h"
#include "hakios.p1546_policy.h"
#include "hakios.p1592_thermal.h"
#include "hakios.p1593_power.h"
#include "hakios.p1594_bus.h"
#include "hakios.p1595_mif.h"
#include "hakios.p1596_mif676.h"
#include "hakios.p1596_diag.h"
#include "hakios.p1603_little_idle.h"
#include "hakios.p8_soc_snapshot.h"
#include <sys/hakios.exynos9810_mem.h>
#include "hakios.p1605_psci3b2.h"
_Static_assert((uint64_t)P1605_TRAMP_RESERVED_PA == EXYNOS9810_MEM_PSCI_TRAMP_PA &&
    (uint64_t)P1605_TRAMP_RESERVED_END == EXYNOS9810_MEM_PSCI_TRAMP_END &&
    EXYNOS9810_MEM_SIZE(PSCI_TRAMP) >= 0x1000ULL,
    "P1605 trampoline must match socs/exynos9810/include/hakios.exynos9810_mem.h");
extern struct hakios_p1605_3b2_state hakios_p1605_3b2;
extern void hakios_p1605_get_vectors(uint64_t *low_reset_pa, uint64_t *resume_pa);
extern bool hakios_p1605_tramp_init(uint64_t target_pa, uint64_t reserved_pa, uint64_t reserved_end,
    uint64_t *tramp_pa_out, uint32_t *tramp_src_out);
extern void hakios_p1605_tramp_snapshot(uint32_t slot, struct hakios_p1605_tramp_data *out);
extern void hakios_p1605_core_on(uint32_t slot);
extern void hakios_p1605_trace_snapshot(struct hakios_p1605_resume_trace *out, bool disarm);
extern void hakios_p1605_fault_read(uint64_t *valid, uint64_t *esr, uint64_t *elr, uint64_t *far, uint64_t *src);
extern void gic_v3_irq_signal(uint32_t phys_id);
extern uint32_t gic_v3_spi_move(int from_cpu, int to_cpu);
extern uint32_t hakios_p1605_gic_v2_target_for_phys(uint32_t phys_id);
extern uint32_t psci_smp_hvc;
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern int hakios_p1603_lit455_set(uint32_t khz, uint32_t answer[4]);
extern int hakios_p1606_mif_set(uint32_t khz);
extern int hakios_p1606_int_set(uint32_t khz);
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/errno.h>

extern void loader_log_line(const char *line);
extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);
extern uint32_t hakios_cpu_exit_mask;  /* GenericARMPE.cpp: the cores sleep_cores= is taking off */
extern int kernel_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
/* the TMU driver's last reading of a zone (0 BIG, 1 LITTLE), millidegrees; -273000 before one or without the driver */
extern int32_t hakios_exynos_tmu_zone_mc(unsigned zone);
extern uint64_t hakios_exynos_tmu_age_ms(void);       /* since its last reading */
extern int hakios_battery_temperature(void); /* battery thermistor Celsius, -273 if unavailable */
extern int32_t hakios_exynos_tmu_zone_now_mc(unsigned zone);
extern void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores);
extern void *cpu_to_processor(int cpu);
extern void *thread_bind(void *processor);
extern int thread_block(void *continuation);
/* (kern/sched_prim.h, not included: its thread_block and thread_bind are declared above as this file has used them) */
extern wait_result_t assert_wait_deadline(event_t event, wait_interrupt_t interruptible, uint64_t deadline);
extern kern_return_t thread_wakeup_prim(event_t event, boolean_t one_thread, wait_result_t result);

#define LEVELS_MOST     32
#define TARGET_LOAD     60      /* percent: the busiest core's share wanted at the new rate (gov_target=) */
#define DOWN_WINDOWS    5       /* windows in a row that want less before the rate comes down (gov_down=) */
#define SATURATED       90      /* percent: a core this busy goes at least to its cluster's touch-boost rate at once */
#define NOT_READ_MC     (-273000)
#define HOT_CUT_MC      96000   /* BIG's hotplug_out_threshold: the cluster to its lowest level */
#define HYSTERESIS_MC   5000
#define NO_TEMP_BIG_MAX 1794000 /* without temperatures, the M3s no faster than this */
#define ANSWERS_LOGGED  8       /* changes whose APM answer is logged, per cluster */
#define SPIN_LOOPS      8192    /* measure_mhz(): 32 additions each, 262144 cycles (0.1 to 0.6 ms) */
#define BOUNCE_MS       300     /* a rate raised within this of falling has bounced */
#define RES_BUCKETS     5
#define BURST_MS        120     /* the M3s at their ceiling after a finger comes down */
#define HOLD_MS         5000    /* a finger held still keeps the touch floor this long after its last event */
#define BOOST_WINDOW_MS 20      /* the load window while a boost holds */
#define LATE_MS         25      /* one and a half refreshes at 60 Hz */
#define MOVING_MS       50      /* frames closer than this are moving something */

static int say(const char *format, ...) __printflike(1, 2);

static int
say(const char *format, ...)
{
	char line[320];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	loader_log_line(line);
	return printf("%s", line);
}

static struct cluster {
	const char *name;               /* "lit", "big" */
	const char *zone;               /* the TMU's sysctl (logged once, beside the direct reading) */
	unsigned tmu_zone;              /* the TMU driver's zone: 0 BIG, 1 LITTLE */
	uint32_t index;                 /* the ACPM DVFS domain */
	uint32_t affinity;              /* MPIDR [15:8] of its cores */
	int32_t control_mc;             /* where Samsung starts to cool it */
	uint32_t dt_min, dt_max;        /* the device tree's limits (see the head) */
	const uint32_t *dt_levels;
	uint32_t n_dt_levels;
	uint32_t levels[LEVELS_MOST];   /* the fastest first */
	uint32_t n;
	uint32_t floor, ceiling;        /* kHz: boot-args within the device tree's limits */
	uint32_t thermal;               /* the thermal ceiling, a level index (0: none) */
	uint32_t cur;                   /* kHz, as read back, or as asked when the APM says 0 */
	bool asked;                     /* cur is the rate asked for: the APM's FREQ_GET said 0 */
	uint32_t measured;              /* MHz, measure_mhz()'s last (0: not measured) */
	uint32_t load, online, low_windows;
	uint32_t load_sum, windows;     /* this second's */
	uint32_t lowest;                /* the slowest level at or above the device tree's min-freq: as low as the heat takes it */
	uint32_t changes, errors;
	int32_t temp_mc;
	uint32_t touch_khz, frame_khz;  /* the boosts' floors (0: none), before the ceiling clamps them */
	uint32_t boost_floor;           /* the last boost_floor() (kHz; 0: no boost on) */
	/* scion */
	uint32_t scion_touch, scion_safe;       /* the touch floor, the rate with no temperature to trust */
	bool burst;                     /* to the ceiling when a finger comes down */
	struct scion_rate rate;
	/* the numbers to compare by, under any policy (the stat line) */
	uint32_t res_khz[RES_BUCKETS - 1]; /* the buckets' upper ends */
	uint64_t res[RES_BUCKETS], rate_since; /* time at each, since the last change or line */
	uint64_t last_down;
	uint32_t sat, stat_windows, reversals, sum_now, cooled;
	uint32_t core_load[SCION_BIG_CORES];    /* the window's, busiest first */
	uint64_t sum_sum;
} clusters[2];

static const uint32_t lit_dt[] = {
	1950000, 1794000, 1690000, 1456000, 1248000, 1053000, 949000, 832000, 715000, 598000, 455000,
};
static const uint32_t big_dt[] = {
	2886000, 2860000, 2704000, 2652000, 2496000, 2314000, 2106000, 2002000, 1924000, 1794000, 1690000, 1586000, 1469000,
	1261000, 1170000, 1066000, 962000, 858000, 741000, 650000, 598000,
};

static uint32_t window_ms = 40, log_seconds = 1, target_load = TARGET_LOAD, down_windows = DOWN_WINDOWS;

/*
 * The boosts (see the head). The stamps and counts are written by the touch screen's thread and the display's presenter,
 * read by this file's thread: plain 64- and 32-bit atomics, no lock. boost_event is what the thread waits on.
 */
static uint32_t boost_ms = 300, frame_ms = 100;
static uint64_t boost_span, frame_span;         /* the same in mach_absolute_time units */
static uint32_t frames_late, frames_on_time;    /* scion_pace()'s, since the last window */
static uint64_t late_span;
static uint64_t frame_gap, moving_span;         /* the last two frames apart; scion's frame floor is for frames closer than moving_span */
static uint64_t touch_last, frame_last;         /* the last finger event's and frame's time (0: none yet) */
/* P12: optional, fully reversible smooth-animation efficiency A/B.
 * Never modify the frame callbacks, CA/GL presents, touch floor, scheduler
 * core count, thermal ceilings, or ACPM voltage. 0=existing governor. */
static uint32_t p12_cpu_mode, p12_frame_streak;
static uint64_t p12_late_until;
static uint64_t p12_eligible_windows, p12_scaled_windows, p12_touch_bypass,
    p12_late_bypass, p12_static_bypass;
static bool p1593_on, p1594_on, p1595_on, p1596_on, p1603_on;
static uint32_t p1603_lit455_active, p1603_lit455_fault;
static uint64_t p1603_lit455_entries, p1603_lit455_errors;
static uint64_t p1593_active_last, p1593_static_frames_ignored, p1593_bg_storm_clamps;
static struct p1594_fg_tracker p1594_fg_st;
static struct p1594_bus_state p1594_bus_st = {
	false, false, 0u, 0u, 0u,
	P1594_INT_AWAKE_KHZ, P1594_DISP_AWAKE_KHZ, P1594_FSYS0_AWAKE_KHZ
};
static LCK_GRP_DECLARE(p1594_bus_grp, "p1594-bus");
static LCK_MTX_DECLARE(p1594_bus_lock, &p1594_bus_grp);
static thread_call_t p1594_bus_wake_call;
static unsigned p1594_bus_active, p1594_bus_scaled, p1594_bus_wake_req;
static uint32_t p1594_pub_big_floor = P1594_BIG_DEFAULT_FLOOR_KHZ;
static uint32_t p1594_pub_int_khz = P1594_INT_AWAKE_KHZ;
static uint32_t p1594_pub_disp_khz = P1594_DISP_AWAKE_KHZ;
static uint32_t p1594_pub_fsys0_khz = P1594_FSYS0_AWAKE_KHZ;
static unsigned p1594_pub_enters, p1594_pub_wakes, p1594_pub_fault;
static uint64_t p1594_bus_enter_at, p1594_bus_total_ns, p1594_storm_lit_clamps;
static struct p1595_mif_state p1595_mif_st = {
	false, false, false, P1595_MIF_AWAKE_KHZ, 0u, 0u, 0, 0
};
static unsigned p1595_pub_fvp_ready, p1595_pub_mif_scaled, p1595_pub_mif_enters, p1595_pub_mif_wakes, p1595_pub_mif_fault;
static uint32_t p1595_pub_mif_khz = P1595_MIF_AWAKE_KHZ;
static int p1595_pub_fvp_err, p1595_pub_set_err;
static uint64_t p1595_mif_enter_at, p1595_mif_total_ns, p1595_storm_park_locks;
static uint64_t p1596_ufs_quiet_skips;
static unsigned p1595_mfc_idle_retries;
extern boolean_t ml_at_interrupt_context(void);
void hakios_p1594_bus_wake_sync(void);
static struct p1606_active_bus_state p1606_bus_st = {
	false, false, 0u, 0u, 0u, 0,
	P1595_MIF_AWAKE_KHZ, P1594_INT_AWAKE_KHZ, P1594_FSYS0_AWAKE_KHZ
};
static unsigned p1606_bus_active, p1606_bus_wake_req;
static void p1594_bus_wake_async(void);
static void p1606_bus_wake_async(void);

static uint32_t touch_count, frame_count;       /* this second's, for the summary */
static uint32_t boost_raises;                   /* this second's: times a boost raised a cluster's rate */
static bool gov_running;
static int boost_event;

/* the policy (see the head): written by the boot-arg and kern.hakios.gov_policy, read by this file's thread */
static uint32_t gov_policy = 1;
static uint32_t gov_stat = 1;
static uint64_t burst_span, hold_span;
static uint32_t p1277_active_permission,p1277_active_enabled,p1277_psci_permission,p1277_g2_permission;
/* Serialize policy admission on sleepable sysctl paths; never take this
 * mutex in input/IRQ, recount or per-driver consumers. Lock order is
 * admission -> auto mutex -> gate spin (never the reverse). */
static LCK_GRP_DECLARE(p1277_admission_group,"p1277-admission");
static LCK_MTX_DECLARE(p1277_admission_lock,&p1277_admission_group);
static bool p1277_auto_blocks(void);
static uint32_t p1533_phase,p1533_cancel,p1533_ufs_refs,p1533_io_abort,p1533_overlap,p1533_transition,p1533_dvfs_error;
static uint64_t p1533_ufs_last;
/* First reservation for the current awake ticket; published before ref release. */
static uint32_t p1534_io_claim,p1534_io_ready,p1534_io_errors,p1534_io_pid,p1534_io_op,p1534_io_part;
static uint64_t p1534_io_at,p1534_io_end,p1534_io_tid,p1534_io_task,p1534_io_bytes;
static int p1534_io_error;
/* Read-only overlap witness: even epoch = no governor LITTLE request in flight. */
static uint64_t p1535_rate_epoch,p1535_io_epoch_a,p1535_io_epoch_z,p1535_sample_epoch,p1535_sample_at,p1535_probe_epoch,p1535_probe_sample_at;
static uint32_t p1535_sample_seq;
/* One explicit fixed-file worker per boot; no exception for native I/O. */
static unsigned p1536_used,p1536_stage,p1536_ticket,p1536_seq,p1536_qualified,p1536_long;
static uint64_t p1536_tid,p1536_task,p1536_payload_hash;
static uint32_t p1536_pid,p1536_payload_seen;
static uint32_t p1535_io_khz_a,p1535_io_khz_z,p1535_probe_claimed,p1535_probe_inflight;
static void p1534_rate_observe(uint64_t now,uint32_t khz);
static void p1540_rate_ack_observe(uint64_t now,uint32_t khz);
static bool p1533_busy(void){unsigned s=__atomic_load_n(&p1533_phase,__ATOMIC_ACQUIRE);return (s>=1 && s<=3)||s==6;}
static uint32_t p1533_floor(uint64_t now);
static void p1277_admission_exit(bool *held){if(*held)lck_mtx_unlock(&p1277_admission_lock);}
#define P1277_ADMISSION(enter,legacy) \
    bool p1277_admission_held __attribute__((cleanup(p1277_admission_exit)))=false; \
    if(enter){ \
        if(!lck_mtx_try_lock(&p1277_admission_lock))return EBUSY; \
        p1277_admission_held=true; \
        if((legacy) && (p1277_auto_blocks() || p1533_busy()))return EBUSY; \
    }
static uint64_t p1277_short_boost,p1277_short_burst;
static bool p12781_profile,p1279_profile,p1463_repair_boot;
static uint64_t p12781_tail_hits,p12781_tail_bypass;
static uint64_t p12_tail_reason[2][7],p12_tail_decisions[2];
static uint32_t p12_big_touch,p12_big_frame;
/* Rev13 lower-only OFF ceiling; independent of floor/lease ownership. */
static uint32_t p13_big_off_cap;
static uint64_t p13_big_cap_hits;
SYSCTL_DECL(_kern_hakios);
#include "hakios.p1596_diag_impl.h"
static int p12713_big_off_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p13_big_off_cap,__ATOMIC_ACQUIRE)/1000;
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v!=0 && v!=1066 && v!=858)return EINVAL;
    if(v && (!p1279_profile || gov_policy!=2))return EPERM;
    if(v){
        bool found=false;
        for(unsigned i=0;i<clusters[1].n;i++)if(clusters[1].levels[i]==(uint32_t)v*1000u)found=true;
        if(!found)return ENOTSUP;
    }
    __atomic_store_n(&p13_big_off_cap,(uint32_t)v*1000u,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12713_big_off,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12713_big_off_sysctl,"I","Rev13 lower-only BIG OFF cap MHz 0/1066/858");

static bool p1277_active_now(void){
    return __atomic_load_n(&p1277_active_enabled,__ATOMIC_ACQUIRE)!=0;
}
static uint64_t p1277_boost_span(void){return p1277_active_now()?p1277_short_boost:boost_span;}
static uint64_t p1277_burst_span(void){return p1277_active_now()?p1277_short_burst:burst_span;}
static uint32_t p1277_touch_floor(struct cluster *c,uint32_t stock){
    if(!p1277_active_now())return stock;
    if(c==&clusters[0])return MIN(stock,1456000u);
    if(gov_policy==2 && __atomic_load_n(&p12_big_touch,__ATOMIC_ACQUIRE))return MIN(stock,1261000u);
    return stock;
}
static uint32_t big_cores = SCION_BIG_CORES;    /* the M3s the scheduler may use */
static struct scion_park park;
static struct scion_pace pace;
static uint32_t gov_wake;
static enum scion_state dev_state = SCION_STATIC;
static uint64_t dev_since, dev_ms[SCION_STATES];
static uint64_t few_since, few_time;
static const struct scion_soc scion_soc = EXYNOS_SCION_GOV;
static uint32_t fingers;                        /* how many are down (hakios_exynos_cpufreq_fingers()) */
static uint64_t finger_edge;                    /* when one last came down */
static uint64_t ramp_began;                     /* a gesture's first event, until the M3s reach their ceiling or a second passes */
static bool ramp_raised;
static uint64_t finger_since;                   /* since when a finger is down (0: none), for the stat line */
static uint64_t finger_time;
/* P12.4: independent CPU floor-only lease. 1/2 LITTLE; 3/4 boost.
 * No voltage, core count, scheduler mask or ceiling change. */
static uint32_t p124_cpu_mode;
static bool p124_enabled;
static uint64_t p124_cpu_until, p124_cpu_effective, p124_cpu_bypass;
static uint32_t p124_cpu_reason;
static int32_t p1241_initial_big,p1241_initial_lit,p1241_initial_gpu;
extern bool hakios_p124_ufs_safe(void);
extern bool hakios_p124_ufs_busy(void);
extern void hakios_p124_gpu_touch(void);
extern void hakios_p127_psr_poll(void);

/* P12.3 GPU floor trial: read-only input proof, no new input hook or
 * boost policy. Missing governor/touch evidence means NOT quiet. */
bool hakios_p123_input_quiet(uint64_t now);
bool
hakios_p123_input_quiet(uint64_t now)
{
    if (!__atomic_load_n(&gov_running, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&fingers, __ATOMIC_ACQUIRE) != 0)
        return false;
    uint64_t last=__atomic_load_n(&touch_last,__ATOMIC_ACQUIRE), span=0;
    if (!last || now < last) return false;
    nanoseconds_to_absolutetime(3000ull * NSEC_PER_MSEC,&span);
    return now-last >= span;
}
/* Short settled-input proof only for the independent 338MHz animation
 * floor. Does not weaken Composite69's 3s input guard. */
bool hakios_p12713_anim_ready(uint64_t now);
bool hakios_p12713_anim_ready(uint64_t now){
    uint64_t last=__atomic_load_n(&touch_last,__ATOMIC_ACQUIRE),span=0;
    nanoseconds_to_absolutetime(200ull*NSEC_PER_MSEC,&span);
    return __atomic_load_n(&gov_running,__ATOMIC_ACQUIRE) && !__atomic_load_n(&fingers,__ATOMIC_ACQUIRE) &&
        last && now>=last && now-last>=span &&
        __atomic_load_n(&p12_frame_streak,__ATOMIC_ACQUIRE)>=12 &&
        now>=__atomic_load_n(&p12_late_until,__ATOMIC_ACQUIRE);
}
static struct {
	uint32_t raise_n, top_n, top_missed, acpm_n;
	uint64_t raise_sum, raise_max, top_sum, top_max, acpm_sum, acpm_max;
} nums;

SYSCTL_DECL(_kern_hakios);
/* P9: bounded transient M3 boost cap on display wake. Opt-in, never
 * increases frequency or defeats a thermal/online ceiling. This is NOT
 * physical CPU power-down or CPU_SUSPEND. */
static uint32_t p9_wake_guard;
static uint64_t p9_wake_until;
static int p9_previous_display = -1;
extern int hakios_display_requested_on(void);
static int
p9_wake_guard_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    int v=(int)__atomic_load_n(&p9_wake_guard,__ATOMIC_RELAXED);
    int err=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(err || req->newptr==USER_ADDR_NULL)return err;
    if(v<0 || v>1)return EINVAL;
    __atomic_store_n(&p9_wake_guard,(uint32_t)v,__ATOMIC_RELEASE);
    /* Establish the correct baseline rather than capping at enable time. */
    p9_previous_display=hakios_display_requested_on();
    p9_wake_until=0;
    say("p9-cpu: display_wake_guard=%d duration_ms=4000 "
        "BIG_ceiling_khz=1469000 thermal_caps_preserved=1 CPU_OFF=0\\n",v);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p9_wake_guard,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p9_wake_guard_sysctl,"I","P9 optional 4s lower-only BIG boost cap on display wake");
#include "hakios.p4_cpu_lab.h" /* P4: scheduler-idle and frame cadence, read-only */
#include "hakios.p6_lab.h" /* P6: integrated opt-in wake-proxy and policy shadow */
#include "hakios.p7_cpu_lab.h" /* P7: ring-buffered base CPU idle/wake audit */
static bool touch_held(uint64_t now);
static bool interactive(uint64_t now);
static uint32_t ceiling_now(struct cluster *c); /* P8 uses the real post-thermal ceiling */
#include "hakios.p8_unified_lab.h" /* P8: 512-row, 10-group passive timeline */
#include "hakios.p610_gov_diag.h" /* P6.10 pure passive state classifier */
/* Governor-owned single-thread counters. Never evaluated in the IRQ/frame callback. */
static struct s9_p610_window p610_stats;
static uint32_t p610_last_phase=~0u,p610_was_on;
static uint64_t p610_frame_seen;

static bool
boost_on(uint64_t last, uint64_t span, uint64_t now)
{
	return last != 0 && span != 0 && now - last <= span;
}

/* a finger event (hakios.s6sy761.c): the stamp, and the thread woken when the touch boost was not already on */
void
hakios_exynos_cpufreq_touch(void)
{
	uint64_t now, before;

	if (__atomic_load_n(&p4_mode, __ATOMIC_RELAXED) != 0)
		__atomic_fetch_add(&p4_touch_count, 1, __ATOMIC_RELAXED);
	if (__atomic_load_n(&p6_mode, __ATOMIC_RELAXED) != 0)
		__atomic_fetch_add(&p6_touch_events, 1, __ATOMIC_RELAXED);
	if (!__atomic_load_n(&gov_running, __ATOMIC_ACQUIRE) || boost_span == 0) {
		return;
	}
	now = mach_absolute_time();
	/* Any real touch immediately withdraws the no-finger thermal experiment. */
	__atomic_store_n(&p12_frame_streak, 0, __ATOMIC_RELEASE);
	before = __atomic_exchange_n(&touch_last, now, __ATOMIC_RELEASE);
	__atomic_store_n(&p1593_active_last, now, __ATOMIC_RELEASE);
	p96d_note_wake(P96D_SRC_TOUCH);
	p1594_bus_wake_async();
	p1606_bus_wake_async();
	hakios_p124_gpu_touch();
	hakios_p127_stop(7);
	if(__atomic_load_n(&p124_cpu_mode,__ATOMIC_RELAXED)<=2)
	    __atomic_store_n(&p124_cpu_until,0,__ATOMIC_RELEASE);
	__atomic_fetch_add(&touch_count, 1, __ATOMIC_RELAXED);
	if (!boost_on(before, p1277_boost_span(), now)) {
		__atomic_store_n(&ramp_began, now, __ATOMIC_RELEASE);
		if (__atomic_load_n(&p6_mode,__ATOMIC_RELAXED))
			__atomic_fetch_add(&p6_boost_requests,1,__ATOMIC_RELAXED);
		(void)thread_wakeup_prim((event_t)&boost_event, FALSE, THREAD_AWAKENED);
	}
}

/*
 * How many fingers are down now, after the touch screen's thread has changed it (hakios.s6sy761.c; all up when it gives up on
 * the bus). One coming down wakes this file's thread even with the touch boost on: the burst is new. No wait, no lock.
 */
extern void hakios_mali_frame(void);

void
hakios_exynos_cpufreq_fingers(uint32_t down)
{
	uint32_t before;
	uint64_t now;

	if (!__atomic_load_n(&gov_running, __ATOMIC_ACQUIRE) || boost_span == 0) {
		return;
	}
	now = mach_absolute_time();
	before = __atomic_exchange_n(&fingers, down, __ATOMIC_RELEASE);
	if (down != 0) { __atomic_store_n(&p12_frame_streak, 0, __ATOMIC_RELEASE); __atomic_store_n(&p1593_active_last, now, __ATOMIC_RELEASE); p96d_note_wake(P96D_SRC_FINGERS); p1594_bus_wake_async(); p1606_bus_wake_async(); }
	if (before == 0 && down != 0) {
		hakios_p124_gpu_touch();
		if(__atomic_load_n(&p124_cpu_mode,__ATOMIC_RELAXED)<=2)
		    __atomic_store_n(&p124_cpu_until,0,__ATOMIC_RELEASE);
		if (gov_wake) {
			hakios_mali_frame();
		}
		__atomic_store_n(&finger_since, now, __ATOMIC_RELEASE);
	} else if (before != 0 && down == 0) {
		uint64_t since = __atomic_exchange_n(&finger_since, 0, __ATOMIC_ACQ_REL);

		if (since != 0) {
			__atomic_fetch_add(&finger_time, now - since, __ATOMIC_RELAXED);
		}
	}
	if (down > before) {
		__atomic_store_n(&finger_edge, now, __ATOMIC_RELEASE);
		if (__atomic_load_n(&p6_mode,__ATOMIC_RELAXED))
			__atomic_fetch_add(&p6_boost_requests,1,__ATOMIC_RELAXED);
		(void)thread_wakeup_prim((event_t)&boost_event, FALSE, THREAD_AWAKENED);
	}
}

/* a frame given to the display (MiniIOMobileFramebuffer.cpp present()): the same, for the frame boost */
void
hakios_exynos_cpufreq_frame(void)
{
	uint64_t now, before;

	if (__atomic_load_n(&p6_mode,__ATOMIC_RELAXED))
		__atomic_fetch_add(&p6_frame_events,1,__ATOMIC_RELAXED);
	if (__atomic_load_n(&p4_mode, __ATOMIC_RELAXED) != 0) {
		uint64_t tick = mach_absolute_time();
		uint64_t old = __atomic_exchange_n(&p4_frame_prev, tick, __ATOMIC_RELAXED);
		__atomic_fetch_add(&p4_frame_count, 1, __ATOMIC_RELAXED);
		if (old && tick >= old) {
			uint32_t bin = s9_p4_gap_bucket(tick - old, p4_gap17, p4_gap50, p4_gap120);
			if (bin < 4) __atomic_fetch_add(&p4_frame_gap_bins[bin], 1, __ATOMIC_RELAXED);
		}
	}
	if (!__atomic_load_n(&gov_running, __ATOMIC_ACQUIRE) || frame_span == 0) {
		return;
	}
	now = mach_absolute_time();
	before = __atomic_exchange_n(&frame_last, now, __ATOMIC_RELEASE);
	__atomic_store_n(&frame_gap, now - before, __ATOMIC_RELAXED);
	/* Only 11..22ms of uninterrupted real presents can authorize the
	 * reduced work-target. One late present (>22ms) invalidates proof and
	 * holds the stock target for 3s; a resumed touch does so immediately. */
	unsigned budget=hakios_p12714_frame_budget();
    if(budget && budget<60){
        /* Do not qualify the old 60Hz reduced-work/boost pilot from paced frames. */
        __atomic_store_n(&p12_frame_streak,0,__ATOMIC_RELEASE);
    }else if (before != 0 && now >= before) {
		uint64_t gap_ns = 0;
		absolutetime_to_nanoseconds(now - before, &gap_ns);
		if (gap_ns >= 11ull * NSEC_PER_MSEC && gap_ns <= 22ull * NSEC_PER_MSEC &&
		    __atomic_load_n(&fingers, __ATOMIC_ACQUIRE) == 0) {
			uint32_t streak = __atomic_load_n(&p12_frame_streak, __ATOMIC_RELAXED);
			if (streak < 1000) __atomic_store_n(&p12_frame_streak, streak + 1, __ATOMIC_RELEASE);
		} else {
			__atomic_store_n(&p12_frame_streak, 0, __ATOMIC_RELEASE);
			if (gap_ns > 22ull * NSEC_PER_MSEC && gap_ns <= 50ull * NSEC_PER_MSEC) {
				uint64_t until;
				clock_interval_to_deadline(3000, NSEC_PER_MSEC, &until);
				__atomic_store_n(&p12_late_until, until, __ATOMIC_RELEASE);
			}
		}
	}
	if (before && now>=before && now-before<=moving_span) {
        uint64_t deadline=late_span;
        if(budget && budget<60)nanoseconds_to_absolutetime((4ull*NSEC_PER_SEC)/(3ull*budget),&deadline);
        __atomic_fetch_add(now-before>deadline?&frames_late:&frames_on_time,1,__ATOMIC_RELAXED);
    }
	bool p93_moving = false;
	if (before != 0 && now >= before) {
		uint64_t p93_gap_ns = 0;
		absolutetime_to_nanoseconds(now - before, &p93_gap_ns);
		if (p1593_frame_is_moving(p93_gap_ns / NSEC_PER_MSEC)) {
			p93_moving = true;
			__atomic_store_n(&p1593_active_last, now, __ATOMIC_RELEASE);
			p96d_note_wake(P96D_SRC_FRAME);
			p1594_bus_wake_async();
		} else if (p1593_on) {
			__atomic_fetch_add(&p1593_static_frames_ignored, 1u, __ATOMIC_RELAXED);
		}
	}
	__atomic_fetch_add(&frame_count, 1, __ATOMIC_RELAXED);
	if (!boost_on(before, frame_span, now) &&
	    !(p1593_on && gov_policy == 2 && !p93_moving && !__atomic_load_n(&p6_mode, __ATOMIC_RELAXED))) {
		if (__atomic_load_n(&p6_mode,__ATOMIC_RELAXED))
			__atomic_fetch_add(&p6_boost_requests,1,__ATOMIC_RELAXED);
		(void)thread_wakeup_prim((event_t)&boost_event, FALSE, THREAD_AWAKENED);
	}
}

/*
 * kern.hakios.gov_frame_big: the M3s' floor while frames come (gov_frame_big=), changed while the system runs (kHz; 0:
 * no frame boost), for trying one rate against another in one run: the USB console's "sysctl kern.hakios.gov_frame_big=N".
 */
SYSCTL_DECL(_kern_hakios);
static int
frame_big_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int khz = (int)clusters[1].frame_khz, error;

	error = sysctl_io_number(req, khz, sizeof(khz), &khz, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	if (khz < 0 || khz > 3000000) {
		return EINVAL;
	}
	if (khz != 0 && frame_span == 0) {
		frame_ms = 100;
		nanoseconds_to_absolutetime((uint64_t)frame_ms * NSEC_PER_MSEC, &frame_span);
	}
	clusters[1].frame_khz = (uint32_t)khz;
	say("cpufreq_gov: the M3s' frame boost now %d kHz (kern.hakios.gov_frame_big)\n", khz);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, gov_frame_big, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    frame_big_sysctl, "I", "the M3s' floor while frames come, kHz (gov_frame_big=; 0: none)");

/* P12 performance A/B is deliberately opt-in. Readback and counters permit
 * one-build comparison without unsafe voltage/frequency overrides. */
static int
p12_cpu_mode_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	int v = (int)__atomic_load_n(&p12_cpu_mode, __ATOMIC_RELAXED);
	int e = sysctl_io_number(req, v, sizeof(v), &v, NULL);
	if (e || req->newptr == USER_ADDR_NULL) return e;
	if (v < 0 || v > 1) return EINVAL;
	P1277_ADMISSION(v!=0,true);
	if(v && __atomic_load_n(&hakios_p1274_deadline,__ATOMIC_ACQUIRE))return EBUSY;
	__atomic_store_n(&p12_cpu_mode, (uint32_t)v, __ATOMIC_RELEASE);
	__atomic_store_n(&p12_frame_streak, 0, __ATOMIC_RELEASE);
	say("p12-cpu: mode=%d optional_target=70%% stock_target=60%% "
	    "stable_frames_required=30 touch_and_late_fail_open=1\n", v);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, p12_cpu_mode,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN,
    NULL, 0, p12_cpu_mode_sysctl, "I", "P12 no-touch stable animation CPU efficiency A/B; 0=stock 1=guarded");

static int
p12_cpu_stats_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	char buf[256];
	snprintf(buf, sizeof(buf), "mode=%u streak=%u eligible=%llu scaled=%llu touch_bypass=%llu late_bypass=%llu static_bypass=%llu stock_target=60 trial_target=70 writes_voltage=0 cpu_off=0",
	    __atomic_load_n(&p12_cpu_mode, __ATOMIC_RELAXED),
	    __atomic_load_n(&p12_frame_streak, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p12_eligible_windows, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p12_scaled_windows, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p12_touch_bypass, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p12_late_bypass, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p12_static_bypass, __ATOMIC_RELAXED));
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, p12_cpu_stats,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN,
    NULL, 0, p12_cpu_stats_sysctl, "A", "P12 source/fail-open counters read-only");

/* XNU cpu_idle() P12 observation counters: WFI clock-idle, NOT C2 or
 * power-domain OFF. Disabled by default and never changes the idle path. */
extern volatile uint32_t hakios_p12_wfi_probe_enable;
extern volatile uint64_t hakios_p12_wfi_entries[8];
extern volatile uint64_t hakios_p12_wfi_ticks[8];
extern volatile uint32_t hakios_p124_phys[8],hakios_p124_phys_valid[8];
extern volatile uint64_t hakios_p124_irq[8][1020],hakios_p124_vtimer[8];
extern volatile uint64_t hakios_p1241_timer[8][13];
extern volatile uint64_t hakios_p124_wfi_hist[8][5],hakios_p124_wfi_bounds[4];
static int
p12_wfi_probe_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    int v=(int)__atomic_load_n(&hakios_p12_wfi_probe_enable,__ATOMIC_RELAXED);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || req->newptr==USER_ADDR_NULL)return e;
    if(v<0 || v>1)return EINVAL;
    if(v){
        const unsigned us[]={100,500,1000,10000};
        for(unsigned i=0;i<4;i++){
            uint64_t bound=0;
            nanoseconds_to_absolutetime((uint64_t)us[i]*1000,&bound);
            __atomic_store_n(&hakios_p124_wfi_bounds[i],bound,__ATOMIC_RELAXED);
        }
    }
    __atomic_store_n(&hakios_p12_wfi_probe_enable,(uint32_t)v,__ATOMIC_RELEASE);
    say("p12-wfi: probe=%d observational_only=1 CPU_SUSPEND=0 CPD=0 SICD=0 CPU_OFF=0\n",v);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12_wfi_probe,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p12_wfi_probe_sysctl,"I","P12 optional existing WFI instruction residency profiler; 0=OFF 1=READ_ONLY");

static int
p12_wfi_stats_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    char buf[480];
    int at=snprintf(buf,sizeof(buf),"enabled=%u WFI_ONLY=1 CPU_SUSPEND=0 CPD=0 SICD=0 SYSTEM_SLEEP=0 CORE_POWER_OFF=0",
        __atomic_load_n(&hakios_p12_wfi_probe_enable,__ATOMIC_RELAXED));
    for(unsigned i=0;i<8 && at>0 && at<(int)sizeof(buf)-55;i++){
        uint64_t ticks=__atomic_load_n(&hakios_p12_wfi_ticks[i],__ATOMIC_RELAXED);
        uint64_t cnt=__atomic_load_n(&hakios_p12_wfi_entries[i],__ATOMIC_RELAXED);
        uint64_t ns=0;
        absolutetime_to_nanoseconds(ticks,&ns);
        at+=snprintf(buf+at,sizeof(buf)-(size_t)at," cpu%u=%llu/%llums",i,
            (unsigned long long)cnt,(unsigned long long)(ns/NSEC_PER_MSEC));
    }
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12_wfi_stats,
    CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p12_wfi_stats_sysctl,"A","P12 cumulative per-core WFI counts and time, not domain OFF");


/* P12.1 differentiates no idle entry, rejected idle, timer/WFE escape,
 * WFI opcode reached, and architectural idle return. Read-only and
 * strictly opt-in via existing p12_wfi_probe=1. Neither PSCI nor PMU
 * writes are issued by this diagnostic. */
extern volatile uint64_t hakios_p12_idle_enter[8];
extern volatile uint64_t hakios_p12_idle_denied[8];
extern volatile uint64_t hakios_p12_idle_timer[8];
extern volatile uint64_t hakios_p12_idle_wfe[8];
extern volatile uint64_t hakios_p12_idle_wfi_path[8];
extern volatile uint64_t hakios_p12_idle_no_wfi[8];
extern volatile uint64_t hakios_p12_idle_exit_count[8];
extern volatile uint64_t hakios_p12_idle_unmapped;
extern volatile uint32_t hakios_p12_idle_last_unknown;

static int
p12_idle_diag_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    char buf[1536];
    int n = snprintf(buf, sizeof(buf),
        "enabled=%u observational=1 wfi_only_not_power_off=1 no_cpu_suspend=1 "
        "unmapped=%llu last_unmapped_id=%u index=logical_cpu_number per_cpu=e/denied/timer/wfe/wfi_path/no_wfi/exit",
        __atomic_load_n(&hakios_p12_wfi_probe_enable, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&hakios_p12_idle_unmapped, __ATOMIC_RELAXED),
        __atomic_load_n(&hakios_p12_idle_last_unknown, __ATOMIC_RELAXED));
    for (unsigned i = 0; i < 8 && n > 0 && n < (int)sizeof(buf) - 95; ++i) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n,
            " c%u:%llu/%llu/%llu/%llu/%llu/%llu/%llu", i,
            (unsigned long long)__atomic_load_n(&hakios_p12_idle_enter[i], __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&hakios_p12_idle_denied[i], __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&hakios_p12_idle_timer[i], __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&hakios_p12_idle_wfe[i], __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&hakios_p12_idle_wfi_path[i], __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&hakios_p12_idle_no_wfi[i], __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&hakios_p12_idle_exit_count[i], __ATOMIC_RELAXED));
    }
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, p12_idle_diag,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN,
    NULL, 0, p12_idle_diag_sysctl, "A",
    "P12.1 CPU idle entry and early escape reason counters; read-only");

/* Per-core histogram and top acknowledged IRQ IDs. No claimed 1:1 wake cause.
 * Scan only on explicit read, not in IRQ context. */
static int
p124_irq_stats_sysctl(__unused struct sysctl_oid *oidp,
    __unused void *arg1,int cpu,struct sysctl_req *req)
{
    if(cpu<0 || cpu>=8)return EINVAL;
    uint64_t sgi=0,ppi=0,spi=0,top[4]={0},hist[5];
    unsigned ids[4]={0};
    for(unsigned id=0;id<1020;id++){
        uint64_t n=__atomic_load_n(&hakios_p124_irq[cpu][id],__ATOMIC_RELAXED);
        if(id<16)sgi+=n;else if(id<32)ppi+=n;else spi+=n;
        for(unsigned j=0;j<4;j++)if(n>top[j]){
            for(unsigned k=3;k>j;k--){top[k]=top[k-1];ids[k]=ids[k-1];}
            top[j]=n;ids[j]=id;break;
        }
    }
    for(unsigned j=0;j<5;j++)hist[j]=__atomic_load_n(&hakios_p124_wfi_hist[cpu][j],__ATOMIC_RELAXED);
    char buf[640];
    snprintf(buf,sizeof(buf),"version=1 cpu=%d phys_valid=%u mpidr=0x%x "
        "sgi=%llu ppi=%llu spi=%llu vtimer=%llu top=%u:%llu,%u:%llu,%u:%llu,%u:%llu "
        "wfi_bins_lt100_500_1000_10000_ge10000us=%llu,%llu,%llu,%llu,%llu acknowledged_not_wake_cause=1",
        cpu,__atomic_load_n(&hakios_p124_phys_valid[cpu],__ATOMIC_ACQUIRE),
        __atomic_load_n(&hakios_p124_phys[cpu],__ATOMIC_RELAXED),
        (unsigned long long)sgi,(unsigned long long)ppi,(unsigned long long)spi,
        (unsigned long long)__atomic_load_n(&hakios_p124_vtimer[cpu],__ATOMIC_RELAXED),
        ids[0],(unsigned long long)top[0],ids[1],(unsigned long long)top[1],
        ids[2],(unsigned long long)top[2],ids[3],(unsigned long long)top[3],
        (unsigned long long)hist[0],(unsigned long long)hist[1],(unsigned long long)hist[2],
        (unsigned long long)hist[3],(unsigned long long)hist[4]);
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
#define P124_IRQ_SYSCTL(N) SYSCTL_PROC(_kern_hakios,OID_AUTO,p124_irq##N, \
    CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,N,p124_irq_stats_sysctl,"A","P12.4 per-CPU IRQ/WFI histogram")
P124_IRQ_SYSCTL(0); P124_IRQ_SYSCTL(1); P124_IRQ_SYSCTL(2); P124_IRQ_SYSCTL(3);
P124_IRQ_SYSCTL(4); P124_IRQ_SYSCTL(5); P124_IRQ_SYSCTL(6); P124_IRQ_SYSCTL(7);
#undef P124_IRQ_SYSCTL
static int
p1241_timer_stats_sysctl(__unused struct sysctl_oid *oidp,
    __unused void *arg1,int cpu,struct sysctl_req *req)
{
    if(cpu<0 || cpu>=8)return EINVAL;
    unsigned long long a[13];
    for(unsigned i=0;i<13;i++)a[i]=(unsigned long long)
        __atomic_load_n(&hakios_p1241_timer[cpu][i],__ATOMIC_RELAXED);
    char buf[512];
    snprintf(buf,sizeof(buf),"version=1 cpu=%d calls=%llu idle_due=%llu queue_due=%llu "
        "running_expired=%llu none_due=%llu before_rtcPop=%llu setpop=%llu overdue=%llu "
        "pop_bins_lt100_500_1000_10000_ge10000us=%llu,%llu,%llu,%llu,%llu overlapping_reasons=1",
        cpu,a[0],a[1],a[2],a[3],a[4],a[5],a[6],a[7],a[8],a[9],a[10],a[11],a[12]);
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
#define P1241_TIMER_SYSCTL(N) SYSCTL_PROC(_kern_hakios,OID_AUTO,p124_timer##N, \
    CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,N,p1241_timer_stats_sysctl,"A","P12.4.1 read-only timer service and setPop")
P1241_TIMER_SYSCTL(0); P1241_TIMER_SYSCTL(1); P1241_TIMER_SYSCTL(2); P1241_TIMER_SYSCTL(3);
P1241_TIMER_SYSCTL(4); P1241_TIMER_SYSCTL(5); P1241_TIMER_SYSCTL(6); P1241_TIMER_SYSCTL(7);
#undef P1241_TIMER_SYSCTL
/* No UFS caller owns ACPM or the governor mutex. Packed references
 * cover queued AND issued I/O, including the write mutex wait. */
static uint32_t p13_ufs_hold_ms,p13_ufs_retired;
static uint64_t p13_ufs_gate,p13_ufs_done_at,p13_ufs_began;
static uint64_t p13_ufs_waits,p13_ufs_wait_ticks,p13_ufs_wait_max,p13_ufs_timeout;
static uint64_t p13_ufs_episodes,p13_ufs_resumes,p13_ufs_requests,p13_ufs_raises;
unsigned hakios_p1533_ufs_ref(bool enter,unsigned op,unsigned part,uint64_t bytes,unsigned token,int error);
unsigned hakios_p1533_ufs_ref(bool enter,unsigned op,unsigned part,uint64_t bytes,unsigned token,int error){
    if(enter){
        __atomic_fetch_add(&p1533_ufs_refs,1,__ATOMIC_SEQ_CST);
        if (!p1596_on || p1596_ufs_should_wake_bus(bytes))
            hakios_p1594_bus_wake_reason_sync(P96D_SRC_UFS);
        else if (__atomic_load_n(&p1595_pub_mif_scaled, __ATOMIC_RELAXED) != 0u)
            __atomic_fetch_add(&p1596_ufs_quiet_skips, 1u, __ATOMIC_RELAXED);
        unsigned s=__atomic_load_n(&p1533_phase,__ATOMIC_ACQUIRE),tag=0;
        if(s==2 || s==3){
            tag=1;
            uint64_t at=mach_absolute_time();
            if(s==2){
                __atomic_store_n(&p1533_io_abort,1,__ATOMIC_RELEASE);
                if(!__atomic_exchange_n(&p1534_io_claim,1,__ATOMIC_ACQ_REL)){
                    tag=2;p1534_io_at=at;p1534_io_op=op;p1534_io_part=part;p1534_io_bytes=bytes;
                    p1535_io_epoch_a=__atomic_load_n(&p1535_rate_epoch,__ATOMIC_SEQ_CST);
                    p1535_io_khz_a=__atomic_load_n(&clusters[0].cur,__ATOMIC_ACQUIRE);
                    hakios_p1273_identity(&p1534_io_tid,&p1534_io_task,&p1534_io_pid);
                    __atomic_store_n(&p1534_io_ready,1,__ATOMIC_RELEASE);
                }
            }
            if(__atomic_load_n(&p1533_transition,__ATOMIC_SEQ_CST) || __atomic_load_n(&clusters[0].cur,__ATOMIC_ACQUIRE)<1053000u)__atomic_fetch_add(&p1533_overlap,1,__ATOMIC_RELAXED);
            (void)thread_wakeup_prim((event_t)&boost_event,FALSE,THREAD_AWAKENED);
        }
        return tag;
    }
    uint64_t now=mach_absolute_time();
    if(token && error)__atomic_fetch_add(&p1534_io_errors,1,__ATOMIC_RELAXED);
    if(token==2){p1534_io_error=error;p1534_io_end=now;
        p1535_io_khz_z=__atomic_load_n(&clusters[0].cur,__ATOMIC_ACQUIRE);
        p1535_io_epoch_z=__atomic_load_n(&p1535_rate_epoch,__ATOMIC_SEQ_CST);
        __atomic_store_n(&p1534_io_ready,2,__ATOMIC_RELEASE);}
    __atomic_store_n(&p1533_ufs_last,now,__ATOMIC_RELEASE);
    __atomic_fetch_sub(&p1533_ufs_refs,1,__ATOMIC_SEQ_CST);
    return 0;
}
static bool p13_ufs_block_floor(void){
    uint64_t s=__atomic_load_n(&p13_ufs_gate,__ATOMIC_ACQUIRE);
    return p13_ufs_count(s)!=0 || (s&P13_UFS_READY)!=0;
}
static bool p13_ufs_can_bypass(uint64_t lease,uint64_t now);
static bool p13_ufs_suspend_expired(uint64_t now);
static void p13_ufs_revoke(void);
#include "hakios.p125_sysctl.h"

/* kern.hakios.gov_policy: gov_policy=, changed while the system runs (the USB console's "sysctl kern.hakios.gov_policy=N") */
static int
policy_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int value = (int)gov_policy, error;

	error = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	if (value < 1 || value > 4) {
		return EINVAL;
	}
	if(__atomic_load_n(&hakios_p1274_deadline,__ATOMIC_ACQUIRE))return EBUSY;
	gov_policy = (uint32_t)value;
	say("cpufreq_gov: policy %d now (kern.hakios.gov_policy)\n", value);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, gov_policy, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    policy_sysctl, "I", "the governor's policy: 1 as first, 3 scion, 2 scion without parking, 4 that with frame pacing (gov_policy=)");

static uint64_t idle_before[MAX_CPUS];
static bool p1566_on,p1568_on,p1566_prev_valid[MAX_CPUS];
static unsigned p1571_core_masks_prev=~0u;
static uint64_t p1571_gate4[2][4];
static uint64_t p1568_begin[MAX_CPUS],p1568_end[MAX_CPUS];
static uint64_t p1568_span_reason[5],p1568_span_recovered;
static uint64_t p1566_prev_low[MAX_CPUS],p1567_prev_epoch[MAX_CPUS];
static unsigned p1567_raw_good[2],p1567_reason[8],p1567_reason_seen[8];
static void p1567_note_reason(unsigned cpu,unsigned reason){
    if(cpu>=8 || reason>15)return;
    __atomic_store_n(&p1567_reason[cpu],reason,__ATOMIC_RELAXED);
    unsigned bit=1u<<reason;
    if(!(__atomic_load_n(&p1567_reason_seen[cpu],__ATOMIC_RELAXED)&bit))
        __atomic_fetch_or(&p1567_reason_seen[cpu],bit,__ATOMIC_RELAXED);
}
static uint64_t p1567_bounds[2];
static unsigned p1566_fg[2],p1566_good[2],p1566_rows[8],p1566_streak[2];
static uint64_t p1566_valid[2],p1566_invalid[2],p1566_applied[2],p1566_bypass[2];
static unsigned p1566_last[2];
static uint64_t p1569_rate_reason[2][9],p1569_rate_target[2][3];
static int p1569_rate_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[720];size_t pos=0;
    int n=snprintf(out,sizeof(out),"version=1");
    if(n<0 || (size_t)n>=sizeof(out))return EOVERFLOW;
    pos=(size_t)n;
    for(unsigned c=0;c<2;c++)for(unsigned i=0;i<9;i++){
        n=snprintf(out+pos,sizeof(out)-pos,"%s%llu",i?"/":c?" big=":" little=",(unsigned long long)__atomic_load_n(&p1569_rate_reason[c][i],__ATOMIC_RELAXED));
        if(n<0 || (size_t)n>=sizeof(out)-pos)return EOVERFLOW;
        pos+=(size_t)n;
    }
    n=snprintf(out+pos,sizeof(out)-pos," targets=%llu/%llu/%llu/%llu/%llu/%llu scope=first_gate_and_requested_direction_not_saving",
        (unsigned long long)__atomic_load_n(&p1569_rate_target[0][0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1569_rate_target[0][1],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1569_rate_target[0][2],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1569_rate_target[1][0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1569_rate_target[1][1],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1569_rate_target[1][2],__ATOMIC_RELAXED));
    if(n<0 || (size_t)n>=sizeof(out)-pos)return EOVERFLOW;
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1569_rate_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1569_rate_stats,"A","Background rating first refusal and result");
static uint64_t p1570_rate_compare[2][4];
static int p1570_rate_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[288];snprintf(out,sizeof(out),"version=1 little=%llu/%llu/%llu/%llu big=%llu/%llu/%llu/%llu scope=one_window_target_vs_unrated_not_watts",
        (unsigned long long)__atomic_load_n(&p1570_rate_compare[0][0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1570_rate_compare[0][1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1570_rate_compare[0][2],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1570_rate_compare[0][3],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1570_rate_compare[1][0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1570_rate_compare[1][1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1570_rate_compare[1][2],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1570_rate_compare[1][3],__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1570_rate_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1570_rate_stats,"A","Counterfactual rate target on copied governor state");
static int p1571_gate_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[320];snprintf(out,sizeof(out),"version=1 little=%llu/%llu/%llu/%llu big=%llu/%llu/%llu/%llu scope=first_group4_trial_manual_floor_auto_or_race",
        (unsigned long long)__atomic_load_n(&p1571_gate4[0][0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1571_gate4[0][1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1571_gate4[0][2],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1571_gate4[0][3],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1571_gate4[1][0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1571_gate4[1][1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1571_gate4[1][2],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1571_gate4[1][3],__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1571_gate_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1571_gate_stats,"A","Group4 background rating refusal detail");
static int p1566_bg_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[512];unsigned r[8];
    for(unsigned i=0;i<8;i++)r[i]=__atomic_load_n(&p1566_rows[i],__ATOMIC_RELAXED);
    snprintf(out,sizeof(out),"version=1 lit=%x big=%x valid=%llu/%llu invalid=%llu/%llu applied=%llu/%llu bypass=%llu/%llu cores=%x/%x/%x/%x/%x/%x/%x/%x shadow=%llu/%llu/%llu/%llu scope=independent_packed_total_fg_valid",
        __atomic_load_n(&p1566_last[0],__ATOMIC_RELAXED),__atomic_load_n(&p1566_last[1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1566_valid[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_valid[1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1566_invalid[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_invalid[1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1566_applied[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_applied[1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1566_bypass[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_bypass[1],__ATOMIC_RELAXED),
        r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],
        (unsigned long long)hakios_p1566_shadow_count(0,false),(unsigned long long)hakios_p1566_shadow_count(0,true),
        (unsigned long long)hakios_p1566_shadow_count(1,false),(unsigned long long)hakios_p1566_shadow_count(1,true));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1566_bg_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1566_bg_stats,"A","Read-only background accounting and governor decisions");
static struct p1592_therm_state p1592_therm;
static struct p1592_idle_park_state p1592_park;
static unsigned p1592_pub_lvl,p1592_pub_parks,p1592_pub_unparks,p1592_pub_trips,p1592_pub_releases,p1592_pub_big_rec=SCION_BIG_CORES;
static uint32_t p1592_pub_lit_floor=1053000u;
static void cores_set(uint32_t cores, uint64_t now);
static int p1592_thermal_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned lvl=__atomic_load_n(&p1592_pub_lvl,__ATOMIC_RELAXED);
    char out[288];
    snprintf(out,sizeof(out),"version=1 enabled=%u lit_floor_khz=%u big_rec=%u therm_lvl=%u big_cap_khz=%u lit_cap_khz=%u park_count=%u unpark_count=%u therm_trips=%u therm_releases=%u scope=p1592_idle_thermal_policy",
        (unsigned)(p1463_repair_boot && p1568_on),
        __atomic_load_n(&p1592_pub_lit_floor,__ATOMIC_RELAXED),
        __atomic_load_n(&p1592_pub_big_rec,__ATOMIC_RELAXED),lvl,
        p1592_therm_big_cap_khz(lvl),p1592_therm_lit_cap_khz(lvl),
        __atomic_load_n(&p1592_pub_parks,__ATOMIC_RELAXED),
        __atomic_load_n(&p1592_pub_unparks,__ATOMIC_RELAXED),
        __atomic_load_n(&p1592_pub_trips,__ATOMIC_RELAXED),
        __atomic_load_n(&p1592_pub_releases,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1592_thermal_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1592_thermal_stats,"A","P1592 static-idle floor, BIG soft-park and early thermal ceiling");
static int p1603_lit455_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[240];
    snprintf(out,sizeof(out),"version=1 enabled=%u active=%u fault=%u entries=%llu errors=%llu cur_lit=%u floor_lit=%u",
        p1603_on?1u:0u,
        __atomic_load_n(&p1603_lit455_active,__ATOMIC_ACQUIRE),
        __atomic_load_n(&p1603_lit455_fault,__ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&p1603_lit455_entries,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1603_lit455_errors,__ATOMIC_RELAXED),
        clusters[0].cur,
        __atomic_load_n(&p1592_pub_lit_floor,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1603_lit455_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1603_lit455_stats,"A","P1603 qualified LITTLE 455 MHz deep-idle floor stats");
static int64_t
p1605_aff_smc(uint32_t phys_id)
{
    register uint64_t x0 __asm__("x0") = (uint64_t)P1605_PSCI_AFFINITY_INFO64;
    register uint64_t x1 __asm__("x1") = (uint64_t)phys_id;
    register uint64_t x2 __asm__("x2") = 0;
    register uint64_t x3 __asm__("x3") = 0;
    if (psci_smp_hvc) {
        __asm__ volatile ("hvc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : : "x4","x5","x6","x7","memory");
    } else {
        __asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : : "x4","x5","x6","x7","memory");
    }
    return (int64_t)x0;
}
static uint64_t
p1605_core_c2_ms(const struct hakios_p1605_core_state *cs, uint64_t *avg_us_out)
{
    uint32_t ok_n = cs->resume_reset_ok + cs->resume_inline_ok;
    if (ok_n == 0u) {
        if (avg_us_out) *avg_us_out = 0ull;
        return 0ull;
    }
    uint64_t avg_ns = 0ull;
    absolutetime_to_nanoseconds(cs->c2_dur_sum / ok_n, &avg_ns);
    uint64_t avg_us = avg_ns / 1000ull;
    if (avg_us_out) *avg_us_out = avg_us;
    return (avg_us * (uint64_t)ok_n) / 1000ull;
}
static void
p1605_3b2_log_full_diag(bool disarm_trace)
{
    uint32_t ts = hakios_p1605_3b2.trip_slot;
    if (ts >= P1605_BIG_CORES) ts = 3u;
    struct hakios_p8_m3_snapshot snap;
    if (hakios_p8_m3_snapshot(&snap) == 0 && snap.valid) {
        for (uint32_t s = 0u; s < P1605_BIG_CORES; s++)
            hakios_p1605_3b2.cores[s].pmu_stat_after = snap.cpu_status[s];
        hakios_p1605_3b2.pmu_noncpu_last = snap.noncpu_status;
    }
    struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[ts];
    struct hakios_p1605_resume_trace tr;
    hakios_p1605_trace_snapshot(&tr, disarm_trace);
    struct hakios_p1605_tramp_data td;
    hakios_p1605_tramp_snapshot(ts, &td);
    uint64_t fv = 0, fesr = 0, felr = 0, ffar = 0, fsrc = 0;
    hakios_p1605_fault_read(&fv, &fesr, &felr, &ffar, &fsrc);
    uint64_t avg_us = 0ull;
    (void)p1605_core_c2_ms(cs, &avg_us);
    say("p1605-3b2-meta: trip_slot=%u cpu=%u phys=0x%x reset_match=%u entry_pa=0x%llx resume_pa=0x%llx bid_en=0x%x/0x%x pmu_evt=0x%x/0x%x ci=0x%x/0x%x pmu0=0x%x/0x%x mmio_err=%u\n",
        ts, cs->cpu_id, cs->phys_id, cs->reset_match,
        (unsigned long long)hakios_p1605_3b2.entry_pa, (unsigned long long)hakios_p1605_3b2.resume_idle_pa,
        hakios_p1605_3b2.bid_en_before, hakios_p1605_3b2.bid_en_after,
        hakios_p1605_3b2.pmu_evt_before, hakios_p1605_3b2.pmu_evt_after,
        cs->cpu_inform_before, cs->cpu_inform_after,
        cs->pmu_cfg_before, cs->pmu_stat_before,
        hakios_p1605_3b2.mmio_err);
    say("p1605-3b2: slot=%u trials=%u reset_ok=%u inline_ok=%u late_ok=%u abt=%u err=%u timeout=%u want_drop=%u rc_valid=%u rc=%d(0x%x) pmu_cfg=0x%x pmu_last=0x%x pmu_t6=0x%x noncpu=0x%x pmu_after=0x%x aff=%lld sgi=%u avg=%lluus\n",
        ts, cs->attempts, cs->resume_reset_ok, cs->resume_inline_ok,
        cs->late_reset_ok, cs->smc_aborts, cs->smc_err, cs->timed_out,
        cs->want_dropped_in_c2, cs->rc_valid, cs->last_rc, (uint32_t)cs->last_rc,
        cs->pmu_cfg_last, cs->pmu_stat_last, cs->pmu_stat_t6,
        hakios_p1605_3b2.pmu_noncpu_last, cs->pmu_stat_after,
        (long long)cs->aff_on_trip, cs->sgi_sent, (unsigned long long)avg_us);
    say("p1605-3b2-obs: slot=%u ci_t6=0x%x g1en=0x%x g2en=0x%x g1up=0x%x g2up=0x%x pmu_evt=0x%x\n",
        ts, cs->cpu_inform_t6,
        hakios_p1605_3b2.bid_g1en_t6, hakios_p1605_3b2.bid_g2en_t6,
        hakios_p1605_3b2.bid_g1up_t6, hakios_p1605_3b2.bid_g2up_t6,
        hakios_p1605_3b2.pmu_evt_after);
    say("p1605-3b2-gic: slot=%u drv_t=0x%x core_t=0x%x isen0=0x%x spendsgi0=0x%x ctlr=0x%x pmr=0x%x\n",
        ts, cs->gic_drv_target, cs->gic_target,
        cs->gic_isen0, cs->gic_spendsgi0, cs->gicc_ctlr, cs->gicc_pmr);
    say("p1605-3b2-tramp: slot=%u src=%u err=%u pa=0x%llx target=0x%llx magic=0x%llx hits=%llu el=0x%llx mpidr=0x%llx sctlr=0x%llx x0=0x%llx\n",
        ts, hakios_p1605_3b2.tramp_src, hakios_p1605_3b2.tramp_err,
        (unsigned long long)hakios_p1605_3b2.entry_pa,
        (unsigned long long)hakios_p1605_3b2.tramp_target_pa,
        (unsigned long long)td.magic, (unsigned long long)td.hits,
        (unsigned long long)td.current_el, (unsigned long long)td.mpidr,
        (unsigned long long)td.sctlr, (unsigned long long)td.x0_in);
    say("p1605-3b2-trace: mask=0x%x last=%u hits=%u kept_armed=%u mpidr=0x%llx x21=0x%llx hdl=0x%llx sctlr=0x%llx sp=0x%llx fault=%llu esr=0x%llx elr=0x%llx far=0x%llx fsrc=%llu\n",
        tr.stage_mask, tr.last_stage, tr.reset_hits, disarm_trace ? 0u : 1u,
        (unsigned long long)tr.mpidr, (unsigned long long)tr.x21_pa,
        (unsigned long long)tr.handler_pa, (unsigned long long)tr.sctlr_post,
        (unsigned long long)tr.sp_el1_entry,
        (unsigned long long)fv, (unsigned long long)fesr,
        (unsigned long long)felr, (unsigned long long)ffar, (unsigned long long)fsrc);
}
static bool ever_idle_cpu(unsigned int i);
static bool p1605_gov_pinned_lit = false;
static inline bool
p1605_big_c2_busy(void)
{
    if (!p1603_on) return false;
    if (__atomic_load_n(&hakios_p1605_3b2.mmio_ready, __ATOMIC_ACQUIRE) == 0u) return false;
    if (__atomic_load_n(&hakios_p1605_3b2.done, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&hakios_p1605_3b2.tripped, __ATOMIC_ACQUIRE) != 0u)
        return false;
    if (__atomic_load_n(&hakios_p1605_3b2.armed, __ATOMIC_ACQUIRE) != 0u)
        return true;
    for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
        if (__atomic_load_n(&hakios_p1605_3b2.cores[s].in_c2, __ATOMIC_ACQUIRE) != 0u)
            return true;
    }
    return false;
}
static bool
p1605_3b2_pin_little(bool need_pin)
{
    if (!need_pin) {
        if (p1605_gov_pinned_lit) {
            (void)thread_bind(NULL);
            p1605_gov_pinned_lit = false;
        }
        return false;
    }
    if (p1605_gov_pinned_lit)
        return true;
    const ml_topology_info_t *topology = ml_get_topology_info();
    int lcpu = -1;
    for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS; i++) {
        if (i < 32u && (hakios_cpu_exit_mask & (1u << i)) != 0u)
            continue;
        if (((topology->cpus[i].phys_id >> 8) & 0xffu) == clusters[0].affinity && ever_idle_cpu(i)) {
            int cid = (int)topology->cpus[i].cpu_id;
            if (cpu_to_processor(cid) != NULL) {
                lcpu = cid;
                if (cid == 0) break;
            }
        }
    }
    if (lcpu < 0 && cpu_to_processor(0) != NULL)
        lcpu = 0;
    if (lcpu < 0 || cpu_to_processor(lcpu) == NULL)
        return false;
    (void)thread_bind(cpu_to_processor(lcpu));
    (void)thread_block(NULL);
    p1605_gov_pinned_lit = true;
    return true;
}
static void
p1605_3b2_fast_tick(uint64_t now)
{
    if (!p1603_on) return;
    if (__atomic_load_n(&hakios_p1605_3b2.mmio_ready, __ATOMIC_ACQUIRE) == 0u) return;
    static uint32_t trip_wake_sent = 0u;
    if (__atomic_load_n(&hakios_p1605_3b2.done, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&hakios_p1605_3b2.tripped, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_store_n(&hakios_p1605_3b2.armed, 0u, __ATOMIC_RELEASE);
        for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
            struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[s];
            if (__atomic_load_n(&cs->in_c2, __ATOMIC_ACQUIRE) != 0u &&
                __atomic_load_n(&cs->timed_out, __ATOMIC_ACQUIRE) == 0u &&
                !(trip_wake_sent & (1u << s))) {
                trip_wake_sent |= (1u << s);
                gic_v3_irq_signal(P1605_TARGET_BIG0_PHYS + s);
                __asm__ volatile("dsb sy" ::: "memory");
                cs->sgi_sent++;
            }
        }
        (void)p1605_3b2_pin_little(false);
        return;
    }
    static struct hakios_p1605_wake_watch w[P1605_BIG_CORES] = {{0}};
    bool p152_c2_ok = p1605_p152_c2_ready(hakios_p152_ready() != 0, hakios_p152_state(), true);
    uint32_t want_mask = p1605_want_big_c2_mask(p152_c2_ok, p1592_park.parked,
        big_cores, hakios_cpu_exit_mask, hakios_display_requested_on(), true);
    uint32_t arm_mask = 0u;
    bool any_in_c2 = false;
    for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
        struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[s];
        bool in_c2 = __atomic_load_n(&cs->in_c2, __ATOMIC_ACQUIRE) != 0u;
        if (in_c2) any_in_c2 = true;
        uint32_t cur_seq = __atomic_load_n(&cs->attempts, __ATOMIC_ACQUIRE);
        uint64_t dl = __atomic_load_n(&cs->c2_deadline, __ATOMIC_ACQUIRE);
        bool want_s = (want_mask & (1u << s)) != 0u;
        if (in_c2 && !want_s)
            cs->want_dropped_in_c2++;
        bool arm_s = false;
        uint32_t act = p1605_fast_wake_step(want_s, true, false, in_c2, cur_seq, now, dl,
            hakios_p1605_3b2.wake_retry1_ticks, hakios_p1605_3b2.wake_retry2_ticks,
            hakios_p1605_3b2.wake_timeout_ticks, &w[s], &arm_s);
        if (arm_s) arm_mask |= (1u << s);
        if (act & (P1605_WAKE_UNPARK_SGI | P1605_WAKE_TIMER_SGI | P1605_WAKE_RETRY_SGI)) {
            __atomic_store_n(&cs->sup_woke_seq, cur_seq, __ATOMIC_RELEASE);
            gic_v3_irq_signal(P1605_TARGET_BIG0_PHYS + s);
            __asm__ volatile("dsb sy" ::: "memory");
            cs->sgi_sent++;
            if (act & P1605_WAKE_UNPARK_SGI) cs->wake_unpark_sgi++;
            else if (act & P1605_WAKE_TIMER_SGI) cs->wake_timer_sgi++;
            else cs->wake_retry_sgi++;
        } else if (act & P1605_WAKE_TRIP_TIMEOUT) {
            struct hakios_p8_m3_snapshot snap;
            uintptr_t pmu0 = hakios_p1605_3b2.pmu_base_va;
            uintptr_t bid = hakios_p1605_3b2.intr_bid_va;
            uintptr_t pe = hakios_p1605_3b2.pmu_evt_va;
            if (hakios_p8_m3_snapshot(&snap) == 0 && snap.valid) {
                cs->pmu_cfg_last = snap.cpu_config[s];
                cs->pmu_stat_t6 = snap.cpu_status[s];
                hakios_p1605_3b2.pmu_noncpu_last = snap.noncpu_status;
            }
            cs->aff_on_trip = p1605_aff_smc(P1605_TARGET_BIG0_PHYS + s);
            cs->gic_drv_target = hakios_p1605_gic_v2_target_for_phys(P1605_TARGET_BIG0_PHYS + s);
            if (pmu0) cs->cpu_inform_t6 = *(volatile uint32_t *)(pmu0 + p1605_big_slot_cpu_inform_off(s));
            if (bid) {
                hakios_p1605_3b2.bid_g1en_t6 = *(volatile uint32_t *)(bid + P1605_GRP1_ENABLE_OFF);
                hakios_p1605_3b2.bid_g2en_t6 = *(volatile uint32_t *)(bid + P1605_GRP2_ENABLE_OFF);
                hakios_p1605_3b2.bid_g1up_t6 = *(volatile uint32_t *)(bid + P1605_GRP1_UPEND_OFF);
                hakios_p1605_3b2.bid_g2up_t6 = *(volatile uint32_t *)(bid + P1605_GRP2_UPEND_OFF);
            }
            if (pe) hakios_p1605_3b2.pmu_evt_after = *(volatile uint32_t *)(pe + P1605_PMU_EVT_GRP2_OFF);
            hakios_p1605_core_on(s);
            __atomic_store_n(&cs->timed_out, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&hakios_p1605_3b2.trip_slot, s, __ATOMIC_RELEASE);
            __atomic_store_n(&hakios_p1605_3b2.tripped, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&hakios_p1605_3b2.done, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&hakios_p1605_3b2.armed, 0u, __ATOMIC_RELEASE);
            /* Wake any healthy sibling BIG core currently in C2 immediately. */
            for (uint32_t j = 0u; j < P1605_BIG_CORES; j++) {
                if (j != s && __atomic_load_n(&hakios_p1605_3b2.cores[j].in_c2, __ATOMIC_ACQUIRE) != 0u) {
                    trip_wake_sent |= (1u << j);
                    gic_v3_irq_signal(P1605_TARGET_BIG0_PHYS + j);
                    __asm__ volatile("dsb sy" ::: "memory");
                    hakios_p1605_3b2.cores[j].sgi_sent++;
                }
            }
            (void)p1605_3b2_pin_little(false);
            return;
        }
    }
    bool pinned = p1605_3b2_pin_little(arm_mask != 0u || any_in_c2);
    __atomic_store_n(&hakios_p1605_3b2.armed, pinned ? arm_mask : 0u, __ATOMIC_RELEASE);
}
/* P1605-v13: Evacuate any attached GIC SPIs (e.g. exynos_mfc IRQ 388 attached
 * on BIG2 during early boot before LITTLE1..3 came online) off BIG0..BIG3 onto
 * boot_cpu (LITTLE0) so parked BIG cores remain in PSCI C2 instead of waking
 * 24x/sec for peripheral interrupts. */
static void
p1605_evacuate_big_spis(void)
{
    const ml_topology_info_t *topo = ml_get_topology_info();
    if (topo == NULL || topo->boot_cpu == NULL)
        return;
    int to_cpu = (int)topo->boot_cpu->cpu_id;
    uint32_t moved_tot = 0u, moved_slot[P1605_BIG_CORES] = {0};
    for (unsigned int i = 0; i < topo->num_cpus && i < MAX_CPUS; i++) {
        int slot = p1605_big_core_slot(topo->cpus[i].phys_id);
        int from_cpu = (int)topo->cpus[i].cpu_id;
        if (slot >= 0 && slot < (int)P1605_BIG_CORES && from_cpu != to_cpu) {
            uint32_t m = gic_v3_spi_move(from_cpu, to_cpu);
            if (m > 0u) {
                hakios_p1605_3b2.cores[(uint32_t)slot].spi_moved += m;
                moved_slot[(uint32_t)slot] += m;
                moved_tot += m;
            }
        }
    }
    if (moved_tot > 0u) {
        say("p1605-3b2-spimove: moved=%u to_cpu=%d (b0=%u b1=%u b2=%u b3=%u)\n",
            moved_tot, to_cpu, moved_slot[0], moved_slot[1], moved_slot[2], moved_slot[3]);
    }
}

static void
p1605_3b2_tick(void)
{
    if (!p1603_on) return;
    if (__atomic_load_n(&hakios_p1605_3b2.min_ticks, __ATOMIC_ACQUIRE) == 0ull) {
        uint64_t t = 0, r1 = 0, r2 = 0, to = 0;
        nanoseconds_to_absolutetime((uint64_t)P1605_MIN_IDLE_MS * NSEC_PER_MSEC, &t);
        nanoseconds_to_absolutetime((uint64_t)P1605_WAKE_RETRY1_MS * NSEC_PER_MSEC, &r1);
        nanoseconds_to_absolutetime((uint64_t)P1605_WAKE_RETRY2_MS * NSEC_PER_MSEC, &r2);
        nanoseconds_to_absolutetime((uint64_t)P1605_WAKE_TIMEOUT_MS * NSEC_PER_MSEC, &to);
        hakios_p1605_3b2.wake_retry1_ticks = r1;
        hakios_p1605_3b2.wake_retry2_ticks = r2;
        hakios_p1605_3b2.wake_timeout_ticks = to;
        __atomic_store_n(&hakios_p1605_3b2.min_ticks, t, __ATOMIC_RELEASE);
    }
    uint32_t done = __atomic_load_n(&hakios_p1605_3b2.done, __ATOMIC_ACQUIRE) |
        __atomic_load_n(&hakios_p1605_3b2.tripped, __ATOMIC_ACQUIRE);
    if (!done) {
        bool mmio_ready = (__atomic_load_n(&hakios_p1605_3b2.mmio_ready, __ATOMIC_ACQUIRE) != 0u);
        bool p152_c2_ok = p1605_p152_c2_ready(hakios_p152_ready() != 0, hakios_p152_state(), mmio_ready);
        uint32_t want_mask = p1605_want_big_c2_mask(p152_c2_ok, p1592_park.parked,
            big_cores, hakios_cpu_exit_mask, hakios_display_requested_on(), mmio_ready);
        if (want_mask != 0u && !hakios_p1605_3b2.mmio_ready && !hakios_p1605_3b2.mmio_err) {
            vm_offset_t pe = ml_io_map(P1605_PMU_EVT_PAGE_PA, 0x1000);
            vm_offset_t bid = ml_io_map(P1605_INTR_BID_PA, 0x1000);
            vm_offset_t gicd = ml_io_map(P1605_GICD_PA, 0x1000);
            vm_offset_t gicc = ml_io_map(P1605_GICC_PA, 0x1000);
            vm_offset_t pmu0 = ml_io_map(P1605_PMU_BASE_PA, 0x1000);
            uint64_t lpa = 0, rpa = 0, tpa = 0;
            uint32_t tsrc = 0;
            hakios_p1605_get_vectors(&lpa, &rpa);
            bool tramp_ok = (lpa && (lpa & 0xfffu) == 0ull) ?
                hakios_p1605_tramp_init(lpa, EXYNOS9810_MEM_PSCI_TRAMP_PA,
                    EXYNOS9810_MEM_PSCI_TRAMP_END, &tpa, &tsrc) : false;
            if (pe && bid && gicd && gicc && pmu0 && lpa && (lpa & 0xfffu) == 0ull && rpa &&
                tramp_ok && p1605_tramp_pa_valid(tpa)) {
                hakios_p1605_3b2.pmu_base_va = (uintptr_t)pmu0;
                hakios_p1605_3b2.pmu_evt_va = (uintptr_t)pe;
                hakios_p1605_3b2.intr_bid_va = (uintptr_t)bid;
                hakios_p1605_3b2.gicd_va = (uintptr_t)gicd;
                hakios_p1605_3b2.gicc_va = (uintptr_t)gicc;
                hakios_p1605_3b2.bid_en_before = *(volatile uint32_t *)(bid + P1605_GRP2_ENABLE_OFF);
                hakios_p1605_3b2.bid_en_after = hakios_p1605_3b2.bid_en_before;
                hakios_p1605_3b2.pmu_evt_before = *(volatile uint32_t *)(pe + P1605_PMU_EVT_GRP2_OFF);
                hakios_p1605_3b2.pmu_evt_after = hakios_p1605_3b2.pmu_evt_before;
                struct hakios_p8_m3_snapshot snap;
                bool snap_ok = (hakios_p8_m3_snapshot(&snap) == 0 && snap.valid);
                if (snap_ok)
                    hakios_p1605_3b2.pmu_noncpu_last = snap.noncpu_status;
                for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
                    struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[s];
                    cs->phys_id = P1605_TARGET_BIG0_PHYS + s;
                    cs->cpu_inform_before = *(volatile uint32_t *)(pmu0 + p1605_big_slot_cpu_inform_off(s));
                    cs->cpu_inform_after = cs->cpu_inform_before;
                    cs->gic_drv_target = hakios_p1605_gic_v2_target_for_phys(P1605_TARGET_BIG0_PHYS + s);
                    if (snap_ok) {
                        cs->pmu_cfg_before = snap.cpu_config[s];
                        cs->pmu_stat_before = snap.cpu_status[s];
                    }
                }
                hakios_p1605_3b2.tramp_src = tsrc;
                __atomic_store_n(&hakios_p1605_3b2.tramp_target_pa, lpa, __ATOMIC_RELEASE);
                __atomic_store_n(&hakios_p1605_3b2.entry_pa, tpa, __ATOMIC_RELEASE);
                hakios_p1605_3b2.resume_idle_pa = rpa;
                __atomic_store_n(&hakios_p1605_3b2.mmio_ready, 1u, __ATOMIC_RELEASE);
                p1605_evacuate_big_spis();
                bool pinned = p1605_3b2_pin_little(true);
                __atomic_store_n(&hakios_p1605_3b2.armed, pinned ? want_mask : 0u, __ATOMIC_RELEASE);
            } else {
                hakios_p1605_3b2.mmio_err = 1u;
                __atomic_store_n(&hakios_p1605_3b2.done, 1u, __ATOMIC_RELEASE);
                return;
            }
        }
        if (!hakios_p1605_3b2.mmio_ready)
            return;
        if (want_mask != 0u)
            p1605_evacuate_big_spis();
        uint32_t in_mask = 0u;
        for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
            if (__atomic_load_n(&hakios_p1605_3b2.cores[s].in_c2, __ATOMIC_ACQUIRE) != 0u)
                in_mask |= (1u << s);
        }
        if (in_mask != 0u) {
            struct hakios_p8_m3_snapshot snap;
            if (hakios_p8_m3_snapshot(&snap) == 0 && snap.valid) {
                hakios_p1605_3b2.pmu_noncpu_last = snap.noncpu_status;
                uint32_t all4_off = 1u;
                for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
                    if (in_mask & (1u << s)) {
                        struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[s];
                        cs->pmu_samples++;
                        if (snap.cpu_status[s] == 0x880000u)
                            cs->pmu_off_samples++;
                        else
                            all4_off = 0u;
                        cs->pmu_cfg_last = snap.cpu_config[s];
                        cs->pmu_stat_last = snap.cpu_status[s];
                    }
                }
                if (in_mask == 0xfu) {
                    hakios_p1605_3b2.pmu_all4_samples++;
                    if (all4_off)
                        hakios_p1605_3b2.pmu_all4_off_samples++;
                    if (hakios_display_requested_on() == 0) {
                        hakios_p1605_3b2.pmu_disp_off_all4_samples++;
                        if (all4_off)
                            hakios_p1605_3b2.pmu_disp_off_all4_off_samples++;
                    }
                }
            }
        }
        static uint32_t prev_aborts[P1605_BIG_CORES] = {0};
        static uint32_t abort_logs = 0u;
        uint32_t tot_att = 0u;
        for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
            struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[s];
            uint32_t cur_att = __atomic_load_n(&cs->attempts, __ATOMIC_ACQUIRE);
            uint32_t cur_abt = __atomic_load_n(&cs->smc_aborts, __ATOMIC_ACQUIRE);
            tot_att += cur_att;
            if (cur_abt != prev_aborts[s]) {
                prev_aborts[s] = cur_abt;
                if (abort_logs < P1605_ABORT_LOG_LIMIT) {
                    abort_logs++;
                    int32_t arc = cs->last_abort_rc;
                    say("p1605-3b2-abort: slot=%u aborts=%u consec=%u rc=%d(0x%x) trials=%u\n",
                        s, cur_abt, cs->consec_aborts, arc, (uint32_t)arc, cur_att);
                }
            }
        }
        static uint32_t stress_sec = 0u;
        if (tot_att > 0u) {
            if (!hakios_p1605_3b2.meta_logged) {
                hakios_p1605_3b2.meta_logged = 1u;
                struct hakios_p1605_tramp_data td0, td3;
                hakios_p1605_tramp_snapshot(0u, &td0);
                hakios_p1605_tramp_snapshot(3u, &td3);
                say("p1605-3b2-meta: scope=big0..3 entry_pa=0x%llx resume_pa=0x%llx bid_en0=0x%x pmu_evt0=0x%x ci0=0x%x/0x%x/0x%x/0x%x pmu0=0x%x/0x%x/0x%x/0x%x mmio_err=%u\n",
                    (unsigned long long)hakios_p1605_3b2.entry_pa,
                    (unsigned long long)hakios_p1605_3b2.resume_idle_pa,
                    hakios_p1605_3b2.bid_en_before, hakios_p1605_3b2.pmu_evt_before,
                    hakios_p1605_3b2.cores[0].cpu_inform_before, hakios_p1605_3b2.cores[1].cpu_inform_before,
                    hakios_p1605_3b2.cores[2].cpu_inform_before, hakios_p1605_3b2.cores[3].cpu_inform_before,
                    hakios_p1605_3b2.cores[0].pmu_stat_before, hakios_p1605_3b2.cores[1].pmu_stat_before,
                    hakios_p1605_3b2.cores[2].pmu_stat_before, hakios_p1605_3b2.cores[3].pmu_stat_before,
                    hakios_p1605_3b2.mmio_err);
                say("p1605-3b2-tramp: src=%u err=%u pa=0x%llx target=0x%llx b0_magic=0x%llx b0_hits=%llu b3_magic=0x%llx b3_hits=%llu b3_el=0x%llx\n",
                    hakios_p1605_3b2.tramp_src, hakios_p1605_3b2.tramp_err,
                    (unsigned long long)hakios_p1605_3b2.entry_pa,
                    (unsigned long long)hakios_p1605_3b2.tramp_target_pa,
                    (unsigned long long)td0.magic, (unsigned long long)td0.hits,
                    (unsigned long long)td3.magic, (unsigned long long)td3.hits,
                    (unsigned long long)td3.current_el);
                stress_sec = P1605_STRESS_LOG_PERIOD_S;
            }
            if (++stress_sec >= P1605_STRESS_LOG_PERIOD_S) {
                stress_sec = 0u;
                uint32_t rok = 0u, iok = 0u, abt = 0u, err = 0u, to = 0u;
                uint32_t nat = 0u, tmr = 0u, unp = 0u, rty = 0u;
                uint64_t thits_tot = 0ull, th[P1605_BIG_CORES] = {0}, cms[P1605_BIG_CORES] = {0};
                uint32_t att[P1605_BIG_CORES] = {0};
                for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
                    struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[s];
                    struct hakios_p1605_tramp_data td;
                    hakios_p1605_tramp_snapshot(s, &td);
                    att[s] = __atomic_load_n(&cs->attempts, __ATOMIC_ACQUIRE);
                    rok += cs->resume_reset_ok;
                    iok += cs->resume_inline_ok;
                    abt += __atomic_load_n(&cs->smc_aborts, __ATOMIC_ACQUIRE);
                    err += cs->smc_err;
                    to += cs->timed_out;
                    nat += cs->wake_natural;
                    tmr += cs->wake_timer_sgi;
                    unp += cs->wake_unpark_sgi;
                    rty += cs->wake_retry_sgi;
                    th[s] = td.hits;
                    thits_tot += td.hits;
                    cms[s] = p1605_core_c2_ms(cs, NULL);
                }
                say("p1605-3b2-stress: att=%u(%u/%u/%u/%u) rok=%u iok=%u abt=%u err=%u to=%u nat=%u tmr=%u unp=%u rty=%u thits=%llu pmu4=%u/%u off4=%u/%u rec=%u noncpu=0x%x\n",
                    att[0] + att[1] + att[2] + att[3], att[0], att[1], att[2], att[3],
                    rok, iok, abt, err, to, nat, tmr, unp, rty,
                    (unsigned long long)thits_tot,
                    hakios_p1605_3b2.pmu_all4_off_samples, hakios_p1605_3b2.pmu_all4_samples,
                    hakios_p1605_3b2.pmu_disp_off_all4_off_samples, hakios_p1605_3b2.pmu_disp_off_all4_samples,
                    big_cores, hakios_p1605_3b2.pmu_noncpu_last);
                say("p1605-3b2-c2ms: b0=%llums(%u/%u) b1=%llums(%u/%u) b2=%llums(%u/%u) b3=%llums(%u/%u) th=%llu/%llu/%llu/%llu\n",
                    (unsigned long long)cms[0], hakios_p1605_3b2.cores[0].pmu_off_samples, hakios_p1605_3b2.cores[0].pmu_samples,
                    (unsigned long long)cms[1], hakios_p1605_3b2.cores[1].pmu_off_samples, hakios_p1605_3b2.cores[1].pmu_samples,
                    (unsigned long long)cms[2], hakios_p1605_3b2.cores[2].pmu_off_samples, hakios_p1605_3b2.cores[2].pmu_samples,
                    (unsigned long long)cms[3], hakios_p1605_3b2.cores[3].pmu_off_samples, hakios_p1605_3b2.cores[3].pmu_samples,
                    (unsigned long long)th[0], (unsigned long long)th[1],
                    (unsigned long long)th[2], (unsigned long long)th[3]);
                struct hakios_p1605_core_state *c0 = &hakios_p1605_3b2.cores[0];
                struct hakios_p1605_core_state *c1 = &hakios_p1605_3b2.cores[1];
                struct hakios_p1605_core_state *c2 = &hakios_p1605_3b2.cores[2];
                struct hakios_p1605_core_state *c3 = &hakios_p1605_3b2.cores[3];
                if ((c0->wake_irq_sgi + c0->wake_irq_ppi + c0->wake_irq_spi +
                     c1->wake_irq_sgi + c1->wake_irq_ppi + c1->wake_irq_spi +
                     c2->wake_irq_sgi + c2->wake_irq_ppi + c2->wake_irq_spi +
                     c3->wake_irq_sgi + c3->wake_irq_ppi + c3->wake_irq_spi +
                     c0->timer_mig_ok + c1->timer_mig_ok + c2->timer_mig_ok + c3->timer_mig_ok) > 0u) {
                    say("p1605-3b2-wakeirq: b0=%u/%u/%u b1=%u/%u/%u b2=%u/%u/%u(%u:%u,%u:%u,%u:%u,%u:%u) b3=%u/%u/%u(%u:%u,%u:%u) mig=%u/%u/%u/%u/%u b2mig=%u/%u/%u/%u spimv=%u\n",
                        c0->wake_irq_sgi, c0->wake_irq_ppi, c0->wake_irq_spi,
                        c1->wake_irq_sgi, c1->wake_irq_ppi, c1->wake_irq_spi,
                        c2->wake_irq_sgi, c2->wake_irq_ppi, c2->wake_irq_spi,
                        c2->wake_intid[0], c2->wake_intid_cnt[0], c2->wake_intid[1], c2->wake_intid_cnt[1],
                        c2->wake_intid[2], c2->wake_intid_cnt[2], c2->wake_intid[3], c2->wake_intid_cnt[3],
                        c3->wake_irq_sgi, c3->wake_irq_ppi, c3->wake_irq_spi,
                        c3->wake_intid[0], c3->wake_intid_cnt[0], c3->wake_intid[1], c3->wake_intid_cnt[1],
                        c0->timer_mig_ok + c1->timer_mig_ok + c2->timer_mig_ok + c3->timer_mig_ok,
                        c0->timer_mig_moved + c1->timer_mig_moved + c2->timer_mig_moved + c3->timer_mig_moved,
                        c0->timer_mig_early + c1->timer_mig_early + c2->timer_mig_early + c3->timer_mig_early,
                        c0->timer_mig_local + c1->timer_mig_local + c2->timer_mig_local + c3->timer_mig_local,
                        c0->timer_mig_empty + c1->timer_mig_empty + c2->timer_mig_empty + c3->timer_mig_empty,
                        c2->timer_mig_ok, c2->timer_mig_moved, c2->timer_mig_early, c2->timer_mig_local,
                        c0->spi_moved + c1->spi_moved + c2->spi_moved + c3->spi_moved);
                }
            }
        }
        return;
    }
    __atomic_store_n(&hakios_p1605_3b2.armed, 0u, __ATOMIC_RELEASE);
    static uint32_t late_mask = 0u, late_stage = 0u, late_hits = 0u;
    static uint64_t late_tramp_hits = 0ull, late_fv = 0ull;
    static uint32_t late_ok_prev = 0u, late_inl_prev = 0u, late_rcv_prev = 0u;
    static uint32_t late_poll = 0u, late_logs = 0u;
    uint32_t ts = hakios_p1605_3b2.trip_slot;
    if (ts >= P1605_BIG_CORES) ts = 3u;
    struct hakios_p1605_core_state *tcs = &hakios_p1605_3b2.cores[ts];
    if (!hakios_p1605_3b2.logged) {
        hakios_p1605_3b2.logged = 1u;
        bool disarm = p1605_should_disarm_trace(tcs->timed_out != 0u);
        p1605_3b2_log_full_diag(disarm);
        struct hakios_p1605_resume_trace tr;
        hakios_p1605_trace_snapshot(&tr, false);
        struct hakios_p1605_tramp_data td;
        hakios_p1605_tramp_snapshot(ts, &td);
        uint64_t fv = 0, fesr = 0, felr = 0, ffar = 0, fsrc = 0;
        hakios_p1605_fault_read(&fv, &fesr, &felr, &ffar, &fsrc);
        late_mask = tr.stage_mask;
        late_stage = tr.last_stage;
        late_hits = tr.reset_hits;
        late_tramp_hits = td.hits;
        late_fv = fv;
        late_ok_prev = tcs->late_reset_ok;
        late_inl_prev = tcs->resume_inline_ok;
        late_rcv_prev = tcs->rc_valid;
    } else if (tcs->timed_out != 0u && late_logs < P1605_LATE_LOG_LIMIT) {
        if (++late_poll >= P1605_LATE_POLL_DIV) {
            late_poll = 0u;
            struct hakios_p1605_resume_trace tr;
            hakios_p1605_trace_snapshot(&tr, false);
            struct hakios_p1605_tramp_data td;
            hakios_p1605_tramp_snapshot(ts, &td);
            uint64_t fv = 0, fesr = 0, felr = 0, ffar = 0, fsrc = 0;
            hakios_p1605_fault_read(&fv, &fesr, &felr, &ffar, &fsrc);
            uint32_t cur_late_ok = tcs->late_reset_ok;
            uint32_t cur_inl_ok = tcs->resume_inline_ok;
            uint32_t cur_rcv = tcs->rc_valid;
            if (p1605_late_trace_changed(late_mask, tr.stage_mask, late_stage, tr.last_stage,
                late_hits, tr.reset_hits, late_tramp_hits, td.hits, late_fv, fv,
                late_ok_prev, cur_late_ok, late_inl_prev, cur_inl_ok, late_rcv_prev, cur_rcv)) {
                late_mask = tr.stage_mask;
                late_stage = tr.last_stage;
                late_hits = tr.reset_hits;
                late_tramp_hits = td.hits;
                late_fv = fv;
                late_ok_prev = cur_late_ok;
                late_inl_prev = cur_inl_ok;
                late_rcv_prev = cur_rcv;
                late_logs++;
                say("p1605-3b2-late: slot=%u late_ok=%u inline_ok=%u rc_valid=%u rc=%d mask=0x%x last=%u hits=%u tramp_hits=%llu tramp_el=0x%llx fault=%llu esr=0x%llx elr=0x%llx far=0x%llx fsrc=%llu\n",
                    ts, cur_late_ok, cur_inl_ok, cur_rcv, tcs->last_rc,
                    tr.stage_mask, tr.last_stage, tr.reset_hits,
                    (unsigned long long)td.hits, (unsigned long long)td.current_el,
                    (unsigned long long)fv, (unsigned long long)fesr,
                    (unsigned long long)felr, (unsigned long long)ffar, (unsigned long long)fsrc);
            }
        }
    }
}
static int p1605_psci3b2_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    uint32_t in_mask = 0u, rok = 0u, iok = 0u, abt = 0u, err = 0u, to = 0u;
    uint32_t nat = 0u, tmr = 0u, unp = 0u, rty = 0u;
    uint32_t att[P1605_BIG_CORES] = {0};
    uint64_t cms[P1605_BIG_CORES] = {0}, th[P1605_BIG_CORES] = {0};
    for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
        struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[s];
        struct hakios_p1605_tramp_data td;
        hakios_p1605_tramp_snapshot(s, &td);
        if (__atomic_load_n(&cs->in_c2, __ATOMIC_ACQUIRE) != 0u)
            in_mask |= (1u << s);
        att[s] = __atomic_load_n(&cs->attempts, __ATOMIC_ACQUIRE);
        rok += cs->resume_reset_ok;
        iok += cs->resume_inline_ok;
        abt += __atomic_load_n(&cs->smc_aborts, __ATOMIC_ACQUIRE);
        err += cs->smc_err;
        to += cs->timed_out;
        nat += cs->wake_natural;
        tmr += cs->wake_timer_sgi;
        unp += cs->wake_unpark_sgi;
        rty += cs->wake_retry_sgi;
        cms[s] = p1605_core_c2_ms(cs, NULL);
        th[s] = td.hits;
    }
    struct hakios_p1605_resume_trace tr;
    hakios_p1605_trace_snapshot(&tr, false);
    uint64_t fv = 0, fesr = 0, felr = 0, ffar = 0, fsrc = 0;
    hakios_p1605_fault_read(&fv, &fesr, &felr, &ffar, &fsrc);
    char out[1024];
    uint32_t mig_ok = 0u, mig_mv = 0u, mig_ea = 0u, mig_lo = 0u, spi_mv = 0u;
    for (uint32_t s = 0u; s < P1605_BIG_CORES; s++) {
        mig_ok += hakios_p1605_3b2.cores[s].timer_mig_ok;
        mig_mv += hakios_p1605_3b2.cores[s].timer_mig_moved;
        mig_ea += hakios_p1605_3b2.cores[s].timer_mig_early;
        mig_lo += hakios_p1605_3b2.cores[s].timer_mig_local;
        spi_mv += hakios_p1605_3b2.cores[s].spi_moved;
    }
    snprintf(out,sizeof(out),"version=13 armed=0x%x done=%u tripped=%u trip_slot=%u pin_lit=%u rec=%u in_mask=0x%x att=%u(%u/%u/%u/%u) rok=%u iok=%u abt=%u err=%u to=%u nat=%u tmr=%u unp=%u rty=%u pmu4=%u/%u off4=%u/%u noncpu=0x%x c2_ms=%llu/%llu/%llu/%llu tramp_src=%u tramp_err=%u corrupt=%u tramp_pa=0x%llx thits=%llu/%llu/%llu/%llu trace_mask=0x%x fault=%llu bus1606=%u(%u/%u/%u,e=%u,w=%u,f=%u) mig=%u/%u/%u/%u spimv=%u",
        __atomic_load_n(&hakios_p1605_3b2.armed,__ATOMIC_ACQUIRE),
        __atomic_load_n(&hakios_p1605_3b2.done,__ATOMIC_ACQUIRE),
        __atomic_load_n(&hakios_p1605_3b2.tripped,__ATOMIC_ACQUIRE),
        hakios_p1605_3b2.trip_slot, p1605_gov_pinned_lit ? 1u : 0u, big_cores, in_mask,
        att[0] + att[1] + att[2] + att[3], att[0], att[1], att[2], att[3],
        rok, iok, abt, err, to, nat, tmr, unp, rty,
        hakios_p1605_3b2.pmu_all4_off_samples, hakios_p1605_3b2.pmu_all4_samples,
        hakios_p1605_3b2.pmu_disp_off_all4_off_samples, hakios_p1605_3b2.pmu_disp_off_all4_samples,
        hakios_p1605_3b2.pmu_noncpu_last,
        (unsigned long long)cms[0], (unsigned long long)cms[1],
        (unsigned long long)cms[2], (unsigned long long)cms[3],
        hakios_p1605_3b2.tramp_src, hakios_p1605_3b2.tramp_err, hakios_p1605_3b2.tramp_corrupt,
        (unsigned long long)hakios_p1605_3b2.entry_pa,
        (unsigned long long)th[0], (unsigned long long)th[1],
        (unsigned long long)th[2], (unsigned long long)th[3],
        tr.stage_mask, (unsigned long long)fv,
        __atomic_load_n(&p1606_bus_active, __ATOMIC_ACQUIRE),
        p1606_bus_st.mif_khz, p1606_bus_st.int_khz, p1606_bus_st.fsys0_khz,
        p1606_bus_st.enters, p1606_bus_st.wakes, (unsigned)p1606_bus_st.fault,
        mig_ok, mig_mv, mig_ea, mig_lo, spi_mv);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1605_psci3b2,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1605_psci3b2_sysctl,"A","P1605 Phase 3B-2 BIG0..BIG3 core-only C2 powerdown and warm-reset resume stats");
__attribute__((weak)) void hakios_p1593_wifi_pcie_state(unsigned *gated,unsigned *gates){if(gated)*gated=0;if(gates)*gates=0;}
__attribute__((weak)) void hakios_p1593_wifi_stats_get(unsigned *ui_off,uint64_t *quiesced,unsigned *auto_pm){if(ui_off)*ui_off=0;if(quiesced)*quiesced=0;if(auto_pm)*auto_pm=0;}
__attribute__((weak)) void hakios_p1593_bt_stats_get(unsigned *gated,unsigned *gates,uint64_t *sleeps){if(gated)*gated=0;if(gates)*gates=0;if(sleeps)*sleeps=0;}
__attribute__((weak)) void hakios_p1593_abox_stats_get(unsigned *paused,unsigned *pauses,unsigned *resumes,uint64_t *paused_ms){if(paused)*paused=0;if(pauses)*pauses=0;if(resumes)*resumes=0;if(paused_ms)*paused_ms=0;}
__attribute__((weak)) unsigned hakios_p1593_mag_rate_get(void){return 0;}
static int p1593_power_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned pcie_gated=0,pcie_gates=0,wifi_off=0,wifi_pm=0,bt_gated=0,bt_gates=0,ab_paused=0,ab_pauses=0,ab_resumes=0;
    uint64_t wifi_q=0,bt_sl=0,ab_ms=0;
    hakios_p1593_wifi_pcie_state(&pcie_gated,&pcie_gates);
    hakios_p1593_wifi_stats_get(&wifi_off,&wifi_q,&wifi_pm);
    hakios_p1593_bt_stats_get(&bt_gated,&bt_gates,&bt_sl);
    hakios_p1593_abox_stats_get(&ab_paused,&ab_pauses,&ab_resumes,&ab_ms);
    char out[448];
    snprintf(out,sizeof(out),
        "version=1 enabled=%u static_frames_ignored=%llu bg_storm_clamps=%llu big_rec=%u wifi_ui_off=%u pcie_qch_gated=%u pcie_gates=%u wifi_quiesced=%llu wifi_auto_pm=%u bt_gated=%u bt_gates=%u bt_sleeps=%llu abox_paused=%u abox_pauses=%u abox_resumes=%u abox_paused_ms=%llu mag_rate_ms=%u scope=p1593_idle_power_gate",
        (unsigned)p1593_on,
        (unsigned long long)__atomic_load_n(&p1593_static_frames_ignored,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1593_bg_storm_clamps,__ATOMIC_RELAXED),
        __atomic_load_n(&p1592_pub_big_rec,__ATOMIC_RELAXED),
        wifi_off,pcie_gated,pcie_gates,(unsigned long long)wifi_q,wifi_pm,
        bt_gated,bt_gates,(unsigned long long)bt_sl,
        ab_paused,ab_pauses,ab_resumes,(unsigned long long)ab_ms,
        hakios_p1593_mag_rate_get());
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1593_power_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1593_power_stats,"A","P1593 idle hardware power gates, static-frame filter and daemon storm clamp");
bool hakios_p1594_acpm_clean(void);
bool hakios_p1594_cmu_live_khz(uint32_t *i,uint32_t *d,uint32_t *f);
uint64_t hakios_p1594_dpu_psr_idle_ms(uint64_t now);
bool hakios_p1594_gpu_is_off(void);
bool hakios_p1594_mfc_is_idle(void);
void hakios_p1594_mfc_stats_get(unsigned *off,unsigned *gates,unsigned *wakes);
unsigned hakios_p1594_chg_saves_get(void);
__attribute__((weak)) bool hakios_p1594_acpm_clean(void){return false;}
__attribute__((weak)) bool hakios_p1594_cmu_live_khz(uint32_t *i,uint32_t *d,uint32_t *f){if(i)*i=0;if(d)*d=0;if(f)*f=0;return false;}
__attribute__((weak)) uint64_t hakios_p1594_dpu_psr_idle_ms(uint64_t now){(void)now;return 0;}
__attribute__((weak)) bool hakios_p1594_gpu_is_off(void){return false;}
__attribute__((weak)) bool hakios_p1594_mfc_is_idle(void){return true;}
__attribute__((weak)) void hakios_p1594_mfc_stats_get(unsigned *off,unsigned *gates,unsigned *wakes){if(off)*off=0;if(gates)*gates=0;if(wakes)*wakes=0;}
__attribute__((weak)) unsigned hakios_p1594_chg_saves_get(void){return 0;}
int hakios_p1595_mif_init_fvp(void);
int hakios_p1595_mif_set(uint32_t khz);
bool hakios_p1595_cmu_mif_live(uint32_t *pll,uint32_t *ddr,uint32_t *mux);
void hakios_p1595_mfc_try_idle(void);
unsigned hakios_p1595_mfc_skip_get(void);
uint32_t hakios_p1596_mfc_dbg_get(void);
__attribute__((weak)) int hakios_p1595_mif_init_fvp(void){return ENXIO;}
__attribute__((weak)) int hakios_p1595_mif_set(uint32_t khz){(void)khz;return ENXIO;}
__attribute__((weak)) bool hakios_p1595_cmu_mif_live(uint32_t *pll,uint32_t *ddr,uint32_t *mux){if(pll)*pll=0;if(ddr)*ddr=0;if(mux)*mux=0;return false;}
__attribute__((weak)) void hakios_p1595_mfc_try_idle(void){}
__attribute__((weak)) unsigned hakios_p1595_mfc_skip_get(void){return 0;}
__attribute__((weak)) uint32_t hakios_p1596_mfc_dbg_get(void){return 0;}
extern unsigned hakios_p12712_ufs_state(void);

static void
p1594_bus_publish_locked(void)
{
	__atomic_store_n(&p1594_pub_int_khz, p1594_bus_st.int_khz, __ATOMIC_RELAXED);
	__atomic_store_n(&p1594_pub_disp_khz, p1594_bus_st.disp_khz, __ATOMIC_RELAXED);
	__atomic_store_n(&p1594_pub_fsys0_khz, p1594_bus_st.fsys0_khz, __ATOMIC_RELAXED);
	__atomic_store_n(&p1594_pub_enters, p1594_bus_st.enters, __ATOMIC_RELAXED);
	__atomic_store_n(&p1594_pub_wakes, p1594_bus_st.wakes, __ATOMIC_RELAXED);
	__atomic_store_n(&p1594_pub_fault, (unsigned)p1594_bus_st.fault, __ATOMIC_RELAXED);
	__atomic_store_n(&p1595_pub_fvp_ready, (unsigned)p1595_mif_st.fvp_ready, __ATOMIC_RELAXED);
	__atomic_store_n(&p1595_pub_mif_scaled, (unsigned)p1595_mif_st.scaled, __ATOMIC_RELAXED);
	__atomic_store_n(&p1595_pub_mif_khz, p1595_mif_st.mif_khz, __ATOMIC_RELAXED);
	__atomic_store_n(&p1595_pub_mif_enters, p1595_mif_st.enters, __ATOMIC_RELAXED);
	__atomic_store_n(&p1595_pub_mif_wakes, p1595_mif_st.wakes, __ATOMIC_RELAXED);
	__atomic_store_n(&p1595_pub_mif_fault, (unsigned)p1595_mif_st.fault, __ATOMIC_RELAXED);
	__atomic_store_n(&p1595_pub_fvp_err, p1595_mif_st.fvp_err, __ATOMIC_RELAXED);
	__atomic_store_n(&p1595_pub_set_err, p1595_mif_st.set_err, __ATOMIC_RELAXED);
}

static void
p1595_mif_restore_locked(void)
{
	uint64_t now, enter;
	bool was_scaled = p1595_mif_st.scaled;
	int em = 0;

	if (!was_scaled && p1595_mif_st.mif_khz == (uint32_t)P1595_MIF_AWAKE_KHZ)
		return;
	while (p1595_mif_st.mif_khz != (uint32_t)P1595_MIF_AWAKE_KHZ) {
		uint32_t next = p1596_on
		    ? p1596_mif_next_up(p1595_mif_st.mif_khz)
		    : p1595_mif_next_up(p1595_mif_st.mif_khz);
		if (next == 0u)
			next = P1595_MIF_AWAKE_KHZ;
		uint32_t prev = p1595_mif_st.mif_khz;
		uint64_t started = mach_absolute_time();
		em = hakios_p1595_mif_set(next);
		p96d_record(P96D_E_STEP, P96D_STAGE_MIF_WAKE, 0, 0, prev, next, em, 0, mach_absolute_time()-started);
		if (em != 0) {
			p1595_mif_st.set_err = em;
			p1595_mif_st.fault = true;
			break;
		}
		p1595_mif_st.mif_khz = next;
	}
	now = mach_absolute_time();
	enter = __atomic_exchange_n(&p1595_mif_enter_at, 0ull, __ATOMIC_ACQ_REL);
	if (enter && now > enter) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(now - enter, &ns);
		__atomic_fetch_add(&p1595_mif_total_ns, ns, __ATOMIC_RELAXED);
	}
	p1595_mif_st.scaled = false;
	if (was_scaled)
		p1595_mif_st.wakes++;
	if (em == 0)
		p1595_mif_st.mif_khz = P1595_MIF_AWAKE_KHZ;
}

static void
p1594_bus_restore_locked(void)
{
	uint64_t now, enter;
	int e_fsys = 0, e_int = 0, e_disp = 0;
	bool was_scaled = p1594_bus_st.scaled;
	bool any_lowered = was_scaled || p1595_mif_st.scaled ||
	    p1595_mif_st.mif_khz != (uint32_t)P1595_MIF_AWAKE_KHZ ||
	    p1594_bus_st.fsys0_khz != P1594_FSYS0_AWAKE_KHZ ||
	    p1594_bus_st.int_khz != P1594_INT_AWAKE_KHZ ||
	    p1594_bus_st.disp_khz != P1594_DISP_AWAKE_KHZ;

	if (!any_lowered) {
		__atomic_store_n(&p1594_bus_scaled, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&p1594_bus_active, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&p1594_bus_wake_req, 0u, __ATOMIC_RELEASE);
		return;
	}
	uint32_t wake_sources=__atomic_exchange_n(&p96d_pending_src, 0u, __ATOMIC_ACQ_REL);
	uint32_t first_source=__atomic_exchange_n(&p96d_first_src, 0u, __ATOMIC_ACQ_REL);
	p96d_record(P96D_E_WAKE,0,wake_sources,p96d_block_mask,0,0,0,first_source,0);
	p96d_record(P96D_E_RESTORE_BEGIN, 0,wake_sources,
	    p96d_block_mask, 0, 0, 0, first_source, 0);
	/* ECT MINLOCK order on wake: restore FSYS0 and INT (534 MHz >= 400 MHz)
	 * STRICTLY BEFORE raising MIF back above 1014 MHz to 1794 MHz. */
	if (p1594_bus_st.fsys0_khz != P1594_FSYS0_AWAKE_KHZ) {
		uint64_t t=mach_absolute_time();
		e_fsys = hakios_acpm_dvfs_set(6u, P1594_FSYS0_AWAKE_KHZ);
		p96d_record(P96D_E_STEP,P96D_STAGE_FSYS_WAKE,0,0,p1594_bus_st.fsys0_khz,P1594_FSYS0_AWAKE_KHZ,e_fsys,0,mach_absolute_time()-t);
	}
	if (p1594_bus_st.int_khz != P1594_INT_AWAKE_KHZ) {
		uint64_t t=mach_absolute_time();
		e_int = hakios_acpm_dvfs_set(1u, P1594_INT_AWAKE_KHZ);
		p96d_record(P96D_E_STEP,P96D_STAGE_INT_WAKE,0,0,p1594_bus_st.int_khz,P1594_INT_AWAKE_KHZ,e_int,0,mach_absolute_time()-t);
	}
	if (e_int == 0) {
		p1594_bus_st.int_khz = P1594_INT_AWAKE_KHZ;
		p1595_mif_restore_locked();
	} else {
		p1595_mif_st.fault = true;
	}
	if (p1594_bus_st.disp_khz != P1594_DISP_AWAKE_KHZ) {
		uint64_t t=mach_absolute_time();
		e_disp = hakios_acpm_dvfs_set(8u, P1594_DISP_AWAKE_KHZ);
		p96d_record(P96D_E_STEP,P96D_STAGE_DISP_WAKE,0,0,p1594_bus_st.disp_khz,P1594_DISP_AWAKE_KHZ,e_disp,0,mach_absolute_time()-t);
	}
	now = mach_absolute_time();
	enter = __atomic_exchange_n(&p1594_bus_enter_at, 0ull, __ATOMIC_ACQ_REL);
	if (enter && now > enter) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(now - enter, &ns);
		__atomic_fetch_add(&p1594_bus_total_ns, ns, __ATOMIC_RELAXED);
	}
	p1594_bus_st.scaled = false;
	p1594_bus_st.quiet_windows = 0u;
	if (was_scaled)
		p1594_bus_st.wakes++;
	p1594_bus_st.fsys0_khz = P1594_FSYS0_AWAKE_KHZ;
	p1594_bus_st.int_khz = P1594_INT_AWAKE_KHZ;
	p1594_bus_st.disp_khz = P1594_DISP_AWAKE_KHZ;
	/* Keep P1596 bus-fault policy identical. MIF failure is evidence,
	 * not an extra reason to change the original bus fault latch. */
	if (e_fsys != 0 || e_int != 0 || e_disp != 0)
		p1594_bus_st.fault = true;
	if (e_fsys != 0 || e_int != 0 || e_disp != 0 || p1595_mif_st.fault) {
		__atomic_fetch_add(&p96d_restore_failed,1u,__ATOMIC_RELAXED);
		p96d_record(P96D_E_RESTORE_FAIL,0,0,0,(uint32_t)e_fsys,(uint32_t)e_int,e_disp,(unsigned)p1595_mif_st.fault,0);
	} else {
		p96d_record(P96D_E_RESTORE_DONE,0,0,0,0,0,0,0,0);
	}
	/* Preserve pending LOW until a settled governor tick can record it
	 * or explicitly report NO_SETTLED_SAMPLE after a competing wake. */
	p96d_pending_post=1u;
	__atomic_store_n(&p1594_bus_scaled, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&p1594_bus_active, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&p1594_bus_wake_req, 0u, __ATOMIC_RELEASE);
	p1594_bus_publish_locked();
}

static void
p1594_bus_enter_locked(void)
{
	int e1 = 0, e2 = 0, e3 = 0, e4 = 0, e5 = 0;

	if (p1594_bus_st.scaled || p1594_bus_st.fault ||
	    __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u ||
	    !hakios_p1594_acpm_clean())
		return;
	p96d_episode++;
	p96d_record(P96D_E_ENTER_BEGIN,0,0,p96d_block_mask,0,0,0,0,0);
	p96d_clock_capture(P96D_CLOCK_PRE);
	__atomic_store_n(&p1594_bus_active, 1u, __ATOMIC_RELEASE);
	uint64_t step_t=mach_absolute_time();
	e1 = hakios_acpm_dvfs_set(8u, P1594_DISP_IDLE_KHZ);
	p96d_record(P96D_E_STEP,P96D_STAGE_DISP,0,0,P1594_DISP_AWAKE_KHZ,P1594_DISP_IDLE_KHZ,e1,0,mach_absolute_time()-step_t);
	if (e1 == 0)
		p1594_bus_st.disp_khz = P1594_DISP_IDLE_KHZ;
	if (e1 == 0 && __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u) {
		p96d_record(P96D_E_ENTER_ABORT,P96D_STAGE_DISP,0,0,0,0,0,0,0);
		p1594_bus_restore_locked();
		return;
	}
	/* P1595 Option B1: ECT MINLOCK order on enter — step MIF conservatively
	 * 1794 -> 1539 -> 1352 -> 1014 MHz while INT is still at 534 MHz (>= 400).
	 * On any FVP or MIF error, restore MIF to 1794 MHz and fall back cleanly to
	 * INT/DISP/FSYS0 scaling without faulting the rest of the bus path. */
	if (e1 == 0 && p1595_on && !p1595_mif_st.fault) {
		if (!p1595_mif_st.fvp_ready) {
			int fe = hakios_p1595_mif_init_fvp();
			p96d_record(P96D_E_FVP,P96D_STAGE_MIF,0,0,0,0,fe,0,0);
			p1595_mif_st.fvp_err = fe;
			if (fe == 0) {
				p1595_mif_st.fvp_ready = true;
			} else {
				p1595_mif_st.fault = true;
			}
		}
		if (p1595_mif_st.fvp_ready && !p1595_mif_st.fault) {
			uint32_t target = p1596_on
			    ? (uint32_t)P1596_MIF_IDLE_KHZ
			    : (uint32_t)P1595_MIF_IDLE_KHZ;
			uint32_t cur = p1595_mif_st.mif_khz;
			bool mif_ok = true;
			while (cur != target) {
				uint32_t next = p1596_on
				    ? p1596_mif_next_down(cur)
				    : p1595_mif_next_down(cur);
				int em;
				if (next == 0u) { mif_ok = false; break; }
				if (__atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u) {
					p96d_record(P96D_E_ENTER_ABORT,P96D_STAGE_MIF,0,0,cur,target,0,0,0);
					p1594_bus_restore_locked();
					return;
				}
				uint64_t started=mach_absolute_time();
				em = hakios_p1595_mif_set(next);
				p96d_record(P96D_E_STEP,P96D_STAGE_MIF,0,0,cur,next,em,0,mach_absolute_time()-started);
				if (em != 0) {
					p1595_mif_st.set_err = em;
					p1595_mif_st.fault = true;
					say("p1595-mif: step %u->%u failed e=%d restoring\n", cur, next, em);
					mif_ok = false;
					break;
				}
				cur = next;
				p1595_mif_st.mif_khz = cur;
			}
			if (mif_ok && cur == target) {
				p1595_mif_st.scaled = true;
				p1595_mif_st.enters++;
				p96d_record(P96D_E_STEP,P96D_STAGE_MIF,0,0,cur,target,0,1u,0);
				__atomic_store_n(&p1595_mif_enter_at, mach_absolute_time(), __ATOMIC_RELEASE);
				if (p1595_mif_st.enters == 1u) {
					uint32_t mpll = 0, mddr = 0, mmux = 0;
					(void)hakios_p1595_cmu_mif_live(&mpll, &mddr, &mmux);
					say("p1595-mif: entered static-screen MIF=%u cmu_pll=%u ddrphy2x=%u mux=%u\n",
					    p1595_mif_st.mif_khz, mpll, mddr, mmux);
				}
			} else {
				p1595_mif_restore_locked();
			}
		}
	}
	if (e1 == 0 && __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u) {
		p96d_record(P96D_E_ENTER_ABORT,P96D_STAGE_MIF,0,0,0,0,0,0,0);
		p1594_bus_restore_locked();
		return;
	}
	if (e1 == 0) {
		step_t=mach_absolute_time();
		e2 = hakios_acpm_dvfs_set(1u, P1594_INT_MID_KHZ);
		p96d_record(P96D_E_STEP,P96D_STAGE_INT_MID,0,0,p1594_bus_st.int_khz,P1594_INT_MID_KHZ,e2,0,mach_absolute_time()-step_t);
		if (e2 == 0)
			p1594_bus_st.int_khz = P1594_INT_MID_KHZ;
	}
	if (e1 == 0 && e2 == 0 && __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u) {
		p96d_record(P96D_E_ENTER_ABORT,P96D_STAGE_INT_MID,0,0,0,0,0,0,0);
		p1594_bus_restore_locked();
		return;
	}
	if (e1 == 0 && e2 == 0) {
		step_t=mach_absolute_time();
		e3 = hakios_acpm_dvfs_set(1u, P1594_INT_IDLE_KHZ);
		p96d_record(P96D_E_STEP,P96D_STAGE_INT_IDLE,0,0,p1594_bus_st.int_khz,P1594_INT_IDLE_KHZ,e3,0,mach_absolute_time()-step_t);
		if (e3 == 0)
			p1594_bus_st.int_khz = P1594_INT_IDLE_KHZ;
	}
	if (e1 == 0 && e2 == 0 && e3 == 0 && __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u) {
		p96d_record(P96D_E_ENTER_ABORT,P96D_STAGE_INT_IDLE,0,0,0,0,0,0,0);
		p1594_bus_restore_locked();
		return;
	}
	if (e1 == 0 && e2 == 0 && e3 == 0) {
		step_t=mach_absolute_time();
		e4 = hakios_acpm_dvfs_set(6u, P1594_FSYS0_MID_KHZ);
		p96d_record(P96D_E_STEP,P96D_STAGE_FSYS_MID,0,0,p1594_bus_st.fsys0_khz,P1594_FSYS0_MID_KHZ,e4,0,mach_absolute_time()-step_t);
		if (e4 == 0)
			p1594_bus_st.fsys0_khz = P1594_FSYS0_MID_KHZ;
	}
	if (e1 == 0 && e2 == 0 && e3 == 0 && e4 == 0 && __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u) {
		p96d_record(P96D_E_ENTER_ABORT,P96D_STAGE_FSYS_MID,0,0,0,0,0,0,0);
		p1594_bus_restore_locked();
		return;
	}
	if (e1 == 0 && e2 == 0 && e3 == 0 && e4 == 0) {
		step_t=mach_absolute_time();
		e5 = hakios_acpm_dvfs_set(6u, P1594_FSYS0_IDLE_KHZ);
		p96d_record(P96D_E_STEP,P96D_STAGE_FSYS_IDLE,0,0,p1594_bus_st.fsys0_khz,P1594_FSYS0_IDLE_KHZ,e5,0,mach_absolute_time()-step_t);
		if (e5 == 0)
			p1594_bus_st.fsys0_khz = P1594_FSYS0_IDLE_KHZ;
	}
	if (e1 != 0 || e2 != 0 || e3 != 0 || e4 != 0 || e5 != 0 ||
	    !hakios_p1594_acpm_clean()) {
		p96d_record(P96D_E_ENTER_ABORT,0,0,0,(unsigned)e1,(unsigned)e2,e3,((unsigned)e4<<16)|(unsigned)e5,0);
		say("p1594-bus: enter fault e=%d/%d/%d/%d/%d restoring\n", e1, e2, e3, e4, e5);
		p1594_bus_st.fault = true;
		p1594_bus_restore_locked();
		return;
	}
	p1594_bus_st.scaled = true;
	p1594_bus_st.enters++;
	p96d_record(P96D_E_ENTER_OK,0,0,0,0,0,0,0,0);
	p96d_pending_low=1u;
	if (p1594_bus_st.enters == 1u)
		say("p1594-bus: entered static-screen DVFS int=%u disp=%u fsys0=%u mif=%u\n",
		    p1594_bus_st.int_khz, p1594_bus_st.disp_khz, p1594_bus_st.fsys0_khz, p1595_mif_st.mif_khz);
	__atomic_store_n(&p1594_bus_enter_at, mach_absolute_time(), __ATOMIC_RELEASE);
	__atomic_store_n(&p1594_bus_scaled, 1u, __ATOMIC_RELEASE);
	p1594_bus_publish_locked();
	if (__atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u)
		p1594_bus_restore_locked();
}

static void
p1606_bus_restore_locked(unsigned reason)
{
	bool was_scaled = p1606_bus_st.scaled;
	bool any_lowered = was_scaled ||
	    p1606_bus_st.mif_khz != (uint32_t)P1595_MIF_AWAKE_KHZ ||
	    p1606_bus_st.int_khz != (uint32_t)P1594_INT_AWAKE_KHZ ||
	    p1606_bus_st.fsys0_khz != (uint32_t)P1594_FSYS0_AWAKE_KHZ;
	if (!any_lowered) {
		__atomic_store_n(&p1606_bus_active, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&p1606_bus_wake_req, 0u, __ATOMIC_RELEASE);
		return;
	}
	int e_fsys = 0, e_int = 0;
	if (p1594_bus_st.int_khz != P1594_INT_AWAKE_KHZ)
		e_int = hakios_p1606_int_set(P1594_INT_AWAKE_KHZ);
	if (e_int == 0) {
		p1594_bus_st.int_khz = P1594_INT_AWAKE_KHZ;
		p1595_mif_restore_locked();
	} else {
		p1595_mif_st.fault = true;
	}
	p1594_bus_st.fsys0_khz = P1594_FSYS0_AWAKE_KHZ;
	p1606_bus_st.scaled = false;
	p1606_bus_st.quiet_windows = 0u;
	p1606_bus_st.mif_khz = P1595_MIF_AWAKE_KHZ;
	p1606_bus_st.int_khz = P1594_INT_AWAKE_KHZ;
	p1606_bus_st.fsys0_khz = P1594_FSYS0_AWAKE_KHZ;
	if (was_scaled)
		p1606_bus_st.wakes++;
	if (e_fsys != 0 || e_int != 0 || p1595_mif_st.fault) {
		p1606_bus_st.fault = true;
		p1606_bus_st.last_err = e_int ? e_int : (e_fsys ? e_fsys : p1595_mif_st.set_err);
		say("p1606-bus: restore fault e_int=%d e_fsys=%d mif_fault=%u\n", e_int, e_fsys, (unsigned)p1595_mif_st.fault);
	} else if (was_scaled && p1606_bus_st.wakes <= (uint32_t)P1606_BUS_LOG_LIMIT) {
		say("p1606-bus: restored awake DVFS mif=%u int=%u fsys0=%u reason=%u wakes=%u\n",
		    p1606_bus_st.mif_khz, p1606_bus_st.int_khz, p1606_bus_st.fsys0_khz, reason, p1606_bus_st.wakes);
	}
	__atomic_store_n(&p1606_bus_active, 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&p1606_bus_wake_req, 0u, __ATOMIC_RELEASE);
	p1594_bus_publish_locked();
}

static void
p1606_bus_enter_locked(void)
{
	if (p1606_bus_st.scaled || p1606_bus_st.fault || p1594_bus_st.scaled ||
	    p1594_bus_st.fault || p1595_mif_st.fault ||
	    __atomic_load_n(&p1606_bus_wake_req, __ATOMIC_ACQUIRE) != 0u ||
	    !hakios_p1594_acpm_clean())
		return;
	if (p1594_bus_st.int_khz != P1594_INT_AWAKE_KHZ ||
	    p1595_mif_st.mif_khz != (uint32_t)P1595_MIF_AWAKE_KHZ)
		return;
	__atomic_store_n(&p1606_bus_active, 1u, __ATOMIC_RELEASE);
	if (!p1595_mif_st.fvp_ready) {
		int fe = hakios_p1595_mif_init_fvp();
		p1595_mif_st.fvp_err = fe;
		if (fe == 0) {
			p1595_mif_st.fvp_ready = true;
		} else {
			p1595_mif_st.fault = true;
			p1606_bus_st.fault = true;
			p1606_bus_st.last_err = fe;
			__atomic_store_n(&p1606_bus_active, 0u, __ATOMIC_RELEASE);
			return;
		}
	}
	/* ECT MINLOCK order: step MIF 1794 -> 1014 MHz while INT == 534 MHz */
	uint32_t cur = p1595_mif_st.mif_khz;
	while (cur != (uint32_t)P1606_BUS_MIF_KHZ) {
		uint32_t next = p1595_mif_next_down(cur);
		if (next == 0u) { p1606_bus_st.fault = true; p1606_bus_restore_locked(9u); return; }
		if (__atomic_load_n(&p1606_bus_wake_req, __ATOMIC_ACQUIRE) != 0u) {
			p1606_bus_restore_locked(5u); return;
		}
		int em = hakios_p1606_mif_set(next);
		if (em != 0) {
			p1595_mif_st.set_err = em;
			p1595_mif_st.fault = true;
			p1606_bus_st.fault = true;
			p1606_bus_st.last_err = em;
			say("p1606-bus: MIF %u->%u failed e=%d restoring\n", cur, next, em);
			p1606_bus_restore_locked(9u);
			return;
		}
		cur = next;
		p1595_mif_st.mif_khz = cur;
		p1606_bus_st.mif_khz = cur;
	}
	int e_int = hakios_p1606_int_set(P1606_BUS_INT_KHZ);
	if (e_int == 0) {
		p1594_bus_st.int_khz = P1606_BUS_INT_KHZ;
		p1606_bus_st.int_khz = P1606_BUS_INT_KHZ;
	}
	/* Keep FSYS0 untouched at 336 MHz (P1606_BUS_FSYS0_KHZ == P1594_FSYS0_AWAKE_KHZ)
	 * so routine UFS I/O and 5 s var-flush run safely without waking P1606-B. */
	int e_fsys = 0;
	if (e_int == 0) {
		p1594_bus_st.fsys0_khz = P1606_BUS_FSYS0_KHZ;
		p1606_bus_st.fsys0_khz = P1606_BUS_FSYS0_KHZ;
	}
	if (e_int != 0 || e_fsys != 0 || !hakios_p1594_acpm_clean()) {
		p1606_bus_st.fault = true;
		p1606_bus_st.last_err = e_int ? e_int : e_fsys;
		say("p1606-bus: enter fault e_int=%d e_fsys=%d restoring\n", e_int, e_fsys);
		p1606_bus_restore_locked(9u);
		return;
	}
	p1606_bus_st.scaled = true;
	p1606_bus_st.enters++;
	if (p1606_bus_st.enters <= (uint32_t)P1606_BUS_LOG_LIMIT)
		say("p1606-bus: entered active thermal DVFS mif=%u int=%u fsys0=%u disp=%u big_cap=%u lit_cap=%u therm=L%u enters=%u\n",
		    p1606_bus_st.mif_khz, p1606_bus_st.int_khz, p1606_bus_st.fsys0_khz,
		    (uint32_t)P1606_BUS_DISP_KHZ,
		    p1606_active_big_cap_khz(true, p1592_therm.level, 0u, false, false),
		    p1606_active_lit_cap_khz(true, p1592_therm.level, 0u, false, false, false),
		    p1592_therm.level, p1606_bus_st.enters);
	p1594_bus_publish_locked();
	if (__atomic_load_n(&p1606_bus_wake_req, __ATOMIC_ACQUIRE) != 0u)
		p1606_bus_restore_locked(5u);
}

void
hakios_p1594_bus_wake_reason_sync(unsigned source)
{
	p96d_note_wake(source);
	/* P1606-B keeps FSYS0 at 336 MHz, DISP at 400 MHz, INT at 336 MHz, and MIF
	 * at 1014 MHz (16.2 GB/s), so DECON/Mali/MFC/UFS (including 5 s var-flush)
	 * do not wake P1606-B; only static-screen P1594 bus restores here. */
	if (__atomic_load_n(&p1594_bus_active, __ATOMIC_ACQUIRE) == 0u)
		return;
	__atomic_store_n(&p1594_bus_wake_req, 1u, __ATOMIC_RELEASE);
	if (ml_at_interrupt_context()) {
		__atomic_fetch_add(&p96d_irq_deferred,1u,__ATOMIC_RELAXED);
		if (p1594_bus_wake_call)
			thread_call_enter(p1594_bus_wake_call);
		return;
	}
	lck_mtx_lock(&p1594_bus_lock);
	p1594_bus_restore_locked();
	lck_mtx_unlock(&p1594_bus_lock);
}

void
hakios_p1594_bus_wake_sync(void)
{
	hakios_p1594_bus_wake_reason_sync(P96D_SRC_UNKNOWN);
}

static void
p1594_bus_wake_worker(__unused thread_call_param_t a, __unused thread_call_param_t b)
{
	lck_mtx_lock(&p1594_bus_lock);
	if (p1594_bus_st.scaled || __atomic_load_n(&p1594_bus_active, __ATOMIC_ACQUIRE) != 0u ||
	    __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u)
		p1594_bus_restore_locked();
	if (__atomic_load_n(&p1606_bus_wake_req, __ATOMIC_ACQUIRE) != 0u)
		p1606_bus_restore_locked(4u);
	lck_mtx_unlock(&p1594_bus_lock);
}

static void
p1594_bus_wake_async(void)
{
	if (__atomic_load_n(&p1594_bus_active, __ATOMIC_ACQUIRE) == 0u)
		return;
	__atomic_store_n(&p1594_bus_wake_req, 1u, __ATOMIC_RELEASE);
	if (p1594_bus_wake_call)
		thread_call_enter(p1594_bus_wake_call);
}

static void
p1606_bus_wake_async(void)
{
	if (__atomic_load_n(&p1606_bus_active, __ATOMIC_ACQUIRE) == 0u)
		return;
	__atomic_store_n(&p1606_bus_wake_req, 1u, __ATOMIC_RELEASE);
	if (p1594_bus_wake_call)
		thread_call_enter(p1594_bus_wake_call);
}

static int
p1594_bus_stats(__unused struct sysctl_oid *o, __unused void *a, __unused int b, struct sysctl_req *req)
{
	if (req->newptr)
		return EPERM;
	uint32_t cmu_i = 0, cmu_d = 0, cmu_f = 0;
	unsigned mfc_off = 0, mfc_gates = 0, mfc_wakes = 0;
	uint64_t total_ns = __atomic_load_n(&p1594_bus_total_ns, __ATOMIC_RELAXED);
	(void)hakios_p1594_cmu_live_khz(&cmu_i, &cmu_d, &cmu_f);
	hakios_p1594_mfc_stats_get(&mfc_off, &mfc_gates, &mfc_wakes);
	if (__atomic_load_n(&p1594_bus_scaled, __ATOMIC_ACQUIRE) != 0u) {
		uint64_t enter = __atomic_load_n(&p1594_bus_enter_at, __ATOMIC_ACQUIRE), now = mach_absolute_time(), cur = 0;
		if (enter && now > enter) {
			absolutetime_to_nanoseconds(now - enter, &cur);
			total_ns += cur;
		}
	}
	char out[464];
	snprintf(out, sizeof(out),
	    "version=1 enabled=%u bus_scaled=%u int_khz=%u disp_khz=%u fsys0_khz=%u cmu_int_khz=%u cmu_disp_khz=%u cmu_fsys0_khz=%u bus_enters=%u bus_wakes=%u bus_ms=%llu bus_fault=%u mfc_pd_off=%u mfc_gates=%u mfc_wakes=%u big_floor_khz=%u fg_sticky_saves=%llu storm_lit_clamps=%llu chg_saves=%u scope=p1594_static_bus_dvfs_and_mfc_gate",
	    (unsigned)p1594_on,
	    __atomic_load_n(&p1594_bus_scaled, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&p1594_pub_int_khz, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1594_pub_disp_khz, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1594_pub_fsys0_khz, __ATOMIC_RELAXED),
	    cmu_i, cmu_d, cmu_f,
	    __atomic_load_n(&p1594_pub_enters, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1594_pub_wakes, __ATOMIC_RELAXED),
	    (unsigned long long)(total_ns / NSEC_PER_MSEC),
	    __atomic_load_n(&p1594_pub_fault, __ATOMIC_RELAXED),
	    mfc_off, mfc_gates, mfc_wakes,
	    __atomic_load_n(&p1594_pub_big_floor, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p1594_fg_st.sticky_saves, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p1594_storm_lit_clamps, __ATOMIC_RELAXED),
	    hakios_p1594_chg_saves_get());
	return SYSCTL_OUT(req, out, strlen(out) + 1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1594_bus_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1594_bus_stats,"A","P1594 static-screen ACPM bus DVFS, MFC PD gate and storm containment");
static int
p1595_mif_stats(__unused struct sysctl_oid *o, __unused void *a, __unused int b, struct sysctl_req *req)
{
	if (req->newptr)
		return EPERM;
	uint32_t mpll = 0, mddr = 0, mmux = 0;
	unsigned mfc_off = 0, mfc_gates = 0, mfc_wakes = 0;
	uint64_t total_ns = __atomic_load_n(&p1595_mif_total_ns, __ATOMIC_RELAXED);
	(void)hakios_p1595_cmu_mif_live(&mpll, &mddr, &mmux);
	hakios_p1594_mfc_stats_get(&mfc_off, &mfc_gates, &mfc_wakes);
	if (__atomic_load_n(&p1595_pub_mif_scaled, __ATOMIC_ACQUIRE) != 0u) {
		uint64_t enter = __atomic_load_n(&p1595_mif_enter_at, __ATOMIC_ACQUIRE), now = mach_absolute_time(), cur = 0;
		if (enter && now > enter) {
			absolutetime_to_nanoseconds(now - enter, &cur);
			total_ns += cur;
		}
	}
	char out[512];
	snprintf(out, sizeof(out),
	    "version=1 enabled=%u mif_fvp_ready=%u mif_scaled=%u mif_khz=%u cmu_mif_pll_khz=%u cmu_ddrphy2x_khz=%u cmu_mif_mux=%u mif_enters=%u mif_wakes=%u mif_ms=%llu mif_fault=%u mif_fvp_err=%d mif_set_err=%d storm_park_locks=%llu mfc_pd_off=%u mfc_gates=%u mfc_wakes=%u mfc_skip=%u scope=p1595_storm_lock_and_mif_dvfs",
	    (unsigned)p1595_on,
	    __atomic_load_n(&p1595_pub_fvp_ready, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1595_pub_mif_scaled, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&p1595_pub_mif_khz, __ATOMIC_RELAXED),
	    mpll, mddr, mmux,
	    __atomic_load_n(&p1595_pub_mif_enters, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1595_pub_mif_wakes, __ATOMIC_RELAXED),
	    (unsigned long long)(total_ns / NSEC_PER_MSEC),
	    __atomic_load_n(&p1595_pub_mif_fault, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1595_pub_fvp_err, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1595_pub_set_err, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p1595_storm_park_locks, __ATOMIC_RELAXED),
	    mfc_off, mfc_gates, mfc_wakes,
	    hakios_p1595_mfc_skip_get());
	return SYSCTL_OUT(req, out, strlen(out) + 1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1595_mif_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1595_mif_stats,"A","P1595 non-interactive storm lock, MFC idle gate fix and conservative static-screen MIF DVFS");
static int
p1596_mif676_stats(__unused struct sysctl_oid *o, __unused void *a, __unused int b, struct sysctl_req *req)
{
	char out[460];
	uint32_t mpll = 0, mddr = 0, mmux = 0;
	unsigned mfc_off = 0, mfc_gates = 0, mfc_wakes = 0;
	uint64_t total_ns = __atomic_load_n(&p1595_mif_total_ns, __ATOMIC_RELAXED);
	(void)hakios_p1595_cmu_mif_live(&mpll, &mddr, &mmux);
	hakios_p1594_mfc_stats_get(&mfc_off, &mfc_gates, &mfc_wakes);
	if (__atomic_load_n(&p1595_pub_mif_scaled, __ATOMIC_ACQUIRE) != 0u) {
		uint64_t enter = __atomic_load_n(&p1595_mif_enter_at, __ATOMIC_ACQUIRE), now = mach_absolute_time(), cur = 0;
		if (enter && now > enter) {
			absolutetime_to_nanoseconds(now - enter, &cur);
			total_ns += cur;
		}
	}
	snprintf(out, sizeof(out),
	    "version=1 enabled=%u mif_target_khz=%u mif_fvp_ready=%u mif_scaled=%u mif_khz=%u cmu_mif_pll_khz=%u cmu_ddrphy2x_khz=%u cmu_mif_mux=%u mif_enters=%u mif_wakes=%u mif_ms=%llu mif_fault=%u ufs_quiet_skips=%llu storm_vhot_mc=%d storm_lit_cap_khz=%u mfc_pd_off=%u mfc_gates=%u mfc_wakes=%u mfc_skip=%u mfc_dbg=%x scope=p1596_mif676_residency_and_storm598",
	    (unsigned)p1596_on,
	    (unsigned)P1596_MIF_IDLE_KHZ,
	    __atomic_load_n(&p1595_pub_fvp_ready, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1595_pub_mif_scaled, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&p1595_pub_mif_khz, __ATOMIC_RELAXED),
	    mpll, mddr, mmux,
	    __atomic_load_n(&p1595_pub_mif_enters, __ATOMIC_RELAXED),
	    __atomic_load_n(&p1595_pub_mif_wakes, __ATOMIC_RELAXED),
	    (unsigned long long)(total_ns / NSEC_PER_MSEC),
	    __atomic_load_n(&p1595_pub_mif_fault, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&p1596_ufs_quiet_skips, __ATOMIC_RELAXED),
	    (int)P1596_STORM_VHOT_SOC_MC,
	    (unsigned)P1596_STORM_LIT_VHOT_CAP_KHZ,
	    mfc_off, mfc_gates, mfc_wakes,
	    hakios_p1595_mfc_skip_get(),
	    hakios_p1596_mfc_dbg_get());
	if (req->newptr) return EPERM;
	return SYSCTL_OUT(req, out, strlen(out) + 1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1596_mif676_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1596_mif676_stats,"A","P1596 static-screen MIF 676 MHz DVFS, high residency, 598 MHz storm cap and MFC idle QCH gate");
extern uint64_t hakios_p1568_shadow_reason(unsigned which);
static int p1568_span_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[384];snprintf(out,sizeof(out),"version=1 span=%llu/%llu/%llu/%llu/%llu recovered=%llu shadow_reasons=%llu/%llu/%llu/%llu/%llu/%llu scope=bracketed_fg_not_raw_governor",
        (unsigned long long)__atomic_load_n(&p1568_span_reason[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1568_span_reason[1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1568_span_reason[2],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1568_span_reason[3],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1568_span_reason[4],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1568_span_recovered,__ATOMIC_RELAXED),
        (unsigned long long)hakios_p1568_shadow_reason(0),(unsigned long long)hakios_p1568_shadow_reason(1),(unsigned long long)hakios_p1568_shadow_reason(2),
        (unsigned long long)hakios_p1568_shadow_reason(3),(unsigned long long)hakios_p1568_shadow_reason(4),(unsigned long long)hakios_p1568_shadow_reason(5));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1568_span_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1568_span_stats,"A","CPU measurement brackets and placement reasons");
static int p1567_account_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned r[8],seen[8];for(unsigned j=0;j<8;j++){r[j]=__atomic_load_n(&p1567_reason[j],__ATOMIC_RELAXED);seen[j]=__atomic_load_n(&p1567_reason_seen[j],__ATOMIC_RELAXED);}
    char out[512];snprintf(out,sizeof(out),"version=1 reasons=%u/%u/%u/%u/%u/%u/%u/%u seen=%x/%x/%x/%x/%x/%x/%x/%x bounded=%llu/%llu shadow_calls=%llu shadow_config=%llx scope=reason_and_conservative_fg_bound",
        r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],seen[0],seen[1],seen[2],seen[3],seen[4],seen[5],seen[6],seen[7],
        (unsigned long long)__atomic_load_n(&p1567_bounds[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1567_bounds[1],__ATOMIC_RELAXED),
        (unsigned long long)hakios_p1567_shadow_info(true),(unsigned long long)hakios_p1567_shadow_info(false));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1567_account_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1567_account_stats,"A","Per-core invalidation and shadow coverage");
static uint64_t p142_idle_seq,p142_idle_at,p142_idle_ticks[8];
static unsigned p142_idle_valid;
static int p127142_cpu_idle(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    uint64_t seq=__atomic_load_n(&p142_idle_seq,__ATOMIC_SEQ_CST);
    if(seq&1)return EBUSY;
    uint64_t at=__atomic_load_n(&p142_idle_at,__ATOMIC_SEQ_CST),v[8];
    unsigned valid=__atomic_load_n(&p142_idle_valid,__ATOMIC_SEQ_CST);
    for(unsigned j=0;j<8;j++)v[j]=__atomic_load_n(&p142_idle_ticks[j],__ATOMIC_SEQ_CST);
    if(seq!=__atomic_load_n(&p142_idle_seq,__ATOMIC_SEQ_CST))return EBUSY;
    char out[320];snprintf(out,sizeof(out),"version=1 at=%llu valid=%x idle_ticks=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu scope=scheduler_not_power_state",
        (unsigned long long)at,valid,(unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],
        (unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127142_cpu_idle,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127142_cpu_idle,"A","Rev14.2 cached per-CPU scheduler idle counts");
static bool ever_idle[MAX_CPUS];

static bool
ever_idle_cpu(unsigned int i)
{
	return i < MAX_CPUS && ever_idle[i];
}

/* the M3s' limit for this many online (exynos-hotplug_governor.c get_hpgov_maxfreq with the device tree's values) */
static uint32_t
big_online_limit(uint32_t online)
{
	return online <= 2 ? 2314000 : 1794000;
}

/*
 * OCP (cpufreq_ocp=1; off by default). Samsung's kernel lets the M3s past 1794000 only while its OCP driver runs
 * (drivers/soc/samsung/exynos-ocp.c of Samsung's S9 kernel; read in the Apollo tree): the S2MPS18's over-current warning
 * for the CPU rail enabled (drivers/regulator/s2mps18.c: OCP_WARN1, 0xD3, = en << 7 | reset << 6 | level, from the PMIC
 * node's cpu_ocp_warn_en 1, cpu_ocp_warn_reset 0, cpu_ocp_warn_lv 0: 0x80), on which the M3s throttle themselves in
 * hardware when the rail's current nears its limit; the OCP controller told the DVFS level before each change (OCPINTCTL,
 * S3_0_C15_C12_5, [9:4] IRP = 2 x rate / min-freq - 2: exynos_ocp_irq_work()); and a throttle seen (OCPTHROTTCTL,
 * S3_0_C15_C12_7, bit 27 OCPTHROTTERRA) taking a level off the M3s' ceiling (down-step 1) until it is released. Without it,
 * control_ocp_operation(false) clips the M3s to max-freq-wo-ocp, 1794000 (exynos9810-star2lte_kor_26.dts, exynos-ocp node):
 * the ceiling this file has always kept. With it, the star2lte's own limits from the same tree: hotplug_governor dual_freq
 * 0x234f10 = 2314000 for one or two M3s, triple_freq and quad_freq 0x1d5ba0 = 1924000 for three or four; cpufreq domain@1
 * max-freq and policy-max 0x1d5ba0 = 1924000 (the eur_open tree has the same).
 * The flag is polled once a second, and the IRP written before a change of the M3s' rate that changes it, on an M3: the
 * thread bound to one as measure_mhz() does, interrupts off. The registers are the M3's own (an A55 has none: an undefined
 * instruction), so MIDR_EL1's implementer is checked first (0x53, Samsung). A throttle lowers the ceiling one level under
 * the rate; it is released after a second without one (Samsung: release-duration 15 ms, once the cluster's load is under
 * release-threshold 50%; polled here, so longer).
 * cpufreq_gov_big_oc=<kHz> (only with the OCP warning on): past Samsung's limits -- that ceiling whatever the number of M3s
 * online, at most 2704000 (the S9's advertised top: Samsung's for a single M3; 2704000/1156250 uV in the APM's table). The
 * thermal ceilings, the 96 C cut and the OCP throttle still apply. The user's choice, not Samsung's.
 */
#define OCP_PMIC_WARN1  0xD3            /* S2MPS18_PMIC_REG_OCP_WARN1 (CPU) */
#define OCP_PMIC_WARN2  0xD4            /* S2MPS18_PMIC_REG_OCP_WARN2 (GPU; read and logged only) */
#define OCP_WARN_CPU    0x80            /* en 1 << 7, reset 0 << 6, level 0 (the star2lte's PMIC node) */
#define OCP_WO_KHZ      1794000         /* max-freq-wo-ocp */
#define OCP_DUAL_KHZ    2314000         /* hotplug_governor dual_freq */
#define OCP_QUAD_KHZ    1924000         /* triple_freq, quad_freq, domain@1 max-freq/policy-max */
#define OCP_OC_MOST     2704000
#define OCP_MIN_KHZ     650000          /* domain@1 min-freq 0x9eb10: exynos_ocp_irq_work()'s min_freq */
#define OCP_IRP_MASK    0x3full
#define OCP_IRP_SHIFT   4
#define OCP_ERRA_BIT    (1ull << 27)

static bool ocp_on;                     /* the PMIC's CPU OCP warning on, as read back */
/*
 * cpufreq_ocp_regs=1: also the M3s' own OCP registers (OCPTHROTTCTL, GCUCTL, OCPINTCTL: exynos-ocp.c reads them at EL1
 * under Linux). Off by default: here the first access never came back (builds 14-19: the governor's thread stopped at
 * its first rate change, no "ocp: on cpu" line and no summaries after it, the M3s left at their start rate on every
 * core -- 105 C at boot, and the resets of builds 14-15 with 2704000 on all four). The PMIC's OCP warning alone is
 * what Samsung's limits with OCP stand on; the registers only took a level off after a hardware throttle.
 */
static uint32_t ocp_regs;
static uint32_t big_oc;                 /* cpufreq_gov_big_oc= (kHz; 0: Samsung's limits) */
/*
 * The M3s' limit by how many of them are busy (with OCP on): Samsung's hotplug governor takes M3s offline under a light
 * load and allows the CAL's top with one online (exynos-hotplug_governor.c), dual_freq 2314000 with two, triple/quad_freq
 * 1924000 with three or four (exynos9810-star2lte_kor_26.dts hotplug_governor). Nothing here takes an M3 offline: an
 * idle M3 is power-gated in WFI, which is what the rule is about, so the count is of the M3s busy in the last window
 * (BUSY_PCT and over). An M3 that wakes inside the window is caught by the next one (and by the OCP throttle, and the
 * thermal ceilings, meanwhile). cpufreq_gov_big_single/_dual/_quad=<kHz> (with cpufreq_ocp=1): each count's ceiling,
 * at most OCP_OC_MOST and the APM's own levels (2704000, 2314000, 2106000 ... in its table, each with its voltage).
 */
#define BUSY_PCT        30
static uint32_t big_single = OCP_OC_MOST, big_dual = 2314000, big_quad = 1924000;
static uint32_t ocp_clip;               /* kHz: the ceiling after a throttle (0: none) */
static uint32_t ocp_hits, ocp_irp = ~0u;
static bool ocp_regs_said;

struct ocp_m3 {
	uint64_t midr, thrott, gcu, intctl;
	uint32_t irp;
	bool write_irp, take_hit, hit, m3;
};

/* the M3s' ceiling with the OCP warning on, for this many M3s (see above) */
static uint32_t
ocp_big_limit(uint32_t online)
{
	if (big_oc != 0) {
		return big_oc;
	}
	return online <= 1 ? big_single : online == 2 ? big_dual : big_quad;
}

/* on an M3, interrupts off: its OCP registers read, the throttle flag taken, the IRP written, as asked */
static void
ocp_m3_regs(struct ocp_m3 *r)
{
	uint64_t v;

	__asm__ volatile ("mrs %0, MIDR_EL1" : "=r" (r->midr));
	r->m3 = ((r->midr >> 24) & 0xff) == 0x53;
	if (!r->m3) {
		return;
	}
	__asm__ volatile ("mrs %0, S3_0_C15_C12_7" : "=r" (r->thrott));
	__asm__ volatile ("mrs %0, S3_1_C15_C11_0" : "=r" (r->gcu));
	__asm__ volatile ("mrs %0, S3_0_C15_C12_5" : "=r" (r->intctl));
	r->hit = (r->thrott & OCP_ERRA_BIT) != 0;
	if (r->take_hit && r->hit) {
		v = r->thrott & ~OCP_ERRA_BIT;
		__asm__ volatile ("msr S3_0_C15_C12_7, %0\n isb" : : "r" (v) : "memory");
	}
	if (r->write_irp) {
		v = (r->intctl & ~(OCP_IRP_MASK << OCP_IRP_SHIFT)) | ((uint64_t)r->irp << OCP_IRP_SHIFT);
		__asm__ volatile ("msr S3_0_C15_C12_5, %0\n isb" : : "r" (v) : "memory");
	}
}

/* ocp_m3_regs() on the first M3 the scheduler has (measure_mhz()'s way); false when there is none or it is no M3 */
static bool
ocp_on_m3(struct ocp_m3 *r)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	boolean_t enabled;
	int cpu = -1;

	for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS; i++) {
		if (((topology->cpus[i].phys_id >> 8) & 0xff) == clusters[1].affinity && ever_idle_cpu(i)) {
			cpu = (int)topology->cpus[i].cpu_id;
			break;
		}
	}
	if (ocp_regs == 0 || cpu < 0 || cpu_to_processor(cpu) == NULL) {
		return false;
	}
	void *prev = thread_bind(cpu_to_processor(cpu));
	(void)thread_block(NULL);
	enabled = ml_set_interrupts_enabled(FALSE);
	ocp_m3_regs(r);
	(void)ml_set_interrupts_enabled(enabled);
	(void)thread_bind(prev);
	if (prev != NULL) {
		(void)thread_block(NULL);
	}
	if (r->m3 && !ocp_regs_said) {
		ocp_regs_said = true;
		say("cpufreq_gov: ocp: on cpu %d (MIDR %#llx): OCPTHROTTCTL %#llx, GCUCTL %#llx, OCPINTCTL %#llx (IRP %llu)\n", cpu,
		    r->midr, r->thrott, r->gcu, r->intctl, (r->intctl >> OCP_IRP_SHIFT) & OCP_IRP_MASK);
	} else if (!r->m3 && !ocp_regs_said) {
		ocp_regs_said = true;
		say("cpufreq_gov: ocp: cpu %d is no M3 (MIDR %#llx): its registers left alone\n", cpu, r->midr);
	}
	return r->m3;
}

/* before the M3s go to khz: the OCP controller told the level (exynos_ocp_irq_work()), when it changes */
static void
ocp_level(uint32_t khz)
{
	uint32_t irp = khz * 2 / OCP_MIN_KHZ;
	struct ocp_m3 r = { .write_irp = true };

	irp = irp >= 2 ? irp - 2 : 0;
	irp = MIN(irp, (uint32_t)OCP_IRP_MASK);
	if (!ocp_on || irp == ocp_irp) {
		return;
	}
	r.irp = irp;
	if (ocp_on_m3(&r)) {
		ocp_irp = irp;
	}
}

/* the PMIC's CPU OCP warning on (cpufreq_ocp=1): true when it reads back on */
static bool
ocp_pmic(void)
{
	uint8_t cpu = 0, gpu = 0, back = 0;
	int e1 = hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, OCP_PMIC_WARN1, &cpu);
	int e2 = hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, OCP_PMIC_WARN2, &gpu);
	int e3 = hakios_acpm_pmic_write(HAKIOS_ACPM_PMIC_PMIC, OCP_PMIC_WARN1, OCP_WARN_CPU);
	int e4 = hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, OCP_PMIC_WARN1, &back);
	bool on = e3 == 0 && e4 == 0 && (back & OCP_WARN_CPU) != 0;

	say("cpufreq_gov: ocp: the S2MPS18's OCP_WARN1 (CPU) %#x (%d), OCP_WARN2 (GPU) %#x (%d) as found; OCP_WARN1 = %#x (%d), "
	    "read back %#x (%d): %s\n", cpu, e1, gpu, e2, OCP_WARN_CPU, e3, back, e4,
	    on ? "the M3s' limits are Samsung's with OCP" : "not on: the M3s stay at 1794000 at most");
	return on;
}

/* the slowest level at or above khz (the fastest when none is) */
static uint32_t
level_at_least(const struct cluster *c, uint64_t khz)
{
	for (uint32_t l = c->n; l-- > 0;) {
		if (c->levels[l] >= khz) {
			return l;
		}
	}
	return 0;
}

/* the fastest level at or below khz (the slowest when none is) */
static uint32_t
level_at_most(const struct cluster *c, uint32_t khz)
{
	for (uint32_t l = 0; l < c->n; l++) {
		if (c->levels[l] <= khz) {
			return l;
		}
	}
	return c->n - 1;
}

/* the zone's temperature, to be trusted (a scion policy's fall-back to the safe rate: the TMU driver has stopped, or reads nonsense) */
static bool
temp_fresh(const struct cluster *c)
{
	return scion_temp_ok(hakios_exynos_tmu_zone_mc(c->tmu_zone), hakios_exynos_tmu_age_ms());
}

/* how many M3s were busy (BUSY_PCT and over) in the last window; at least one */
static uint32_t
big_busy(const struct cluster *c)
{
	uint32_t n = 0;

	for (uint32_t i = 0; i < SCION_BIG_CORES && i < c->online; i++) {
		n += c->core_load[i] >= BUSY_PCT ? 1 : 0;
	}
	return n == 0 ? 1 : n;
}

#include "hakios.p1274_lab.h"
#include "hakios.p12753.h"

/* Governor owns ramp state. Atomic caps are read by all existing
 * demand/boost paths, including the first request at governor startup. */
static struct p152_ramp p152_startup;
static uint32_t p152_start_row[2],p152_top_row[2],p152_start_cap[2];
static unsigned p152_start_rows,p152_start_done,p152_start_valid,p152_start_ready;
static uint32_t p1521_initial_cap[2];
static uint64_t p1521_start_at,p1521_first_release,p1521_last_release;
static unsigned p1521_ramp_pauses;
static uint64_t p152_start_ms(void){
    uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/NSEC_PER_MSEC;
}
static void p152_start_init(void){
    if(!p1463_repair_boot)return;
    unsigned target[2]={1053000u,1261000u};
    for(unsigned i=0;i<2;i++){
        struct cluster *c=&clusters[i];
        /* Select only exact table rows, never request an invented OPP.
         * Do not put the boot floor below the configured loader floor. */
        p152_start_row[i]=level_at_most(c,MAX(c->floor,MIN(target[i],c->ceiling)));
        p152_top_row[i]=level_at_most(c,c->ceiling);
        if(c->levels[p152_start_row[i]]<c->floor)p152_start_row[i]=level_at_least(c,c->floor);
        __atomic_store_n(&p1521_initial_cap[i],c->levels[p152_start_row[i]],__ATOMIC_RELAXED);
        __atomic_store_n(&p152_start_cap[i],c->levels[p152_start_row[i]],__ATOMIC_RELEASE);
    }
    p152_startup.start=p152_start_ms();
    if(!p152_startup.start)p152_startup.start=1;
    __atomic_store_n(&p1521_start_at,p152_startup.start,__ATOMIC_RELEASE);
    __atomic_store_n(&p152_start_valid,1,__ATOMIC_RELEASE);
    say("p1521-startup: at_ms=%llu lit=%u big=%u hold_ms=60000\n",
        (unsigned long long)p152_startup.start,p152_start_cap[0],p152_start_cap[1]);
}
static void p152_start_tick(void){
    if(!__atomic_load_n(&p152_start_valid,__ATOMIC_ACQUIRE) || p152_startup.done)return;
    unsigned ready=hakios_p152_ready() && temp_fresh(&clusters[0]) && temp_fresh(&clusters[1]);
    __atomic_store_n(&p152_start_ready,ready,__ATOMIC_RELAXED);
    unsigned n=MAX(p152_start_row[0]-p152_top_row[0],p152_start_row[1]-p152_top_row[1]);
    uint64_t now=p152_start_ms();
    if(!ready && p152_startup.last)__atomic_fetch_add(&p1521_ramp_pauses,1,__ATOMIC_RELAXED);
    unsigned old=p152_startup.rows;
    unsigned rows=p152_ramp_step(&p152_startup,now,ready,n);
    if(rows!=old || p152_startup.done){
        if(!__atomic_load_n(&p1521_first_release,__ATOMIC_RELAXED))__atomic_store_n(&p1521_first_release,now,__ATOMIC_RELAXED);
        __atomic_store_n(&p1521_last_release,now,__ATOMIC_RELEASE);
        say("p1521-startup: release at_ms=%llu rows=%u ready=%u done=%u\n",(unsigned long long)now,rows,ready,p152_startup.done);
    }
    for(unsigned i=0;i<2;i++){
        unsigned span=p152_start_row[i]-p152_top_row[i];
        unsigned khz=p152_startup.done?0:clusters[i].levels[p152_start_row[i]-MIN(rows,span)];
        __atomic_store_n(&p152_start_cap[i],khz,__ATOMIC_RELEASE);
    }
    __atomic_store_n(&p152_start_rows,rows,__ATOMIC_RELAXED);
    __atomic_store_n(&p152_start_done,p152_startup.done,__ATOMIC_RELEASE);
}
/* Governor sample only, no additional MMIO or scheduler trace changes.
 * First 15s of requested ON after a witnessed park; raw serial timestamp
 * aligns with TMU and existing Mali/Presenter logs. */
extern bool hakios_p148_guarded_off(void);
static void p1521_wake_cpu_trace(void){
    static bool was_off;
    static uint64_t at,last;
    if(!p1463_repair_boot)return;
    if(hakios_p148_guarded_off()){was_off=true;return;}
    if(hakios_display_requested_on()!=1)return;
    uint64_t now=p152_start_ms();
    if(was_off){was_off=false;at=now;last=0;}
    if(!at || now<at || now-at>=15000 || (last && now-last<1000))return;
    last=now;
    say("p1521-wake-cpu: at_ms=%llu elapsed_ms=%llu state=%u big_sum=%u lit_sum=%u big_khz=%u lit_khz=%u big_mhz=%u lit_mhz=%u big_mc=%d lit_mc=%d\n",
        (unsigned long long)now,(unsigned long long)(now-at),hakios_p152_state(),
        clusters[1].sum_now,clusters[0].sum_now,clusters[1].cur,clusters[0].cur,
        clusters[1].measured,clusters[0].measured,clusters[1].temp_mc,clusters[0].temp_mc);
}
static int p1521_startup_trace(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[300];snprintf(out,sizeof(out),"version=1 start_ms=%llu first_release_ms=%llu last_release_ms=%llu initial_little=%u initial_big=%u ramp_pauses=%u done=%u",
        (unsigned long long)__atomic_load_n(&p1521_start_at,__ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&p1521_first_release,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1521_last_release,__ATOMIC_ACQUIRE),
        __atomic_load_n(&p1521_initial_cap[0],__ATOMIC_RELAXED),__atomic_load_n(&p1521_initial_cap[1],__ATOMIC_RELAXED),
        __atomic_load_n(&p1521_ramp_pauses,__ATOMIC_RELAXED),__atomic_load_n(&p152_start_done,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1521_startup_trace,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1521_startup_trace,"A","Retained boot startup cap and ramp timestamps");
static int p152_startup_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[360];snprintf(out,sizeof(out),"version=1 enabled=%u ready=%u released_rows=%u done=%u little_cap=%u big_cap=%u hold_ms=60000 release_ms=500 cached_little_khz=%u cached_big_khz=%u measured_little_mhz=%u measured_big_mhz=%u",
        __atomic_load_n(&p152_start_valid,__ATOMIC_ACQUIRE),__atomic_load_n(&p152_start_ready,__ATOMIC_RELAXED),
        __atomic_load_n(&p152_start_rows,__ATOMIC_RELAXED),__atomic_load_n(&p152_start_done,__ATOMIC_ACQUIRE),
        __atomic_load_n(&p152_start_cap[0],__ATOMIC_ACQUIRE),__atomic_load_n(&p152_start_cap[1],__ATOMIC_ACQUIRE),
        __atomic_load_n(&clusters[0].cur,__ATOMIC_RELAXED),__atomic_load_n(&clusters[1].cur,__ATOMIC_RELAXED),
        __atomic_load_n(&clusters[0].measured,__ATOMIC_RELAXED),__atomic_load_n(&clusters[1].measured,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p152_startup_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p152_startup_stats,"A","Boot OPP hold and fresh-only release");
static uint32_t
ceiling_now(struct cluster *c)
{
	uint32_t max = c->ceiling;

	if (gov_policy != 1) {
		if (!temp_fresh(c)) {
			max = MIN(max, c->scion_safe);
		} else if (c == &clusters[1] && gov_policy == 3) {
			max = scion_limit(&scion_soc, big_cores);
		}
	} else if (c == &clusters[1]) {
		max = MIN(max, ocp_on ? ocp_big_limit(big_busy(c)) : big_online_limit(c->online));
		if (c->temp_mc == NOT_READ_MC) {
			max = MIN(max, NO_TEMP_BIG_MAX);
		}
	}
	if (c == &clusters[1] && ocp_on) {
		/* (the scion policies too: Samsung's limit for the M3s the scheduler has, and a throttle's level off) */
		max = MIN(max, ocp_big_limit(MIN(big_busy(c), big_cores)));
		if (ocp_clip != 0) {
			max = MIN(max, ocp_clip);
		}
	}
	if (c->thermal > 0) {
		max = MIN(max, c->levels[MIN(c->thermal, c->n - 1)]);
	}
	if (c == &clusters[1]) {
        if (__atomic_load_n(&p9_wake_guard,__ATOMIC_RELAXED)) {
            int display=hakios_display_requested_on();
            if (display == 0) {
                p9_previous_display=0;
                p9_wake_until=0;
            } else if (display == 1) {
                if (p9_previous_display == 0)
                    clock_interval_to_deadline(4000,NSEC_PER_MSEC,&p9_wake_until);
                p9_previous_display=1;
                if (p9_wake_until && mach_absolute_time() < p9_wake_until)
                    max=MIN(max,1469000u);
            }
        }
		uint32_t p8_cap = __atomic_load_n(&p8_big_cap_khz,__ATOMIC_RELAXED);
		if (p8_cap != 0) max = MIN(max,p8_cap); /* P8 explicit lower-only A/B */
	}
	max=p1273_cap_ceiling(c,max);
	max=p1274_ceiling(c,max);
	max=p12753_ceiling(c,max);
    uint32_t off_cap=__atomic_load_n(&p13_big_off_cap,__ATOMIC_ACQUIRE);
    if(c==&clusters[1] && off_cap && gov_policy==2 &&
       hakios_display_requested_on()==0 && hakios_p123_input_quiet(mach_absolute_time()) &&
       max>off_cap){
        max=off_cap;
        __atomic_fetch_add(&p13_big_cap_hits,1,__ATOMIC_RELAXED);
    }
    if(p1463_repair_boot){
        unsigned idx=c==&clusters[1],boot=__atomic_load_n(&p152_start_cap[idx],__ATOMIC_ACQUIRE);
        unsigned thermal=hakios_p152_cpu_cap(idx);
        if(boot)max=MIN(max,boot);
        if(thermal)max=MIN(max,thermal);
    }
    if(p1463_repair_boot)max=p1546_cpu_ceiling(max,c==&clusters[1],hakios_p1546_ready(),hakios_p1546_enabled());
    /* Apply from governor startup too: thermal-provider publication may
     * not yet be enabled during the observed early peak. */
    if(p1463_repair_boot && p1568_on && c==&clusters[1]){
        uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
        max=p1571_early_cap(max,1,1,ns/NSEC_PER_MSEC);
        max=p1587_poster_cap(max,1,1,ns/NSEC_PER_MSEC);
    }
    if(p1463_repair_boot && p1568_on){
        unsigned p92_lvl=__atomic_load_n(&p1592_pub_lvl,__ATOMIC_RELAXED);
        uint32_t p92_cap=c==&clusters[1]?p1592_therm_big_cap_khz(p92_lvl):p1592_therm_lit_cap_khz(p92_lvl);
        if(p92_cap)max=MIN(max,p92_cap);
        if(p1603_on){
            bool p06_act=__atomic_load_n(&p1606_bus_active,__ATOMIC_ACQUIRE)!=0u;
            uint32_t p06_fng=__atomic_load_n(&fingers,__ATOMIC_ACQUIRE);
            bool p06_th=touch_held(mach_absolute_time());
            bool p06_wk=__atomic_load_n(&p1606_bus_wake_req,__ATOMIC_ACQUIRE)!=0u;
            uint32_t p06_cap=(c==&clusters[1])
                ?p1606_active_big_cap_khz(p06_act,p92_lvl,p06_fng,p06_th,p06_wk)
                :p1606_active_lit_cap_khz(p06_act,p92_lvl,p06_fng,p06_th,p06_wk,p1533_busy());
            if(p06_cap && max>p06_cap)max=p06_cap;
        }
        if(p1593_on && gov_policy==2){
            uint64_t now93=mach_absolute_time(), up94_ns=0;
            absolutetime_to_nanoseconds(now93,&up94_ns);
            bool fg93_ok=p1566_on && p1567_raw_good[0]==4 && p1566_good[0]>0 &&
                p1567_raw_good[1]==4 && p1566_good[1]>0;
            int32_t soc93=hakios_thermal_max_mc();
            bool intr93=interactive(now93);
            uint32_t fng93=__atomic_load_n(&fingers,__ATOMIC_ACQUIRE);
            uint32_t bg93_cap=p1596_on
                ?(c==&clusters[1]
                    ?p1595_bg_storm_big_cap_khz(true,p1592_park.parked,intr93,fng93)
                    :p1596_bg_storm_lit_cap_khz(true,p1592_park.parked,intr93,fng93,
                        clusters[0].load,up94_ns/NSEC_PER_MSEC,soc93))
                :(p1595_on
                ?(c==&clusters[1]
                    ?p1595_bg_storm_big_cap_khz(true,p1592_park.parked,intr93,fng93)
                    :p1595_bg_storm_lit_cap_khz(true,p1592_park.parked,intr93,fng93,
                        clusters[0].load,up94_ns/NSEC_PER_MSEC,soc93))
                :(p1594_on
                ?(c==&clusters[1]
                    ?p1594_bg_storm_big_cap_khz(true,p1592_park.parked,intr93,fng93,p1594_fg_st.high_fg_streak)
                    :p1594_bg_storm_lit_cap_khz(true,p1592_park.parked,intr93,fng93,p1594_fg_st.high_fg_streak,
                        clusters[0].load,up94_ns/NSEC_PER_MSEC,soc93))
                :(c==&clusters[1]
                    ?p1593_bg_storm_big_cap_khz(true,p1592_park.parked,intr93,fng93,fg93_ok,
                        p1566_fg[0],p1566_fg[1],soc93)
                    :p1593_bg_storm_lit_cap_khz(true,p1592_park.parked,intr93,fng93,fg93_ok,
                        p1566_fg[0],p1566_fg[1],clusters[0].load,soc93))));
            if(bg93_cap && max>bg93_cap){
                max=bg93_cap;
                __atomic_fetch_add(&p1593_bg_storm_clamps,1u,__ATOMIC_RELAXED);
                if(c==&clusters[0] && p1594_on)
                    __atomic_fetch_add(&p1594_storm_lit_clamps,1u,__ATOMIC_RELAXED);
            }
        }
    }
	if(c==&clusters[0] && p1279_profile){
        uint32_t requested=c->levels[level_at_most(c,max)];
        max=p14_attainable(requested,1);
        hakios_p12714_ceiling(requested,max,c->cur);
    }
	return c->levels[level_at_most(c, max)];
}

/* scion: a finger holds the touch floor: an event just now, or one down and not silent for too long */
static bool
touch_held(uint64_t now)
{
	uint64_t last = __atomic_load_n(&touch_last, __ATOMIC_ACQUIRE);

	if (boost_on(last, p1277_boost_span(), now)) {
		return true;
	}
	return last != 0 && boost_span != 0 && __atomic_load_n(&fingers, __ATOMIC_ACQUIRE) != 0 && now - last <= hold_span;
}

/* scion: frames that are moving something. An idle screen presents ten a second all day (fb_tcoal's comment in the framebuffer). */
static bool
frames_moving(uint64_t now)
{
	return boost_on(__atomic_load_n(&frame_last, __ATOMIC_ACQUIRE), frame_span, now) &&
	       __atomic_load_n(&frame_gap, __ATOMIC_RELAXED) <= moving_span;
}

/* scion: a boost holds: the shorter window */
static bool
interactive(uint64_t now)
{
	return touch_held(now) || frames_moving(now);
}

/* this file's thread only: time spent in each state, for the stat line */
static void
dev_state_update(uint64_t now)
{
	uint64_t last = __atomic_load_n(&frame_last, __ATOMIC_ACQUIRE), touch = __atomic_load_n(&touch_last, __ATOMIC_ACQUIRE), ns;
	enum scion_state to;

	absolutetime_to_nanoseconds(now - MAX(last, touch), &ns);
	const uint32_t finger_count=__atomic_load_n(&fingers,__ATOMIC_ACQUIRE);
	const bool moving=frames_moving(now);
	const uint64_t quiet_ms=ns/NSEC_PER_MSEC; /* Scion uses last frame OR touch */
	uint64_t frame_ns=0;
	if(last && now>=last)absolutetime_to_nanoseconds(now-last,&frame_ns);
	const uint64_t frame_age_ms=last?frame_ns/NSEC_PER_MSEC:0;
	const enum scion_state was=dev_state;
	to = scion_state(finger_count, moving, quiet_ms, was);
	if (__atomic_load_n(&p610_mode,__ATOMIC_RELAXED)) {
		uint32_t phase=__atomic_load_n(&p6_phase,__ATOMIC_RELAXED);
		if (!p610_was_on || phase != p610_last_phase) {
			s9_p610_clear(&p610_stats);
			p610_frame_seen=last; /* do not count a pre-phase frame as a new event */
			p610_was_on=1;
			p610_last_phase=phase;
		}
		uint64_t gap_ns=0,step_ns=0;
		uint64_t fg=__atomic_load_n(&frame_gap,__ATOMIC_RELAXED);
		if (fg)absolutetime_to_nanoseconds(fg,&gap_ns);
		if (dev_since != 0 && now>=dev_since)
			absolutetime_to_nanoseconds(now-dev_since,&step_ns);
		struct s9_p610_event ev={0};
		ev.elapsed_ms=(uint32_t)(step_ns/NSEC_PER_MSEC);
		ev.gap_ms=(uint32_t)(gap_ns/NSEC_PER_MSEC);
		ev.age_ms=(uint32_t)(frame_age_ms>(uint64_t)~0u?(uint64_t)~0u:frame_age_ms);
		ev.quiet_ms=(uint32_t)(quiet_ms>(uint64_t)~0u?(uint64_t)~0u:quiet_ms);
		ev.frame_valid=last!=0;
		ev.new_frame=last!=0 && last!=p610_frame_seen;
		ev.moving=moving;
		ev.fingers=finger_count!=0;
		ev.from_anim=was==SCION_ANIMATING;
		ev.to_anim=to==SCION_ANIMATING;
		ev.to_static=to==SCION_STATIC;
		ev.transitioned=was!=to;
		s9_p610_add(&p610_stats,&ev);
		/* At most four transitions per 1s window; no new timer, no state writes. */
		if(ev.transitioned && p610_stats.transitions<=4) {
			uint64_t up_ns=0,touch_age_ns=0;
			absolutetime_to_nanoseconds(now,&up_ns);
			if(touch && now>=touch)absolutetime_to_nanoseconds(now-touch,&touch_age_ns);
			say("p610-trans: up=%llums phase=%u from=%u to=%u frame_valid=%u frame_age_ms=%u quiet_ms=%u touch_age_ms=%llu gap_ms=%u moving=%u fingers=%u frame_tick=%llu touch_tick=%llu applied=0\n",
			    up_ns/NSEC_PER_MSEC,phase,(unsigned)was,(unsigned)to,ev.frame_valid,
			    ev.age_ms,ev.quiet_ms,touch?touch_age_ns/NSEC_PER_MSEC:0,
			    ev.gap_ms,ev.moving,ev.fingers,
			    (unsigned long long)last,(unsigned long long)touch);
		}
		if (last)p610_frame_seen=last;
	} else if (p610_was_on) {
		s9_p610_clear(&p610_stats);
		p610_was_on=0;
		p610_frame_seen=0;
	}
	if (dev_since != 0) {
		absolutetime_to_nanoseconds(now - dev_since, &ns);
		dev_ms[dev_state] += ns / NSEC_PER_MSEC;
	}
	dev_since = now;
	dev_state = to;
}

/* Optional 200ms only during proven guarded OFF, never with the
 * staged floor/ABOX owner active. Keep existing boost and policy timing. */
extern bool hakios_p148_guarded_off(void);
static uint32_t p148_gov_window;
static uint64_t p148_gov_dark_choices;
/* the window now, in mach_absolute_time units */
static uint64_t
window_span(uint64_t now)
{
	uint64_t span;

    unsigned ms=window_ms;
    if(gov_policy!=1 && interactive(now))ms=BOOST_WINDOW_MS;
    else if(__atomic_load_n(&p148_gov_window,__ATOMIC_ACQUIRE) &&
        hakios_p148_guarded_off() && !p1277_auto_blocks() && !hakios_p127_mode()){
        ms=200;
        __atomic_fetch_add(&p148_gov_dark_choices,1,__ATOMIC_RELAXED);
    }
    nanoseconds_to_absolutetime((uint64_t)ms*NSEC_PER_MSEC,&span);
	return span;
}

static bool
p124_rate_present(struct cluster *c,uint32_t khz)
{
    for(unsigned i=0;i<c->n;i++)if(c->levels[i]==khz)return true;
    return false;
}
static unsigned
p124_cpu_refusal(bool arm,unsigned mode,uint64_t now)
{
    unsigned why=0;
    int32_t big=hakios_exynos_tmu_zone_mc(0),lit=hakios_exynos_tmu_zone_mc(1),
        gpu=hakios_exynos_tmu_zone_mc(2);
    if(!p124_enabled || !gov_running || gov_policy!=2 || __atomic_load_n(&p12_cpu_mode,__ATOMIC_ACQUIRE) || clusters[0].online!=4 ||
        clusters[1].online!=4 || hakios_cpu_exit_mask || big_cores!=SCION_BIG_CORES)why|=1;
    if(hakios_display_requested_on()!=1)why|=2;
    if(!s9_p1241_temp_ok(mode,arm,hakios_exynos_tmu_age_ms(),big,lit,gpu))why|=4;
    if(!arm && mode<=2 && !s9_p1241_rise_ok(big,lit,gpu,
        __atomic_load_n(&p1241_initial_big,__ATOMIC_RELAXED),
        __atomic_load_n(&p1241_initial_lit,__ATOMIC_RELAXED),
        __atomic_load_n(&p1241_initial_gpu,__ATOMIC_RELAXED)))why|=512;
    if(arm && !hakios_p123_input_quiet(now))why|=8;
    if(mode<=2){
        if(clusters[0].floor!=1053000 || !p124_rate_present(&clusters[0],s9_p124_floor_request(mode)) ||
            s9_p124_floor_request(mode)<clusters[0].dt_min ||
            !hakios_p124_ufs_safe() || (arm && hakios_p124_ufs_busy()))why|=16;
        if(!hakios_p123_input_quiet(now) || frames_moving(now))why|=32;
    }else if(mode<=4){
        if(!p124_rate_present(&clusters[0],1053000) ||
            !p124_rate_present(&clusters[1],1261000) ||
            !p124_rate_present(&clusters[1],1469000) ||
            !p124_rate_present(&clusters[1],1066000))why|=64;
    }else why|=128;
    return why;
}
static unsigned
p124_cpu_active(uint64_t now)
{
    uint64_t until=__atomic_load_n(&p124_cpu_until,__ATOMIC_ACQUIRE);
    if(!until)return 0;
    unsigned mode=__atomic_load_n(&p124_cpu_mode,__ATOMIC_RELAXED);
    unsigned why=now>=until?256:p124_cpu_refusal(false,mode,now);
    if(why){
        __atomic_store_n(&p124_cpu_reason,why,__ATOMIC_RELAXED);
        __atomic_store_n(&p124_cpu_until,0,__ATOMIC_RELEASE);
        return 0;
    }
    return mode;
}
static int
p124_cpu_mode_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    uint64_t now=mach_absolute_time();
    int v=(int)p124_cpu_active(now);
    int err=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(err || req->newptr==USER_ADDR_NULL)return err;
    if(v<0 || v>4)return EINVAL;
    P1277_ADMISSION(v!=0,true);
    if(!v){__atomic_store_n(&p124_cpu_until,0,__ATOMIC_RELEASE);return 0;}
    if(__atomic_load_n(&hakios_p1274_deadline,__ATOMIC_ACQUIRE))return EBUSY;
    if(p124_cpu_active(now))return EBUSY;
    unsigned why=p124_cpu_refusal(true,(unsigned)v,now);
    __atomic_store_n(&p124_cpu_reason,why,__ATOMIC_RELAXED);
    if(why){say("p124-cpu: refused mode=%d reason=%u\n",v,why);return EPERM;}
    uint64_t span=0;
    nanoseconds_to_absolutetime((v==1?90ull:30ull)*NSEC_PER_SEC,&span);
    __atomic_store_n(&p1241_initial_big,hakios_exynos_tmu_zone_mc(0),__ATOMIC_RELAXED);
    __atomic_store_n(&p1241_initial_lit,hakios_exynos_tmu_zone_mc(1),__ATOMIC_RELAXED);
    __atomic_store_n(&p1241_initial_gpu,hakios_exynos_tmu_zone_mc(2),__ATOMIC_RELAXED);
    __atomic_store_n(&p124_cpu_mode,(uint32_t)v,__ATOMIC_RELAXED);
    __atomic_store_n(&p124_cpu_until,now+span,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p124_cpu_mode,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p124_cpu_mode_sysctl,"I","P12.4 bounded lower-only CPU floor trial");
static int
p124_cpu_stats_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    char buf[512];
    unsigned mode=p124_cpu_active(mach_absolute_time());
    snprintf(buf,sizeof(buf),"version=1 active=%u reason=%u effective=%llu bypass=%llu "
        "little_floor=%u little_cur=%u big_cur=%u stock_lit_touch=%u stock_big_touch=%u stock_big_frame=%u ufs_safe=%u ufs_busy=%u guard_revision=2 floor_lease_s=90",
        mode,__atomic_load_n(&p124_cpu_reason,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p124_cpu_effective,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p124_cpu_bypass,__ATOMIC_RELAXED),
        clusters[0].floor,clusters[0].cur,clusters[1].cur,clusters[0].scion_touch,
        clusters[1].scion_touch,clusters[1].frame_khz,hakios_p124_ufs_safe()?1u:0u,hakios_p124_ufs_busy()?1u:0u);
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p124_cpu_stats,
    CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p124_cpu_stats_sysctl,"A","P12.4 CPU lease and stock governor evidence");

/* the floor the boosts on now give the cluster, a level, clamped by the ceiling now (0: no boost on) */
static uint32_t
boost_floor(struct cluster *c, uint64_t now)
{
	uint32_t khz = 0;

	if (gov_policy != 1) {
		unsigned trial=p124_cpu_active(now);
		bool limited=trial>=3 && c->load<70 && c->thermal==0 &&
		    now>=__atomic_load_n(&p12_late_until,__ATOMIC_ACQUIRE);
		if(trial>=3 && !limited)__atomic_fetch_add(&p124_cpu_bypass,1,__ATOMIC_RELAXED);
		if (c->burst && boost_on(__atomic_load_n(&finger_edge, __ATOMIC_ACQUIRE), p1277_burst_span(), now)) {
			uint32_t ceiling=ceiling_now(c);
			if(limited){
				uint32_t lower=s9_p124_boost_request(trial,ceiling,1,1,0);
				if(lower<ceiling)__atomic_fetch_add(&p124_cpu_effective,1,__ATOMIC_RELAXED);
				return c->levels[level_at_most(c,lower)];
			}
			return ceiling;
		}
		if (touch_held(now)) {
			khz = c == &clusters[1] && gov_policy == 4 && pace.floor != 0 ? pace.floor : p1277_touch_floor(c,c->scion_touch);
            if(p12781_profile && p1277_active_now() && gov_policy==2){
                uint32_t before=khz;
                bool held=__atomic_load_n(&fingers,__ATOMIC_ACQUIRE)!=0,moving=frames_moving(now),late=now<__atomic_load_n(&p12_late_until,__ATOMIC_ACQUIRE);
                unsigned sum=clusters[0].sum_now+clusters[1].sum_now,idx=c==&clusters[1]?1u:0u;
                unsigned reason=p12712_tail_reason(true,gov_policy,c->load,sum,held,moving,late);
                if(before>(idx?1261000u:1053000u)){
                    __atomic_fetch_add(&p12_tail_decisions[idx],1,__ATOMIC_RELAXED);
                    for(unsigned i=0;i<7;i++)if(reason&(1u<<i))__atomic_fetch_add(&p12_tail_reason[idx][i],1,__ATOMIC_RELAXED);
                }
                khz=p12781_tail_target(khz,idx!=0,true,gov_policy,c->load,sum,held,moving,late);
                if(khz<before)__atomic_fetch_add(&p12781_tail_hits,1,__ATOMIC_RELAXED);
                else if(before>(c==&clusters[1]?1261000u:1053000u))__atomic_fetch_add(&p12781_tail_bypass,1,__ATOMIC_RELAXED);
            }
		}
		if (frames_moving(now)) {
            uint32_t frame=c->frame_khz;
            if(c==&clusters[1] && gov_policy==2 && p1277_active_now() && __atomic_load_n(&p12_big_frame,__ATOMIC_ACQUIRE))frame=MIN(frame,1066000u);
			khz = MAX(khz, frame);
		}
		if(limited && khz){
			uint32_t lower=s9_p124_boost_request(trial,khz,c==&clusters[1],0,frames_moving(now));
			if(lower<khz)__atomic_fetch_add(&p124_cpu_effective,1,__ATOMIC_RELAXED);
			khz=lower;
		}
		return khz == 0 ? 0 : MIN(c->levels[level_at_least(c, khz)], ceiling_now(c));
	}

	if (boost_on(__atomic_load_n(&touch_last, __ATOMIC_ACQUIRE), p1277_boost_span(), now)) {
		khz = MAX(khz, p1277_touch_floor(c,c->touch_khz));
	}
	if (boost_on(__atomic_load_n(&frame_last, __ATOMIC_ACQUIRE), frame_span, now)) {
		khz = MAX(khz, c->frame_khz);
	}
	if (khz == 0) {
		return 0;
	}
	return MIN(c->levels[level_at_least(c, khz)], ceiling_now(c));
}

static void set_rate(struct cluster *c, uint32_t khz, uint32_t max);

/* a boost has raised the M3s: how long after the gesture's first event, the first time for that gesture */
static void
ramp_raise(uint64_t now)
{
	uint64_t began = __atomic_load_n(&ramp_began, __ATOMIC_ACQUIRE);

	if (began != 0 && now >= began && !ramp_raised) {
		ramp_raised = true;
		nums.raise_n++;
		nums.raise_sum += now - began;
		nums.raise_max = MAX(nums.raise_max, now - began);
	}
}

/* the clusters under their boost floor raised to it now (between windows; nothing measured) */
static void
boost(uint64_t now)
{
	uint32_t wake_cores = p1603_on ?
	    p1606_therm_big_core_cap(p1592_therm.level, SCION_BIG_CORES) : SCION_BIG_CORES;
	if (p1463_repair_boot && p1568_on && big_cores < wake_cores &&
	    (interactive(now) || __atomic_load_n(&fingers, __ATOMIC_ACQUIRE) != 0)) {
		p1592_idle_force_unpark(&p1592_park);
		cores_set(wake_cores, now);
		if (p1605_big_c2_busy())
			p1605_3b2_fast_tick(now);
		__atomic_store_n(&p1592_pub_unparks, p1592_park.unparks, __ATOMIC_RELAXED);
		__atomic_store_n(&p1592_pub_big_rec, big_cores, __ATOMIC_RELAXED);
	}
	for (int i = 0; i < 2; i++) {
		struct cluster *c = &clusters[i];
		uint32_t floor = boost_floor(c, now);

		c->boost_floor = floor;
		if (c->cur != 0 && c->online != 0 && floor > c->cur) {
			set_rate(c, floor, ceiling_now(c));
			c->low_windows = 0;
			c->rate = (struct scion_rate){ 0 };
			if (i == 1) {
				ramp_raise(mach_absolute_time());
			}
			__atomic_fetch_add(&boost_raises, 1, __ATOMIC_RELAXED);
		}
	}
}

/* a boost wanted that is not applied yet: the thread does not wait out its window then */
static bool
boost_due(uint64_t now)
{
	uint32_t wake_cores = p1603_on ?
	    p1606_therm_big_core_cap(p1592_therm.level, SCION_BIG_CORES) : SCION_BIG_CORES;
	if (p1463_repair_boot && p1568_on && big_cores < wake_cores &&
	    (interactive(now) || __atomic_load_n(&fingers, __ATOMIC_ACQUIRE) != 0)) {
		return true;
	}
	for (int i = 0; i < 2; i++) {
		struct cluster *c = &clusters[i];

		if (c->cur != 0 && c->online != 0 && boost_floor(c, now) > c->cur) {
			return true;
		}
	}
	return false;
}

/*
 * One DVFS request, as hakios_acpm_dvfs_set() sends it (domain, kHz, FREQ_REQ 0, 0), with the APM's answer kept: its four
 * words come back in place of the request's.
 */
static int
dvfs_request(uint32_t index, uint32_t khz, uint32_t answer[4])
{
	answer[0] = index;
	answer[1] = khz;
	answer[2] = 0;
	answer[3] = 0;
	return hakios_acpm_request(HAKIOS_ACPM_CH_DVFS, answer);
}

/* the rate the APM says (FREQ_GET); 0 is "not said": the rate asked for stands */
static void
read_back(struct cluster *c, uint32_t asked)
{
	uint32_t got = 0;
	int e;

	/* the APM has said it does not say (every run so far): no second request for each change */
	if (gov_policy != 1 && c->asked) {
		c->cur = asked;
		return;
	}
	e = hakios_acpm_dvfs_get(c->index, &got);
	if (e == 0 && got != 0) {
		c->cur = got;
		c->asked = false;
		return;
	}
	if (!c->asked) {
		say("cpufreq_gov: %s: the APM answers FREQ_GET with %u kHz (%d): the rate asked for, %u kHz, is taken as the "
		    "rate (and measured once a log line)\n", c->name, got, e, asked);
	}
	c->cur = asked;
	c->asked = true;
}

/* the time since the last call counted to the bucket of the rate it was spent at */
static void
residency(struct cluster *c, uint64_t now)
{
	uint32_t b = 0;

	while (b < RES_BUCKETS - 1 && c->cur >= c->res_khz[b]) {
		b++;
	}
	if (c->rate_since != 0 && now > c->rate_since) {
		c->res[b] += now - c->rate_since;
	}
	c->rate_since = now;
}

static void
set_rate(struct cluster *c, uint32_t khz, uint32_t max)
{
	uint32_t answer[4];
	uint64_t began, took, bounce;
	int e;

    /* Normal load downshifts must not cross a published UFS reference.
     * Thermal ceiling always wins: retire the optional pilot rather than
     * overriding thermal policy. */
    if(c==&clusters[0] && khz<1053000u && p13_ufs_block_floor()){
        if(max>=1053000u)khz=1053000u;
        else p13_ufs_revoke();
    }
	if (c == &clusters[1]) {
		ocp_level(khz);         /* (cpufreq_ocp=1 only: before the change, as exynos-ocp's PRECHANGE notifier) */
	}
	began = mach_absolute_time();
	bool p1603_lit455 = (c == &clusters[0]) && p1603_little_rate_admitted(
	    khz, p1603_on,
	    __atomic_load_n(&p1603_lit455_active, __ATOMIC_ACQUIRE) != 0,
	    p13_ufs_block_floor(), hakios_p124_ufs_busy(),
	    p1533_busy() || p1277_auto_blocks(),
	    __atomic_load_n(&p1603_lit455_fault, __ATOMIC_ACQUIRE) != 0);
	if(c==&clusters[0] && p1279_profile && khz<598000u && !p1603_lit455){
        khz=598000u;if(max<598000u)hakios_p12714_ceiling(max,598000u,c->cur);
    }
	/* Final awake-pilot check before any low request. Native reservations
	 * racing this boundary are counted, never made to wait for ACPM. */
    bool p33=c==&clusters[0] && khz<1053000u && p1533_busy();
    if(p33){
        __atomic_store_n(&p1533_transition,1,__ATOMIC_SEQ_CST);
        if(!p1533_floor(mach_absolute_time()) || __atomic_load_n(&p1533_ufs_refs,__ATOMIC_SEQ_CST)){
            if(max>=1053000u){khz=1053000u;p1603_lit455=false;}
            else __atomic_store_n(&p1533_cancel,1,__ATOMIC_RELEASE);
        }
    }
    bool p35_little=c==&clusters[0];
    if(p35_little)__atomic_add_fetch(&p1535_rate_epoch,1,__ATOMIC_SEQ_CST);
	e = p1603_lit455 ? hakios_p1603_lit455_set(khz, answer) : dvfs_request(c->index, khz, answer);
	if (p1603_lit455) {
		if (e != 0) {
			__atomic_store_n(&p1603_lit455_fault, 1u, __ATOMIC_RELEASE);
			__atomic_fetch_add(&p1603_lit455_errors, 1u, __ATOMIC_RELAXED);
			say("p1603-lit455: APM err=%d; latched fallback floor=598000kHz\n", e);
		} else {
			uint64_t n = __atomic_add_fetch(&p1603_lit455_entries, 1u, __ATOMIC_RELAXED);
			if (n == 1)
				say("p1603-lit455: active floor=455000kHz uv=593750uV fallback=598000kHz hyst=40/58\n");
		}
	}

	residency(c, began);
	nanoseconds_to_absolutetime((uint64_t)BOUNCE_MS * NSEC_PER_MSEC, &bounce);
	if (e == 0 && khz > c->cur && c->last_down != 0 && began - c->last_down <= bounce) {
		c->reversals++;
	} else if (e == 0 && khz < c->cur) {
		c->last_down = began;
	}
	if (e != 0) {
		if (c->errors++ < 5) {
			say("cpufreq_gov: %s: asked %u kHz: the APM did not answer (%d); the rate stays %u kHz\n", c->name, khz, e,
			    c->cur);
		}
		p1274_dvfs_record(c,began,khz,max,e);
        if(p1533_busy()){__atomic_store_n(&p1533_dvfs_error,1,__ATOMIC_RELEASE);__atomic_store_n(&p1533_cancel,1,__ATOMIC_RELEASE);}
        if(p33)__atomic_store_n(&p1533_transition,0,__ATOMIC_SEQ_CST);
        if(p35_little)__atomic_add_fetch(&p1535_rate_epoch,1,__ATOMIC_SEQ_CST);
		return;
	}
	if (c->changes < ANSWERS_LOGGED) {
		say("cpufreq_gov: %s: %u -> %u kHz asked; the APM answered %08x %08x %08x %08x\n", c->name, c->cur, khz,
		    answer[0], answer[1], answer[2], answer[3]);
	}
	c->changes++;
	read_back(c, khz);
    if(p1533_busy() && !c->asked && c->cur!=khz){
        __atomic_store_n(&p1533_dvfs_error,1,__ATOMIC_RELEASE);
        __atomic_store_n(&p1533_cancel,1,__ATOMIC_RELEASE);
    }
	if (!c->asked && c->cur > max) {
		uint32_t lower = level_at_most(c, khz);

		lower = lower + 1 < c->n ? lower + 1 : lower;
		say("cpufreq_gov: %s: asked %u kHz, the APM says %u, above %u: asking %u\n", c->name, khz, c->cur, max,
		    c->levels[lower]);
		if (dvfs_request(c->index, c->levels[lower], answer) == 0) {
			read_back(c, c->levels[lower]);
		}
	}
	p1274_dvfs_record(c,began,khz,max,0);
    if(c==&clusters[0]){uint64_t at=mach_absolute_time();p1540_rate_ack_observe(at,c->cur);p1534_rate_observe(at,c->cur);}
    if(p33)__atomic_store_n(&p1533_transition,0,__ATOMIC_SEQ_CST);
    if(p35_little)__atomic_add_fetch(&p1535_rate_epoch,1,__ATOMIC_SEQ_CST);
	took = mach_absolute_time() - began;
	nums.acpm_n++;
	nums.acpm_sum += took;
	nums.acpm_max = MAX(nums.acpm_max, took);
}

/*
 * The rate a core of the cluster really runs at, in MHz: this thread moved to the first of its cores the scheduler has
 * and sleep_cores= has not taken off (one that has been idle: a core not yet the kernel's has not), and a chain of 32
 * dependent additions run SPIN_LOOPS
 * times with interrupts off -- one addition a cycle on both the A55 and the M3, the loop's own subtraction and branch
 * beside them -- timed with mach_absolute_time. 0 when there is no such core. Back on any core afterwards.
 */
static bool ever_idle_cpu(unsigned int i);

static uint32_t
measure_mhz(const struct cluster *c)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint64_t loops = SPIN_LOOPS, x = 0, began, took, ns;
	boolean_t enabled;
	int cpu = -1;

	for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS; i++) {
		/*
		 * A core sleep_cores= has taken off (GenericARMPE.cpp) must not be measured: this thread would bind to it
		 * and never be run again, so the governor itself would stop. With every core of the cluster off there is
		 * nothing to measure, and 0 says so (the caller keeps the rate it has).
		 */
		if (i < 32 && (hakios_cpu_exit_mask & (1u << i)) != 0) {
			continue;
		}
		if (((topology->cpus[i].phys_id >> 8) & 0xff) == c->affinity && ever_idle_cpu(i)) {
			cpu = (int)topology->cpus[i].cpu_id;
			break;
		}
	}
	if (cpu < 0 || cpu_to_processor(cpu) == NULL) {
		return 0;
	}
	void *prev = thread_bind(cpu_to_processor(cpu));
	(void)thread_block(NULL);             /* over to it now */
	enabled = ml_set_interrupts_enabled(FALSE);
	began = mach_absolute_time();
	__asm__ volatile (
                "1:\n"
                ".rept 32\n"
                "add %0, %0, #1\n"
                ".endr\n"
                "subs %1, %1, #1\n"
                "b.ne 1b\n"
                : "+r" (x), "+r" (loops) : : "cc");
	took = mach_absolute_time() - began;
	(void)ml_set_interrupts_enabled(enabled);
	(void)thread_bind(prev);
	if (prev != NULL) {
		(void)thread_block(NULL);
	}
	absolutetime_to_nanoseconds(took, &ns);
	return ns != 0 && x == 32ull * SPIN_LOOPS ? (uint32_t)(32ull * SPIN_LOOPS * 1000 / ns) : 0;
}

/* the cluster's busiest core's load over the window, and how many of its cores run */
static void
measure(uint64_t span)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
    unsigned exit71=0,unread71=0,neveridle71=0,counted71=0;

	clusters[0].load = clusters[1].load = 0;
    p1566_fg[0]=p1566_fg[1]=p1566_good[0]=p1566_good[1]=0;
    p1567_raw_good[0]=p1567_raw_good[1]=0;
    if(p1566_on)for(unsigned j=0;j<8;j++){__atomic_store_n(&p1566_rows[j],0u,__ATOMIC_RELAXED);__atomic_store_n(&p1567_reason[j],12u,__ATOMIC_RELAXED);}
	clusters[0].online = clusters[1].online = 0;
	clusters[0].sum_now = clusters[1].sum_now = 0;
	memset(clusters[1].core_load, 0, sizeof(clusters[1].core_load));
	for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS; i++) {
		uint32_t aff = (topology->cpus[i].phys_id >> 8) & 0xff;
		uint64_t idle = 0, busy;
		struct cluster *c;

		/*
		 * A core sleep_cores= is taking off (GenericARMPE.cpp) stops its recount where it was: counting it as busy
		 * would read 100% all the time it is off, and the cluster would be asked for its top rate with no core
		 * running. Keep its last idle count, so the window it comes back in does not look busy either.
		 */
		if (i < 32 && (hakios_cpu_exit_mask & (1u << i)) != 0) {
            if(i<8)exit71|=1u<<i;
            p1566_prev_valid[i]=false;p1568_begin[i]=p1568_end[i]=0;
            if(p1566_on)p1567_note_reason(i,13u);
			if (ml_cpu_idle_time((int)i, &idle)) {
				idle_before[i] = idle;
			}
			continue;
		}
        uint64_t begin68=p1568_on?mach_absolute_time():0,oldidle68=idle_before[i];
		if (!ml_cpu_idle_time((int)i, &idle)) {
            if(i<8)unread71|=1u<<i;
            p1566_prev_valid[i]=false;p1568_begin[i]=p1568_end[i]=0;
            if(p1566_on)p1567_note_reason(i,14u);
			continue;
		}
        bool idle_ok=idle>=idle_before[i] && idle-idle_before[i]<=span;
		busy = span > idle - idle_before[i] ? span - (idle - idle_before[i]) : 0;
		idle_before[i] = idle;
		if (idle != 0) {
			ever_idle[i] = true;
		}
		c = aff == clusters[1].affinity ? &clusters[1] : (aff == clusters[0].affinity ? &clusters[0] : NULL);
		if (c == NULL || !ever_idle[i]) {
            if(i<8)neveridle71|=1u<<i;
            p1566_prev_valid[i]=false;p1568_begin[i]=p1568_end[i]=0;
            if(p1566_on)p1567_note_reason(i,15u);
			continue;
		}
		c->online++;
        if(i<8)counted71|=1u<<i;
        if(p1566_on){
            unsigned ci=c==&clusters[1]?1u:0u,fg=0,total=(unsigned)(100*busy/span);
            uint64_t low=0,epoch=0;
            unsigned reason=topology->cpus[i].cpu_id==i?hakios_p1567_account_read(i,&low,&epoch):7u;
            bool ok=reason==0;
            uint64_t span68=span,busy68=busy,skew68=0;
            if(p1568_on){
                uint64_t end68=mach_absolute_time();
                unsigned sr=p1568_window(p1568_begin[i],p1568_end[i],begin68,end68,oldidle68,idle,&busy68,&span68,&skew68);
                __atomic_fetch_add(&p1568_span_reason[sr],1u,__ATOMIC_RELAXED);
                if(!sr && !idle_ok)__atomic_fetch_add(&p1568_span_recovered,1u,__ATOMIC_RELAXED);
                idle_ok=sr==0;
                p1568_begin[i]=begin68;p1568_end[i]=end68;
                total=idle_ok?MAX(total,p1568_upper_pct(busy68,span68)):100u;
            }
            if(ok){
                if(!idle_ok)reason=8;
                else if(!p1566_prev_valid[i])reason=9;
                else if(epoch!=p1567_prev_epoch[i])reason=10;
                else if(p1568_on?!p1568_fg(busy68,span68,skew68,p1566_prev_low[i],low,&fg):!p1566_fg_pct(span,busy,p1566_prev_low[i],low,&fg))reason=11;
            }
            bool valid=reason==0;
            p1566_prev_valid[i]=ok && (p1568_on || idle_ok);
            p1566_prev_low[i]=low;p1567_prev_epoch[i]=epoch;
            if(idle_ok && topology->cpus[i].cpu_id==i)p1567_raw_good[ci]++;
            if(valid)p1566_good[ci]++;
            /* Invalid low-priority measurement cannot reduce this CPU's
             * foreground contribution. Full busy is a conservative bound. */
            p1566_fg[ci]=MAX(p1566_fg[ci],valid?fg:total);
            if(i<8){__atomic_store_n(&p1566_rows[i],(valid?0x10000u:0u)|(total<<8)|(valid?fg:total),__ATOMIC_RELAXED);p1567_note_reason(i,reason);}
        }
		c->load = MAX(c->load, (uint32_t)(100 * busy / span));
		c->sum_now += (uint32_t)(100 * busy / span);
		if (c == &clusters[1]) {
			uint32_t load = (uint32_t)(100 * busy / span), at = MIN(c->online - 1, SCION_BIG_CORES - 1);

			for (; at > 0 && c->core_load[at - 1] < load; at--) {
				c->core_load[at] = c->core_load[at - 1];
			}
			c->core_load[at] = load;
		}
	}
    if(p1568_on){
        unsigned masks=exit71|(unread71<<8)|(neveridle71<<16)|(counted71<<24);
        if(masks!=p1571_core_masks_prev){
            static unsigned reports71;
            p1571_core_masks_prev=masks;
            if(reports71<24u){
                reports71++;
                say("p1571-core-account: at=%llu exit=%02x unread=%02x no_idle_or_affinity=%02x counted=%02x scope=governor_count_not_physical_online\n",
                    (unsigned long long)mach_absolute_time(),exit71,unread71,neveridle71,counted71);
            }
        }
    }
}

/*
 * This many M3s for the scheduler. To fewer: the rate is raised only afterwards. To more: the rate first, down to what that many
 * may run at, and no core comes back while the APM has not taken it. The last M3s of the topology are the ones parked.
 */
static void
cores_set(uint32_t cores, uint64_t now)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	struct cluster *b = &clusters[1];
	uint32_t mask = ~0u, m3 = 0;

	if (cores == big_cores) {
		return;
	}
	if (cores > big_cores) {
		uint32_t restore_limit=scion_limit(&scion_soc,cores);
		if(__atomic_load_n(&p1274_state,__ATOMIC_ACQUIRE))
			restore_limit=MIN(restore_limit,ceiling_now(b));
		if(b->cur>restore_limit){
			set_rate(b,restore_limit,restore_limit);
			if(b->cur>restore_limit)return;
		}
	}
	for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CPUS; i++) {
		if (((topology->cpus[i].phys_id >> 8) & 0xff) == b->affinity && ++m3 > cores) {
			mask &= ~(1u << topology->cpus[i].cpu_id);
		}
	}
	sched_perfcontrol_update_recommended_cores(mask);
	p1274_requested(cores,mask);
	if (cores < big_cores) {
		few_since = now;
	} else {
		few_time += now - few_since;
	}
	big_cores = cores;
}

/* scion's window for a cluster: the M3s' count, then the rate, under the ceiling that count allows */
static void
decide_scion(struct cluster *c, uint64_t now, uint32_t window)
{
	uint32_t max, target;

	if (c == &clusters[1]) {
		int32_t mc = hakios_exynos_tmu_zone_now_mc(c->tmu_zone);

		dev_state_update(now);
		uint32_t stock_cores=gov_policy != 3 || !temp_fresh(c) || !scion_temp_ok(mc, 0) || c->thermal != 0 ? SCION_BIG_CORES :
		    scion_cores(&park, &scion_soc, big_cores, c->core_load, clusters[0].load, c->cur, mc, window);
		if (p1463_repair_boot && p1568_on && gov_policy == 2) {
		    uint64_t p92_last = MAX(__atomic_load_n(p1593_on ? &p1593_active_last : &frame_last, __ATOMIC_ACQUIRE),
		        __atomic_load_n(&touch_last, __ATOMIC_ACQUIRE));
		    uint64_t p92_qns = 0;
		    if (p92_last && now >= p92_last) absolutetime_to_nanoseconds(now - p92_last, &p92_qns);
		    else if (!p92_last) absolutetime_to_nanoseconds(now, &p92_qns);
		    bool p92_ok = __atomic_load_n(&p152_start_done, __ATOMIC_ACQUIRE) != 0 &&
		        !p124_cpu_active(now) && !hakios_p127_mode() && !p1533_busy() && !p1277_auto_blocks();
		    bool p93_fg_ok = p1566_on && p1567_raw_good[0] == 4 && p1566_good[0] > 0 &&
		        p1567_raw_good[1] == 4 && p1566_good[1] > 0;
		    uint32_t eff_fg_lit = p1566_fg[0], eff_fg_big = p1566_fg[1];
		    bool eff_fg_ok = p1594_on
		        ? p1594_fg_update(&p1594_fg_st, p93_fg_ok, p1566_fg[0], p1566_fg[1], &eff_fg_lit, &eff_fg_big)
		        : p93_fg_ok;
		    uint64_t p95_locks = 0;
		    stock_cores = p1595_on
		        ? p1595_idle_big_cores(&p1592_park, &p1594_fg_st, eff_fg_ok, eff_fg_lit, eff_fg_big,
		            p92_ok, p92_qns / NSEC_PER_MSEC, __atomic_load_n(&fingers, __ATOMIC_ACQUIRE),
		            interactive(now), c->boost_floor, clusters[0].load, c->sum_now, stock_cores, &p95_locks)
		        : (p1594_on
		        ? p1594_idle_big_cores(&p1592_park, &p1594_fg_st, eff_fg_ok, eff_fg_lit, eff_fg_big,
		            p92_ok, p92_qns / NSEC_PER_MSEC, __atomic_load_n(&fingers, __ATOMIC_ACQUIRE),
		            interactive(now), c->boost_floor, clusters[0].load, c->sum_now, stock_cores)
		        : (p1593_on
		            ? p1593_idle_big_cores(&p1592_park, p92_ok, p92_qns / NSEC_PER_MSEC,
		                __atomic_load_n(&fingers, __ATOMIC_ACQUIRE), interactive(now), c->boost_floor,
		                p93_fg_ok, p1566_fg[0], p1566_fg[1], clusters[0].load, c->sum_now, stock_cores)
		            : p1592_idle_big_cores(&p1592_park, p92_ok, p92_qns / NSEC_PER_MSEC,
		                __atomic_load_n(&fingers, __ATOMIC_ACQUIRE), interactive(now), c->boost_floor,
		                clusters[0].load, c->sum_now, stock_cores)));
		    if (p95_locks) __atomic_fetch_add(&p1595_storm_park_locks, p95_locks, __ATOMIC_RELAXED);
		    if (p1593_on && p1592_park.parked && p93_fg_ok &&
		        (clusters[0].load >= 55u || c->sum_now >= 40u) &&
		        p1566_fg[0] <= (uint32_t)P1593_FG_IDLE_MAX_LOAD &&
		        p1566_fg[1] <= (uint32_t)P1593_FG_IDLE_MAX_LOAD) {
		        __atomic_fetch_add(&p1593_bg_storm_clamps, 1u, __ATOMIC_RELAXED);
		    }
		    if (p1603_on) {
		        uint32_t therm_cap = p1606_therm_big_core_cap(p1592_therm.level, SCION_BIG_CORES);
		        if (stock_cores > therm_cap)
		            stock_cores = therm_cap;
		    }
		    __atomic_store_n(&p1592_pub_parks, p1592_park.parks, __ATOMIC_RELAXED);
		    __atomic_store_n(&p1592_pub_unparks, p1592_park.unparks, __ATOMIC_RELAXED);
		}
		cores_set(p1274_cores(stock_cores,now), now);
		__atomic_store_n(&p1592_pub_big_rec, big_cores, __ATOMIC_RELAXED);
		if (gov_policy == 4) {
			uint32_t late = __atomic_exchange_n(&frames_late, 0, __ATOMIC_RELAXED);
			uint32_t on_time = __atomic_exchange_n(&frames_on_time, 0, __ATOMIC_RELAXED);

			if (touch_held(now)) {
				(void)scion_pace(&pace, c->levels, c->n, late, on_time, scion_soc.big_frame, scion_soc.big_touch, window);
			} else {
				pace = (struct scion_pace){ 0 };
			}
		}
	}
	max = ceiling_now(c);
	/* P12 only alters the BIG target after >=30 consecutive on-time
	 * ~60Hz presents with no input, fresh sensible TMU, screen requested ON
	 * and no recent late frame. The actual frame deadline and touch boosts
	 * always retain the stock 60%% target; any missed frame auto-aborts. */
	uint32_t rated_load = c->load;
	if (c == &clusters[1] && gov_policy == 2 &&
	    __atomic_load_n(&p12_cpu_mode, __ATOMIC_RELAXED)) {
		if (__atomic_load_n(&fingers, __ATOMIC_ACQUIRE) != 0 || touch_held(now)) {
			__atomic_fetch_add(&p12_touch_bypass, 1, __ATOMIC_RELAXED);
		} else if (now < __atomic_load_n(&p12_late_until, __ATOMIC_ACQUIRE)) {
			__atomic_fetch_add(&p12_late_bypass, 1, __ATOMIC_RELAXED);
		} else if (!s9_p12_cpu_eligible(
		    __atomic_load_n(&p12_cpu_mode, __ATOMIC_RELAXED), gov_policy,
		    __atomic_load_n(&p12_frame_streak, __ATOMIC_ACQUIRE),
		    __atomic_load_n(&fingers, __ATOMIC_ACQUIRE), false, false,
		    hakios_display_requested_on(), temp_fresh(c),
		    hakios_exynos_tmu_zone_now_mc(c->tmu_zone))) {
			__atomic_fetch_add(&p12_static_bypass, 1, __ATOMIC_RELAXED);
		} else {
			__atomic_fetch_add(&p12_eligible_windows, 1, __ATOMIC_RELAXED);
			rated_load = s9_p12_cpu_rated_load(c->load, true);
			if (rated_load < c->load)
				__atomic_fetch_add(&p12_scaled_windows, 1, __ATOMIC_RELAXED);
		}
	}
	uint32_t floor=c->floor;
    if(c==&clusters[0]){uint32_t p33=p1533_floor(now);if(p33)floor=p33;}
	unsigned trial=p124_cpu_active(now);
	if(c==&clusters[0] && trial>=1 && trial<=2){
		if(!hakios_p124_ufs_busy()){
		    floor=s9_p124_floor_request(trial);
		    __atomic_fetch_add(&p124_cpu_effective,1,__ATOMIC_RELAXED);
		}else __atomic_fetch_add(&p124_cpu_bypass,1,__ATOMIC_RELAXED);
	}
	unsigned p127=hakios_p127_mode();
	if(c==&clusters[0] && P127_FLOOR(p127)){
	    if(p127_floor_safe(p127)){floor=p127_floor_khz(p127);hakios_p127_metric(3,0,1);}
	    else hakios_p127_metric(3,1,1);
	}
	if(c==&clusters[0]){
	    bool p1603_busy=trial!=0 || p127!=0 || p1533_busy() || p1277_auto_blocks();
	    floor=p1592_little_idle_floor(floor,p1463_repair_boot && p1568_on && gov_policy==2,
	        __atomic_load_n(&p152_start_done,__ATOMIC_ACQUIRE)!=0,hakios_p124_ufs_safe(),
	        p13_ufs_block_floor(),p1603_busy);
	    uint32_t p1603_fl=p1603_little_idle_floor_khz(floor,p1603_on,gov_policy==2,
	        __atomic_load_n(&p152_start_done,__ATOMIC_ACQUIRE)!=0,hakios_p152_ready()!=0,
	        hakios_p124_ufs_safe(),p13_ufs_block_floor(),hakios_p124_ufs_busy(),
	        hakios_p123_input_quiet(now),p1592_park.parked,
	        __atomic_load_n(&fingers,__ATOMIC_ACQUIRE),interactive(now),
	        c->boost_floor,c->load,c->cur<=P1603_LIT_DEEP_IDLE_KHZ,p1603_busy,
	        __atomic_load_n(&p1603_lit455_fault,__ATOMIC_ACQUIRE)!=0);
	    __atomic_store_n(&p1603_lit455_active,p1603_fl==P1603_LIT_DEEP_IDLE_KHZ?1u:0u,__ATOMIC_RELEASE);
	    floor=p1603_fl;
	    __atomic_store_n(&p1592_pub_lit_floor,floor,__ATOMIC_RELAXED);
	}
	if(c==&clusters[1] && p1594_on){
	    floor=p1594_big_idle_floor_khz(floor,gov_policy==2,p1592_park.parked,
	        interactive(now),__atomic_load_n(&fingers,__ATOMIC_ACQUIRE));
	    __atomic_store_n(&p1594_pub_big_floor,floor,__ATOMIC_RELAXED);
	}
    /* P1566 changes only the rate input, not the safety/load/parking state.
     * Unknown CPU accounting, any real interactive floor or floor experiment
     * and storage activity retain the existing rate policy. */
    bool applied69=false;
    uint32_t baseline70=rated_load;
    if(p1566_on){
        unsigned ci=c==&clusters[1]?1u:0u;
        bool valid=c->online==4 && p1566_good[ci]==c->online;
        bool bounded=c->online==4 && p1567_raw_good[ci]==4 && p1566_good[ci]>0;
        if(bounded && !valid)__atomic_fetch_add(&p1567_bounds[ci],1u,__ATOMIC_RELAXED);
        // Same ordered short-circuit gates as P1568; classify first refusal.
        unsigned why69=0;
        if(!bounded || gov_policy!=2)why69=1;
        else if(c->thermal!=0 || !temp_fresh(c) || !scion_temp_ok(hakios_exynos_tmu_zone_now_mc(c->tmu_zone),0))why69=2;
        else if(hakios_display_requested_on()!=1 || interactive(now) || c->boost_floor || __atomic_load_n(&fingers,__ATOMIC_ACQUIRE) ||
                now<__atomic_load_n(&p12_late_until,__ATOMIC_ACQUIRE))why69=3;
        else if(!(!trial && !p127 && !p1533_busy() && !p1277_auto_blocks()))why69=4;
        else if(!(hakios_p124_ufs_safe() && !hakios_p124_ufs_busy()))why69=5;
        bool allow=!why69;
        unsigned cap=c->levels[level_at_most(c,ci?1066000u:1053000u)];
        if(allow && p1566_fg[ci]<=20u){if(p1566_streak[ci]<3u)p1566_streak[ci]++;}
        else p1566_streak[ci]=0;
        if(!why69 && p1566_fg[ci]>20u)why69=6;
        else if(!why69 && p1566_streak[ci]<3u)why69=7;
        allow=allow && p1566_streak[ci]>=3u;
        unsigned bg=p1566_rated(c->load,p1566_fg[ci],c->cur,cap,allow);
        if(p1568_on && why69==4){
            unsigned g=trial?0u:p127?1u:p1533_busy()?2u:3u;
            __atomic_fetch_add(&p1571_gate4[ci][g],1u,__ATOMIC_RELAXED);
        }
        if(p1568_on && valid && allow && c->cur>0){
            unsigned lower=c->levels[level_at_most(c,c->cur-1u)];
            unsigned candidate=p1571_bg_target(c->load,p1566_fg[ci],c->cur,lower,MAX(floor,c->boost_floor),true);
            if(candidate<bg)bg=candidate;
        }
        if(valid)__atomic_fetch_add(&p1566_valid[ci],1,__ATOMIC_RELAXED);
        else __atomic_fetch_add(&p1566_invalid[ci],1,__ATOMIC_RELAXED);
        bool applied=bg<rated_load;
        if(p1568_on)__atomic_fetch_add(&p1569_rate_reason[ci][why69?why69:(applied?0:8)],1u,__ATOMIC_RELAXED);
        if(applied){applied69=true;rated_load=bg;__atomic_fetch_add(&p1566_applied[ci],1,__ATOMIC_RELAXED);}
        else __atomic_fetch_add(&p1566_bypass[ci],1,__ATOMIC_RELAXED);
        __atomic_store_n(&p1566_last[ci],(valid?1u<<25:0)|(allow?1u<<24:0)|(c->load<<16)|((bounded?p1566_fg[ci]:c->load)<<8)|rated_load,__ATOMIC_RELAXED);
    }
    /* One-window counterfactual only: preserve the real governor state,
     * same effective floor/ceiling and prior P12 rating. */
    uint32_t raw70=0;struct scion_rate copy70={0};
    if(p1568_on && applied69){copy70=c->rate;raw70=scion_rate(&copy70,c->levels,c->n,c->cur,baseline70,MAX(floor,c->boost_floor),max,window);}
	/* The ordinary load governor is never capped by the trial. */
	target = scion_rate(&c->rate, c->levels, c->n, c->cur, rated_load,
	    MAX(floor, c->boost_floor), max, window);
    if(p1568_on && applied69){
        unsigned ci70=c==&clusters[1]?1u:0u;
        __atomic_fetch_add(&p1569_rate_target[ci70][target<c->cur?0:target>c->cur?2:1],1u,__ATOMIC_RELAXED);
        __atomic_fetch_add(&p1570_rate_compare[ci70][target<raw70?0u:target>raw70?2u:1u],1u,__ATOMIC_RELAXED);
        if(target==raw70 && (copy70.low_ms!=c->rate.low_ms || copy70.peak!=c->rate.peak))
            __atomic_fetch_add(&p1570_rate_compare[ci70][3],1u,__ATOMIC_RELAXED);
    }
	if (target != c->cur) {
		set_rate(c, target, max);
	}
}

static void
decide(struct cluster *c, uint64_t now, uint32_t window)
{
	uint32_t max = ceiling_now(c), want, target;

	c->load_sum += c->load;
	c->windows++;
	c->stat_windows++;
	c->sum_sum += c->sum_now;
	if (c->load >= SATURATED && c->cur < max) {
		c->sat++;
	}
	c->boost_floor = boost_floor(c, now);
    if(p1566_on && (gov_policy!=2 || c->online!=4 || !c->cur))p1566_streak[c==&clusters[1]?1:0]=0;
	if (c->online == 0 || c->cur == 0) {
		return;
	}
	if (gov_policy != 1) {
		decide_scion(c, now, window);
		return;
	}
	if (c == &clusters[1]) {
		cores_set(SCION_BIG_CORES, now);
	}
	want = c->levels[level_at_least(c, (uint64_t)c->cur * c->load / target_load)];
	if (c->load >= SATURATED && c->touch_khz != 0) {
		/* no time left over to say how much more it needs: the touch-boost rate at once, then the load's again */
		want = MAX(want, c->levels[level_at_least(c, c->touch_khz)]);
	}
	target = MAX(want, c->floor);
	target = MAX(target, c->boost_floor);
	target = MIN(target, max);
	if (target < c->cur && c->cur <= max) {
		if (++c->low_windows < down_windows) {
			return;
		}
	}
	c->low_windows = 0;
	if (target != c->cur) {
		set_rate(c, target, max);
	}
}

/* once a second with cpufreq_ocp=1: a hardware throttle since the last look takes a level off the M3s' ceiling */
static void
ocp_poll(void)
{
	struct cluster *b = &clusters[1];
	struct ocp_m3 r = { .take_hit = true };

	if (!ocp_on || p1605_big_c2_busy() || !ocp_on_m3(&r)) {
		return;
	}
	if (r.hit) {
		uint32_t from = level_at_most(b, MIN(b->cur, ceiling_now(b)));

		ocp_hits++;
		ocp_clip = b->levels[MIN(from + 1, b->lowest)];
		say("cpufreq_gov: ocp: the M3s throttled for current (%u so far): their ceiling %u kHz for a second at least\n",
		    ocp_hits, ocp_clip);
	} else if (ocp_clip != 0) {
		ocp_clip = 0;
		say("cpufreq_gov: ocp: no throttle for a second: the M3s' ceiling back to %u kHz\n", ceiling_now(b));
	}
}

/* the zone's temperature, from the TMU driver itself; the first time also what its sysctl says, for the log */
static int32_t
read_temp(struct cluster *c)
{
	static bool compared[2];
	int32_t mc = hakios_exynos_tmu_zone_mc(c->tmu_zone);

	if (!compared[c->tmu_zone] && mc != NOT_READ_MC) {
		int value = NOT_READ_MC;
		size_t size = sizeof(value);
		int e = kernel_sysctlbyname(c->zone, &value, &size, NULL, 0);

		compared[c->tmu_zone] = true;
		say("cpufreq_gov: %s: the TMU driver reads %d mC; its sysctl %s says %d (error %d)\n", c->name, mc, c->zone, value,
		    e);
	}
	return mc;
}

/* once a second: each zone's temperature moves its cluster's thermal ceiling by a level at most */
static void
cool(struct cluster *c)
{
	uint32_t before = c->thermal;

	c->temp_mc = read_temp(c);
	if (c->temp_mc == NOT_READ_MC) {
		/* Missing data is not evidence of cooling. Rev15.2 keeps the last cap. */
		if(!p1463_repair_boot)c->thermal = 0;
	} else if (c->temp_mc >= HOT_CUT_MC) {
		c->thermal = c->lowest;
	} else if (c->temp_mc >= c->control_mc) {
		/* one level under where it runs now (or under the last thermal ceiling) */
		uint32_t from = c->thermal ? c->thermal : level_at_most(c, MIN(c->cur, ceiling_now(c)));

		c->thermal = MIN(from + 1, c->lowest);
	} else if (c->thermal > 0 && c->temp_mc < c->control_mc - HYSTERESIS_MC) {
		c->thermal = c->thermal > 1 && c->levels[c->thermal - 1] < c->ceiling ? c->thermal - 1 : 0;
	}
	if (c->thermal != before) {
		c->cooled++;
		say("cpufreq_gov: %s at %d.%d C: its ceiling %s %u kHz\n", c->name, c->temp_mc / 1000,
		    (c->temp_mc < 0 ? -c->temp_mc : c->temp_mc) % 1000 / 100, c->thermal ? "now" : "back to",
		    c->thermal ? c->levels[c->thermal] : c->ceiling);
	}
}

static void
temp_text(char *out, size_t size, int32_t mc)
{
	if (mc == NOT_READ_MC) {
		snprintf(out, size, "-");
	} else {
		snprintf(out, size, "%d.%d", mc / 1000, (mc < 0 ? -mc : mc) % 1000 / 100);
	}
}

/* a gesture's progress: its floor reached, its ceiling reached, or a second gone (this file's thread, after any change) */
static void
ramp_check(uint64_t now)
{
	struct cluster *b = &clusters[1];
	uint64_t began = __atomic_load_n(&ramp_began, __ATOMIC_ACQUIRE), second;

	if (began == 0 || now < began) {
		return;
	}
	nanoseconds_to_absolutetime(NSEC_PER_SEC, &second);
	if (b->cur >= ceiling_now(b)) {
		nums.top_n++;
		nums.top_sum += now - began;
		nums.top_max = MAX(nums.top_max, now - began);
	} else if (now - began > second) {
		nums.top_missed++;
	} else {
		return;
	}
	(void)__atomic_compare_exchange_n(&ramp_began, &began, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
	ramp_raised = false;
}

static uint64_t
to_us(uint64_t span)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(span, &ns);
	return ns / NSEC_PER_USEC;
}

/* the numbers to compare the policies by, since the line before (see the head); a line only after a second with any */
static void
stat_line(uint64_t seconds, uint64_t now, bool active)
{
	struct cluster *l = &clusters[0], *b = &clusters[1];
	uint64_t fingered, since;
	bool any = active || nums.acpm_n != 0;

	if (!gov_stat || !any) {
		return;
	}
	residency(l, now);
	residency(b, now);
	fingered = __atomic_exchange_n(&finger_time, 0, __ATOMIC_RELAXED);
	since = __atomic_load_n(&finger_since, __ATOMIC_ACQUIRE);
	if (since != 0 && __atomic_compare_exchange_n(&finger_since, &since, now, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		fingered += now - since;
	}
	say("cpufreq_gov: state ms static %llu touched %llu animating %llu\n", dev_ms[SCION_STATIC], dev_ms[SCION_TOUCHED],
	    dev_ms[SCION_ANIMATING]);
	dev_ms[SCION_STATIC] = dev_ms[SCION_TOUCHED] = dev_ms[SCION_ANIMATING] = 0;
	say("cpufreq_gov: stat %llu s: policy %u | big ms %llu %llu %llu %llu %llu, lit ms %llu %llu | sat big %u lit %u of %u | rev big "
	    "%u lit %u | sum big %llu%% lit %llu%% | raise %u avg %llu us max %llu | top %u avg %llu ms max %llu, %u missed | acpm %u "
	    "avg %llu us max %llu | fingers %llu ms | few %llu ms | cooled %u\n", seconds, gov_policy, to_us(b->res[0]) / 1000,
	    to_us(b->res[1]) / 1000, to_us(b->res[2]) / 1000, to_us(b->res[3]) / 1000, to_us(b->res[4]) / 1000, to_us(l->res[0]) / 1000,
	    to_us(l->res[1] + l->res[2] + l->res[3] + l->res[4]) / 1000,
	    b->sat, l->sat, b->stat_windows, b->reversals, l->reversals, b->stat_windows ? b->sum_sum / b->stat_windows : 0,
	    l->stat_windows ? l->sum_sum / l->stat_windows : 0, nums.raise_n, nums.raise_n ? to_us(nums.raise_sum) / nums.raise_n : 0,
	    to_us(nums.raise_max), nums.top_n, nums.top_n ? to_us(nums.top_sum) / nums.top_n / 1000 : 0, to_us(nums.top_max) / 1000,
	    nums.top_missed, nums.acpm_n, nums.acpm_n ? to_us(nums.acpm_sum) / nums.acpm_n : 0, to_us(nums.acpm_max),
	    to_us(fingered) / 1000, to_us(few_time + (big_cores < SCION_BIG_CORES ? now - few_since : 0)) / 1000, b->cooled + l->cooled);
	few_time = 0;
	few_since = now;
	for (int i = 0; i < 2; i++) {
		struct cluster *c = &clusters[i];

		for (int r = 0; r < RES_BUCKETS; r++) {
			c->res[r] = 0;
		}
		c->sat = c->stat_windows = c->reversals = c->cooled = 0;
		c->sum_sum = 0;
	}
	nums = (typeof(nums)){ 0 };
}

/* P1588 observes the existing 40ms governor; no extra timer or worker. */
extern unsigned hakios_p1588_phase(void);
extern void hakios_p1588_set_phase(unsigned);
extern void hakios_p1588_set_event(unsigned);
extern void hakios_p1588_dump_pc(unsigned,uint64_t,uint64_t,int (*)(const char *,...));
extern void hakios_p1588_dump_sys(unsigned,unsigned,unsigned,int (*)(const char *,...));
extern void hakios_p1589_dump_edges(unsigned,uint64_t,uint64_t,int (*)(const char *,...));
static void p1588_tick(uint64_t now){
    if(!p1463_repair_boot || !p1568_on)return;
    uint64_t ns=0;absolutetime_to_nanoseconds(now,&ns);uint64_t ms=ns/NSEC_PER_MSEC;
    unsigned phase=ms>=8000u && ms<50000u?1u:ms>=290000u && ms<450000u?2u:0u;
    static unsigned prev,boot_cursor,events,burst_stage,baseline_cursor;
    static uint64_t next_pc_ms,next_dump_ms,burst_ms,quiet_ms,last_event_ms,event_until,burst_ticks;
    static unsigned event_cursor[4],boot_full_cursor;
    static bool armed=true;
    static const unsigned boot_targets[]={0,1,2,3,4,12,13,14,15};
    static const unsigned late_targets[]={4,3,5,6,7,8,9,10,11,2,1};
    if(phase!=prev){
        hakios_p1588_set_phase(phase);
        say("p1588-phase: at=%llu phase=%u previous=%u scope=existing_governor_windows\n",(unsigned long long)now,phase,prev);
        prev=phase;
    }
    if(event_until && ms>=event_until){hakios_p1588_set_event(0);event_until=0;burst_stage=0;}
    /* Only existing cached temperatures. No new TMU/ACPM access. Do not
     * emit additional profiling rows near the existing hard-stop limits. */
    if(clusters[1].temp_mc>=68000 || clusters[0].temp_mc>=66000)return;
    if(phase==1 && ms>=16000u && ms>=next_pc_ms){
        next_pc_ms=ms+5000u;
        hakios_p1588_dump_pc(1,now,2ull*26000000ull,say);
    }
    if(ms>=50000u && ms<285000u && ms>=next_dump_ms){
        if(boot_cursor<sizeof(boot_targets)/sizeof(*boot_targets)){
            next_dump_ms=ms+1000u;
            hakios_p1588_dump_sys(1,boot_targets[boot_cursor++],1,say);
        }else if(boot_full_cursor<sizeof(boot_targets)/sizeof(*boot_targets)){
            next_dump_ms=ms+1500u;
            hakios_p1588_dump_sys(1,boot_targets[boot_full_cursor++],0,say);
        }
    }
    if(phase==2){
        unsigned load=clusters[0].sum_now+clusters[1].sum_now;
        if(baseline_cursor<2 && ms>=320000u+1000u*baseline_cursor && load<100u){
            hakios_p1588_dump_sys(2,baseline_cursor++==0?4:3,1,say);
        }
        if(load<100u){
            if(!quiet_ms)quiet_ms=ms;
            if(ms-quiet_ms>=500u)armed=true;
        }else quiet_ms=0;
        if(load>=200u && armed && events<(ms<390000u?3u:4u) && (!last_event_ms || ms-last_event_ms>=3000u) && !burst_stage && !event_until){
            events++;burst_ms=ms;last_event_ms=ms;burst_stage=1;armed=false;
            hakios_p1588_set_event(events);event_until=ms+1000u;burst_ticks=now;
            say("p1588-burst: at=%llu event=%u load=%u scope=governor_busy_crossing_not_activation\n",(unsigned long long)now,events,load);
        }
        /* Rolling pre-event IRQ ring, then a sample early in the burst.
         * Print bounded direct evidence even if host later stops on heat. */
        if(burst_stage==1 && ms-burst_ms>=120u){
            hakios_p1588_dump_pc(2,now,15600000ull,say);
            hakios_p1589_dump_edges(events,burst_ticks,now,say);
            burst_stage=2;
        }else if(burst_stage==2 && ms-burst_ms>=240u){
            hakios_p1588_dump_sys(2u+events,4,1,say);burst_stage=3;
        }else if(burst_stage==3 && ms-burst_ms>=360u){
            hakios_p1588_dump_sys(2u+events,3,1,say);burst_stage=0;
        }
    }
    /* No event table reuse. Drain newest closed event first, one cohort per
     * second in an existing quiet interval; missed rows can be read later
     * if the device stays cool. Preserve the original temperature veto. */
    if(ms>=291000u && ms<470000u && !event_until && events && ms>=next_dump_ms &&
       (ms>=450000u || clusters[0].sum_now+clusters[1].sum_now<100u)){
        for(unsigned n=events;n>0;n--){
            unsigned *cursor=&event_cursor[n-1];
            if(*cursor>=sizeof(late_targets)/sizeof(*late_targets))continue;
            unsigned target=late_targets[(*cursor)++];
            next_dump_ms=ms+1000u;
            hakios_p1588_dump_sys(2u+n,target,target==3||target==4?0:1,say);
            break;
        }
    }
}
static void
summary(uint64_t seconds)
{
	struct cluster *l = &clusters[0], *b = &clusters[1];
	char tb[16], tl[16], ml[16], mb[16];
	uint32_t touches, frames, raises;
	uint64_t now;
	bool touched, framed;

	l->measured = measure_mhz(l);
    if(p1279_profile)hakios_p12714_measure(l->measured);
	bool skip_big=p1274_skip_big_measure() || p1605_big_c2_busy();
	b->measured = skip_big?0:measure_mhz(b);
	p1274_measure_sample(mach_absolute_time(),skip_big);
	p1273_measured_sample(mach_absolute_time());
	temp_text(tb, sizeof(tb), b->temp_mc);
	temp_text(tl, sizeof(tl), l->temp_mc);
	snprintf(ml, sizeof(ml), l->measured ? "%u" : "?", l->measured);
	snprintf(mb, sizeof(mb), b->measured ? "%u" : "?", b->measured);
	now = mach_absolute_time();
	touched = boost_on(__atomic_load_n(&touch_last, __ATOMIC_ACQUIRE), p1277_boost_span(), now);
	framed = boost_on(__atomic_load_n(&frame_last, __ATOMIC_ACQUIRE), frame_span, now);
	touches = __atomic_exchange_n(&touch_count, 0, __ATOMIC_RELAXED);
	frames = __atomic_exchange_n(&frame_count, 0, __ATOMIC_RELAXED);
	raises = __atomic_exchange_n(&boost_raises, 0, __ATOMIC_RELAXED);
	say("cpufreq_gov: %llu s: lit %u MHz%s load %u%% (avg %u%%, %u online, %u max, measured %s) | big %u MHz%s load %u%% "
	    "(avg %u%%, %u online, %u max, measured %s) | temp big %s lit %s C | %u changes | boost: %u touch, %u frames, %u "
	    "raised, %s\n", seconds, l->cur / 1000,
	    l->asked ? " asked" : "", l->load, l->windows ? l->load_sum / l->windows : 0, l->online, ceiling_now(l) / 1000, ml,
	    b->cur / 1000, b->asked ? " asked" : "", b->load, b->windows ? b->load_sum / b->windows : 0, b->online,
	    ceiling_now(b) / 1000, mb, tb, tl, l->changes + b->changes, touches, frames, raises,
	    touched && framed ? "touch and frames on" : touched ? "touch on" : framed ? "frames on" : "off");
    if(p1463_repair_boot && p1568_on){
        uint64_t ns87=0;absolutetime_to_nanoseconds(now,&ns87);
        uint64_t ms87=ns87/NSEC_PER_MSEC;
        if(ms87>=320000u && ms87<470000u)
            say("p1587-rate: uptime_ms=%llu cap=%u ceiling=%u cached=%u measured=%u load=%u online=%u little_ceiling=%u little_cached=%u little_measured=%u scope=existing_governor_summary\n",
                (unsigned long long)ms87,p1587_poster_cap(0,1,1,ms87),ceiling_now(b),b->cur,b->measured,b->load,b->online,ceiling_now(l),l->cur,l->measured);
    }
	l->load_sum = l->windows = b->load_sum = b->windows = 0;
	stat_line(seconds, now, touches != 0 || frames != 0 || raises != 0);
	if (__atomic_load_n(&p610_mode,__ATOMIC_RELAXED) && p610_stats.windows) {
		uint64_t up_ns=0;
		absolutetime_to_nanoseconds(now,&up_ns);
		const struct s9_p610_window *w=&p610_stats;
		say("p610-gov: up=%llums phase=%u windows=%llu span_ms=%llu sticky=%llu sticky_ms=%llu shadow_static=%llu moving=%llu anim=%llu static=%llu fingers=%llu transitions=%llu last_gap_ms=%u last_age_ms=%u last_quiet_ms=%u max_age_ms=%u invalid_frame=%llu applied=0\n",
		    up_ns/NSEC_PER_MSEC,__atomic_load_n(&p6_phase,__ATOMIC_RELAXED),
		    w->windows,w->elapsed_ms,w->sticky_windows,w->sticky_ms,
		    w->shadow_static_windows,w->moving_windows,w->real_anim,
		    w->real_static,w->finger_windows,w->transitions,
		    w->last_gap_ms,w->last_age_ms,w->last_quiet_ms,w->max_age_ms,w->invalid_frame_windows);
		say("p610-gap: up=%llums phase=%u frame_events=%llu gap_le50=%llu gap_51_150=%llu gap_151_300=%llu gap_gt300=%llu age_le100=%llu age_101_299=%llu age_ge300=%llu source=governor_frame_notifications_not_CA_damage\n",
		    up_ns/NSEC_PER_MSEC,__atomic_load_n(&p6_phase,__ATOMIC_RELAXED),
		    w->gap_le50+w->gap_51_150+w->gap_151_300+w->gap_gt300,
		    w->gap_le50,w->gap_51_150,w->gap_151_300,w->gap_gt300,
		    w->age_le100,w->age_101_299,w->age_ge300);
		s9_p610_clear(&p610_stats);
	}
}

/* BSD governor translation unit, sysctl/report context ONLY.
 * Do not include sys/proc.h from OSFMK cpu.c or the recount overlay.
 * Resolve a recorded PID only when the same task identity is still live. */
static bool hakios_p149_owner_name(uint32_t pid,uint64_t identity,char *out,unsigned size){
    if(!out || size<2 || !pid)return false;
    proc_t p=proc_find((int)pid);
    if(!p)return false;
    task_t t=proc_task(p);
    bool ok=t && hakios_p125_task_id(t)==identity;
    if(ok){
        const char *s=proc_best_name(p);
        unsigned i=0;
        if(s)for(;i+1<size && s[i];i++){
            unsigned char c=(unsigned char)s[i];
            out[i]=(c>32 && c<127 && c!=':' && c!=',' && c!='=')?(char)c:'_';
        }
        out[i]=0;
        ok=i!=0 && proc_task(p)==t && hakios_p125_task_id(t)==identity;
    }
    proc_rele(p);return ok;
}
extern uint64_t hakios_p150_ufs_generation(void);
extern void hakios_p150_ufs_report(uint64_t,uint64_t,void (*)(uint32_t,uint64_t));
extern bool hakios_p12713_ufs_untracked(void);
#include "hakios.p1277_idle.h"

/* Rev14.8: explicitly enable the existing staged Auto Idle owner only
 * inside a verified Guarded Shallow OFF interval. Do not grant the
 * legacy boot permission or any layer2 clock/PD writer. */
extern bool hakios_p148_guarded_off(void);
extern unsigned hakios_p1271463_thermal_stopped(void);
static uint32_t p148_auto_owned,p148_auto_starts,p148_auto_restores,p148_auto_timeout;
bool hakios_p148_auto_wake(void);
bool hakios_p148_auto_wake(void){
    if(!p1463_repair_boot)return true;
    lck_mtx_lock(&p1277_admission_lock);
    lck_mtx_lock(&p1277_auto_lock);
    if(!p148_auto_owned){
        lck_mtx_unlock(&p1277_auto_lock);lck_mtx_unlock(&p1277_admission_lock);return true;
    }
    __atomic_store_n(&p1277_auto_enabled,0,__ATOMIC_RELEASE);
    p1277_auto_quiet=0;
    uint64_t lease=__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE);
    if(lease)(void)hakios_p127_stop_owned(lease,12);
    lck_mtx_unlock(&p1277_auto_lock);
    lck_mtx_unlock(&p1277_admission_lock);
    /* The governor alone restores the qualified floor and validates the
     * matching stop lease, measured rate and ABOX resume. Do not sleep
     * holding either admission mutex, panel_lock or any DPU lock. */
    uint64_t deadline=mach_absolute_time()+p1274_ticks_ms(5000);
    do{
        lck_mtx_lock(&p1277_auto_lock);
        bool ready=!__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE) &&
            !hakios_p127_mode() && p1277_l2_restored() && hakios_p124_ufs_safe() &&
            p1277_auto_abox_resumed();
        if(ready){
            if(p148_auto_owned){p148_auto_owned=0;p148_auto_restores++;}
            lck_mtx_unlock(&p1277_auto_lock);
            say("p127148-auto: restored lease=0 owner=0 before panel wake\n");
            return true;
        }
        lck_mtx_unlock(&p1277_auto_lock);
        delay_for_interval(20,NSEC_PER_MSEC);
    }while(mach_absolute_time()<deadline);
    lck_mtx_lock(&p1277_auto_lock);
    p148_auto_timeout++;
    lck_mtx_unlock(&p1277_auto_lock);
    say("p127148-auto: rollback unverified; keep panel parked, recovery required\n");
    return false;
}
static int p148_auto_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(!p1463_repair_boot)return ENODEV;
    if(!v)return hakios_p148_auto_wake()?0:EIO;
    P1277_ADMISSION(true,false);
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=hakios_p148_guarded_off() && !hakios_p1271463_thermal_stopped() &&
        !p148_auto_owned && !p148_auto_timeout && !p1277_auto_fault &&
        p1530_work_state!=1 && p1530_work_state!=2 && !p1533_busy() &&
        !p1277_auto_blocks() && !p1279_auto_pending && !p1277_auto_permission &&
        p12754_optin() && p1273_gate_enabled() && hakios_p124_ufs_safe() &&
        p1277_l2_restored() && p1277_auto_legacy_idle() && !p1277_l2_request &&
        !p1277_l2_state && !p12_mfc_request && !p12_mfc_owned;
    if(ok){
        p148_auto_owned=1;p148_auto_starts++;
        p1529_var_budget=p1529_var_opt?2u:0u;
        p1530_var_attempt_budget=p1529_var_opt?24u:0u;
        p1530_var_last_hint=0;
        p1525_budget=p1525_cooldown?1u:0u;
        p1526_cool_retry_used=0;p1526_cool_deadline=0;
        p1527_cool_native=0;p1527_cool_io_gen=0;
        p149_retry_budget=p149_retry_opt?2u:0u;p149_retry_quiet=0;
        p152_cpu_budget=p152_cpu_opt==2?3u:p152_cpu_opt?2u:0u;p152_cpu_quiet=0;
        p150_fast_budget=p150_fast_opt?4u:0u;p150_fast_quiet=0;p150_fast_last=0;
        p1277_auto_quiet=0;
        __atomic_store_n(&p1277_auto_enabled,1,__ATOMIC_RELEASE);
        say("p127148-auto: guarded OFF owner granted; existing staged OPP/ABOX qualification\n");
    }
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:EPERM;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_auto,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p148_auto_ctl,"I","Explicit guarded OFF Auto Idle lease only; 0 restore");
static int p148_auto_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    char out[256];
    snprintf(out,sizeof(out),"version=1 owner=%u starts=%u restores=%u timeout=%u enabled=%u lease=%llu stage=%u fault=%u",
        p148_auto_owned,p148_auto_starts,p148_auto_restores,p148_auto_timeout,
        __atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE),p1277_auto_stage,p1277_auto_fault);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_auto_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p148_auto_stats,"A","Guarded OFF Auto Idle ownership and pre-wake restore");
/* Opt-in ordinary stage5 experiment, not a native I/O guard bypass.
 * var_sync announces a due flush, never waits for a restore or skips I/O.
 * Stop publication precedes the usual governor rollback. An existing
 * guard refusal, racing stop, lock conflict or exhausted budget is a no-op. */
static int p1529_var_coord(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    int v=(int)p1529_var_opt;lck_mtx_unlock(&p1277_auto_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(!p1463_repair_boot || hakios_display_requested_on()!=1)return EBUSY;
    P1277_ADMISSION(true,false);
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=hakios_display_requested_on()==1 && !p148_auto_owned && !p1277_auto_blocks() &&
        !p1277_auto_fault && p1277_auto_stage>=5 && !p1525_cooldown && !p1529_var_token;
    if(ok){p1529_var_opt=(unsigned)v;p1529_var_budget=0;p1530_var_attempt_budget=0;p1530_var_last_hint=0;}
    lck_mtx_unlock(&p1277_auto_lock);
    return ok?0:EBUSY;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1529_var_coord,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1529_var_coord,"I","Explicit bounded planned var_sync lease release; default off");
/* Do not use EAGAIN for application-level refusals: the pinned XNU
 * userland_sysctl path re-enters sysctl_root while error==EAGAIN. */
static int p1530_var_ready(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    uint64_t now=mach_absolute_time();
    int ready=p1529_var_opt && p1529_var_budget && p1530_var_attempt_budget &&
        p148_auto_owned && hakios_display_requested_on()==0 &&
        (!p1530_var_last_hint || (now>=p1530_var_last_hint &&
          now-p1530_var_last_hint>=p1274_ticks_ms(4000)));
    lck_mtx_unlock(&p1277_auto_lock);
    return SYSCTL_OUT(req,&ready,sizeof(ready));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1530_var_ready,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,p1530_var_ready,"I","Due-flush hint availability only; no ownership grant");
static int p1529_var_flush_hint(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e==EAGAIN?EBUSY:e;
    if(v!=1)return EINVAL;
    proc_t p=proc_find(proc_selfpid());
    if(!p)return EPERM;
    const char *name=proc_best_name(p);
    bool saver=name && !strcmp(name,"var_sync");
    proc_rele(p);
    if(!saver)return EPERM; /* root-only sysctl plus caller-name scope, not an entitlement */
    __atomic_fetch_add(&p1530_var_entries,1,__ATOMIC_RELAXED);
    if(!lck_mtx_try_lock(&p1277_auto_lock)){
        __atomic_fetch_add(&p1530_var_lock_busy,1,__ATOMIC_RELAXED);return EBUSY;
    }
    if(!p1529_var_opt || !p148_auto_owned || !p1529_var_budget || !p1530_var_attempt_budget){
        p1530_var_exhausted++;lck_mtx_unlock(&p1277_auto_lock);return ECANCELED;
    }
    uint64_t now=mach_absolute_time();
    if(p1530_var_last_hint && (now<p1530_var_last_hint || now-p1530_var_last_hint<p1274_ticks_ms(4000))){
        p1530_var_rate++;lck_mtx_unlock(&p1277_auto_lock);return EBUSY;
    }
    p1530_var_last_hint=now;p1530_var_attempt_budget--;
    p1529_var_hints++;
    uint64_t lease=__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE);
    bool ok=p1529_var_budget && !p1529_var_token && p148_auto_owned &&
        hakios_p148_guarded_off() && hakios_display_requested_on()==0 &&
        !hakios_p1271463_thermal_stopped() && !p1525_cooldown && !p1277_auto_fault &&
        p1277_auto_stage>=5 && p1277_auto_state==P77_ACTIVE && p1277_auto_was_active &&
        !p1277_l2_state && !p1277_l2_request && p1277_l2_restored() &&
        (lease&P127_MASK)==P127545_COMPOSITE && !p13_ufs_block_floor() &&
        !hakios_p124_ufs_busy() && !hakios_p12713_ufs_untracked() &&
        !p1277_auto_guard_reason(lease) && now<(lease&~(uint64_t)P127_MASK);
    if(ok){
        uint64_t seq=__atomic_load_n(&hakios_p1527_stop_seq,__ATOMIC_ACQUIRE);
        uint64_t before=__atomic_load_n(&hakios_p127543_stop_at,__ATOMIC_ACQUIRE);
        if(hakios_p12710_stop_owned(lease,13,0)){
            p1529_var_token=lease;p1529_var_seq=seq;p1529_var_at=before;
            p1529_var_budget--;p1529_var_stops++;
            say("p1529-var-stop: lease=%llu seq_before=%llu remaining=%u scope=planned_not_io_guard\n",(unsigned long long)lease,(unsigned long long)seq,p1529_var_budget);
        }else ok=false;
    }
    if(!ok)p1530_var_refused++;
    lck_mtx_unlock(&p1277_auto_lock);
    return ok?0:EBUSY;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1529_var_flush_hint,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,p1529_var_flush_hint,"I","Root var_sync due-flush hint; no wait or I/O permission");
static int p1529_var_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    char out[320];
    snprintf(out,sizeof(out),"version=1 enabled=%u budget=%u hints=%u stops=%u restores=%u pending=%llu entries=%u busy=%u refused=%u rate=%u exhausted=%u attempt_budget=%u",
        p1529_var_opt,p1529_var_budget,p1529_var_hints,p1529_var_stops,p1529_var_restores,(unsigned long long)p1529_var_token,
        __atomic_load_n(&p1530_var_entries,__ATOMIC_RELAXED),__atomic_load_n(&p1530_var_lock_busy,__ATOMIC_RELAXED),
        p1530_var_refused,p1530_var_rate,p1530_var_exhausted,p1530_var_attempt_budget);
    lck_mtx_unlock(&p1277_auto_lock);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1529_var_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1529_var_stats,"A","Planned flush stop and exact stock restore counters");
/* Fixed, explicitly requested userland workload. var_sync services one
 * ticket after its normal flush, never inside the sysctl or USB callback.
 * No argument, path, raw device, or arbitrary command supplied by host. */
static bool p1530_work_awake(void){
    return p1463_repair_boot && hakios_display_requested_on()==1 &&
        !p148_auto_owned && !p1277_auto_blocks() && !p1277_auto_fault &&
        !p1277_auto_permission && !p1279_auto_pending && !p1277_l2_request && !p1277_l2_state &&
        !p12_mfc_request && !p12_mfc_owned && p1277_l2_restored() && p1277_auto_legacy_idle() &&
        !hakios_p1271463_thermal_stopped() && hakios_p124_ufs_safe();
}
/* Queue admission reserves two degrees of thermal headroom. The existing
 * hard execution guard is unchanged. Reasons are exact at evaluation. */
static unsigned p1531_work_gate(bool headroom,unsigned *heat){
    *heat=0;
    if(p1533_busy() || !p1530_work_awake())return 2;
    int b=hakios_exynos_tmu_zone_mc(0),l=hakios_exynos_tmu_zone_mc(1),g=hakios_exynos_tmu_zone_mc(2),bat=hakios_battery_temperature();
    if(b<0 || l<0 || g<0 || bat<=0 || hakios_exynos_tmu_age_ms()>2000)return 3;
    *heat=p143_thermal_mask(b,l,g,bat);
    if(*heat || hakios_p152_state()>=3)return 4;
    if(headroom){
        *heat=p143_thermal_mask(b+2000,l+2000,g+2000,bat+2);
        if(*heat)return 6;
    }
    return 0;
}
static void p1531_work_cancel(unsigned reason,unsigned heat){
    p1531_work_reason=reason;p1531_work_heat=heat;p1531_work_terminal=mach_absolute_time();
    p1530_work_state=5;
}
static void p1531_work_check(void){
    if(p1530_work_state!=1)return;
    unsigned heat=0,reason=mach_absolute_time()>=p1530_work_until?1:p1531_work_gate(false,&heat);
    if(reason)p1531_work_cancel(reason,heat);
}
static int p1530_work_ticket(void){return (int)(p1530_work_gen*8u+p1530_work_cmd);}
static bool p1530_work_saver(void){
    proc_t p=proc_find(proc_selfpid());if(!p)return false;
    const char *name=proc_best_name(p);bool ok=name && !strcmp(name,"var_sync");proc_rele(p);return ok;
}
static int p1530_work_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e==EAGAIN?EBUSY:e;
    if(v<0 || v>5)return EINVAL;
    P1277_ADMISSION(true,false);
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=false;
    if(!v && p1530_work_state==1){p1531_work_cancel(7,0);ok=true;}
    else if(!v && p1530_work_state!=2){p1530_work_state=0;p1530_work_cmd=0;ok=true;}
    else if(v && p1530_work_state!=1 && p1530_work_state!=2 && !p1533_busy() && p1530_work_gen<64){
        if(v==5 && (p1536_used || __atomic_load_n(&p1533_phase,__ATOMIC_ACQUIRE)!=0)){lck_mtx_unlock(&p1277_auto_lock);return EPERM;}
        unsigned heat=0,reason=v==5?p1531_work_gate(false,&heat):p1531_work_gate(true,&heat);
        if(v==5)p1536_used=1;
        p1530_work_gen++;p1530_work_cmd=(unsigned)v;p1530_work_state=1;
        p1531_work_queued=mach_absolute_time();p1531_work_claimed=p1531_work_terminal=0;
        p1531_work_reason=p1531_work_heat=0;
        p1530_work_until=p1531_work_queued+p1274_ticks_ms(15000);
        /* A ticket with a terminal prelaunch refusal is an acknowledged
         * request, not a successful launch or a hardware permission. */
        if(reason)p1531_work_cancel(reason,heat);
        ok=true;
    }
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:EBUSY;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1530_work_ctl,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1530_work_ctl,"I","Fixed awake workload: 1/2 APFS, 3/4 scratch IRQ, 5 one-shot 949 scratch, 0 cancel queued");
static int p1530_work_pending(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    p1531_work_check();
    int v=p1530_work_state==1?p1530_work_ticket():0;
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1530_work_pending,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,p1530_work_pending,"I","Fixed pending ticket for var_sync; no launch on read");
static int p1530_work_ack(__unused struct sysctl_oid *o,__unused void *a,int done,struct sysctl_req *req){
    int v=0,e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e==EAGAIN?EBUSY:e;
    if(v<=0 || !p1530_work_saver())return EPERM;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=false;
    if(!done && p1530_work_state==1 && v==p1530_work_ticket()){
        p1531_work_check();
        if(p1530_work_state==1){p1531_work_claimed=mach_absolute_time();p1530_work_state=2;ok=true;}
    }else if(done && p1530_work_state==2 && v/2==p1530_work_ticket()){
        bool failed=(v&1)!=0;
        if(p1530_work_cmd==5){
            failed=failed || (p1536_stage!=4 && p1536_stage!=5) || p1533_busy();
            if(failed){p1536_stage=6;__atomic_store_n(&p1533_cancel,1,__ATOMIC_RELEASE);}
            else if(p1536_stage==4)p1536_qualified=1;
        }
        p1530_work_state=failed?4:3;p1531_work_terminal=mach_absolute_time();
        p1531_work_reason=failed?5u:0u;ok=true;
    }
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:ECANCELED;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1530_work_claim,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,p1530_work_ack,"I","var_sync exact ticket claim");
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1530_work_done,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,1,p1530_work_ack,"I","var_sync exact ticket exit result");
static int p1530_work_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    p1531_work_check();
    unsigned heat=0,gate=(p1530_work_state==1 || p1530_work_state==2)?8u:p1531_work_gate(true,&heat);
    char out[384];snprintf(out,sizeof(out),"version=1 ticket=%d cmd=%u state=%u ready=%u reason=%u heat=%u gate=%u gate_heat=%u queued=%llu claimed=%llu terminal=%llu",
        p1530_work_ticket(),p1530_work_cmd,p1530_work_state,(unsigned)(p1530_work_state!=1 && p1530_work_state!=2 && !p1533_busy() && p1530_work_gen<64 && !gate),
        p1531_work_reason,p1531_work_heat,gate,heat,(unsigned long long)p1531_work_queued,(unsigned long long)p1531_work_claimed,(unsigned long long)p1531_work_terminal);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1530_work_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1530_work_stats,"A","Fixed workload ticket and completion; state 0 idle 1 queued 2 claimed 3 pass 4 child fail 5 preclaim cancelled");
static int p1530_temperature(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int big=hakios_exynos_tmu_zone_mc(0),little=hakios_exynos_tmu_zone_mc(1),gpu=hakios_exynos_tmu_zone_mc(2),bat=hakios_battery_temperature();
    unsigned age=hakios_exynos_tmu_age_ms();
    int32_t readings[8];uint64_t at=0;
    unsigned sample_ok=hakios_p1279_tmu_snapshot(readings,&at);
    char out[240];snprintf(out,sizeof(out),"version=1 big=%d little=%d gpu=%d battery=%d age_ms=%u valid=%u state=%u sample=%llu",
        big,little,gpu,bat,age,(unsigned)(big>=0 && little>=0 && gpu>=0 && bat>0 && age<=2000 && sample_ok && at),hakios_p152_state(),(unsigned long long)at);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1530_temperature,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1530_temperature,"A","Current thermal comparison witnesses, millidegrees except battery");
static int p149_retry_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e;
    lck_mtx_lock(&p1277_auto_lock);v=(int)p149_retry_opt;lck_mtx_unlock(&p1277_auto_lock);
    e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(!p1463_repair_boot || hakios_display_requested_on()!=1)return EBUSY;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=!p148_auto_owned && !p1277_auto_blocks();
    if(ok)p149_retry_opt=(uint32_t)v;
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:EBUSY;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127149_retry,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p149_retry_ctl,"I","Opt-in bounded early CPU/UFS retry after complete restore and quiet; thermal guard unchanged");
/* Lock-free refusal only, called with ACPM ownership. Never take the
 * governor/auto mutex under acpm_lock. The closed DISP gate independently
 * prevents new Auto admission through p1277_l2_restored(). */
bool hakios_p152_disp_idle(void);
bool hakios_p152_disp_idle(void){
    return !__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE) && !hakios_p127_mode() &&
        !__atomic_load_n(&hakios_p12753_busy,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&hakios_p125_lease,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&hakios_p126_lease,__ATOMIC_ACQUIRE);
}
/* Admission mutex spans the bounded pulse, auto mutex does not.
 * Acquire before ACPM; release only after the exclusive gate is restored
 * or fenced. Prevent a new Auto owner between the two idle observations. */
bool hakios_p152_disp_claim(unsigned *reason);
void hakios_p152_disp_release(void);
bool hakios_p152_disp_claim(unsigned *reason){
    *reason=0; /* claim-phase mask is separate from pulse-phase mask */
    if(!p1463_repair_boot){*reason=1;return false;}
    if(!lck_mtx_try_lock(&p1277_admission_lock)){*reason=2;return false;}
    if(!lck_mtx_try_lock(&p1277_auto_lock)){*reason=4;lck_mtx_unlock(&p1277_admission_lock);return false;}
    if(p148_auto_owned || p1277_auto_blocks() || p1533_busy() || !hakios_p152_disp_idle())*reason|=8;
    if(p1277_l2_state || p1277_l2_request)*reason|=16;
    if(!p1277_auto_legacy_idle())*reason|=32;
    lck_mtx_unlock(&p1277_auto_lock);
    if(*reason)lck_mtx_unlock(&p1277_admission_lock);
    return !*reason;
}
void hakios_p152_disp_release(void){lck_mtx_unlock(&p1277_admission_lock);}
static int p152_cpu_retry_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e;lck_mtx_lock(&p1277_auto_lock);v=(int)p152_cpu_opt;lck_mtx_unlock(&p1277_auto_lock);
    e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1 && v!=2)return EINVAL;
    if(!p1463_repair_boot || hakios_display_requested_on()!=1)return EBUSY;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=!p148_auto_owned && !p1277_auto_blocks();
    if(ok)p152_cpu_opt=(unsigned)v;
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:EBUSY;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p152_cpu_retry,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p152_cpu_retry_ctl,"I","Stage5 CPU-only re-admission: 1=two, 2=three per OFF; same exact restore and 5s quiet");
static int p1525_cooldown_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p1525_cooldown,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v<0 || v>2)return EINVAL;
    if(!p1463_repair_boot || hakios_display_requested_on()!=1)return EBUSY;
    P1277_ADMISSION(true,false);
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=!p148_auto_owned && !p1277_auto_blocks() && !p1277_auto_fault &&
        hakios_display_requested_on()==1 && (!v || (p1277_auto_stage>=5 &&
        p1277_auto_table_ok && (v!=2 || p1277_auto_abox_ok)));
    if(ok){__atomic_store_n(&p1525_cooldown,(unsigned)v,__ATOMIC_RELEASE);p1525_budget=0;}
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:EPERM;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1525_cooldown,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1525_cooldown_ctl,"I","Awake-only qualified bounded warm cooldown 1 BASE+LITTLE598 2 BASE+ABOX");
static int p1525_cooldown_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    char out[400];snprintf(out,sizeof(out),"version=2 opt=%u budget=%u starts=%u restores=%u samples=%u mode=%u reason=%u stage=%u abox_qualified=%u retries=%u warm_starts=%u sub=%u guard_lease=%llu guard_at=%llu big_sum=%u lit_sum=%u",
        p1525_cooldown,p1525_budget,p1525_starts,p1525_restores,p1525_samples,p1525_last_mode,p1525_last_reason,p1277_auto_stage,p1277_auto_abox_ok,p1526_cool_retries,p1526_cool_warm,p1526_cool_sub,
        (unsigned long long)p1526_cool_guard_lease,(unsigned long long)p1526_cool_guard_at,(unsigned)(p1526_cool_guard_sums>>32),(unsigned)p1526_cool_guard_sums);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1525_cooldown_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1525_cooldown_stats,"A","Cooldown starts/restores and qualified OPP/ABOX consumer samples");
static int p1527_cooldown_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    char out[320];snprintf(out,sizeof(out),"version=1 fresh_stops=%u native_retries=%u gen_resets=%u token=%llu stop_before=%llu stop_at=%llu deadline=%llu before_seq=%llu stop_seq=%llu",
        p1527_cool_fresh_stops,p1527_cool_native_retries,p1527_cool_gen_resets,
        (unsigned long long)p1527_cool_last_token,(unsigned long long)p1527_cool_stop_before,
        (unsigned long long)p1527_cool_stop_at,(unsigned long long)p1526_cool_deadline,
        (unsigned long long)p1527_cool_seq_before,(unsigned long long)p1527_cool_seq);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1527_cooldown_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1527_cooldown_stats,"A","Fresh cooldown stop witnesses and bounded native retries");
static int p1523_ufs_quiet_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e;
    lck_mtx_lock(&p1277_auto_lock);v=(int)p1523_ufs_quiet_ms;lck_mtx_unlock(&p1277_auto_lock);
    e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=750 && v!=1000 && v!=1500)return EINVAL;
    if(!p1463_repair_boot || hakios_display_requested_on()!=1)return EBUSY;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=!p148_auto_owned && !p1277_auto_blocks() && hakios_display_requested_on()==1;
    if(ok){p1523_ufs_quiet_ms=(unsigned)v;p150_fast_quiet=0;}
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:EBUSY;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1523_ufs_quiet_ms,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1523_ufs_quiet_ctl,"I","Awake-only UFS retry quiet 750/1000/1500ms; full admission unchanged");
static int p150_fast_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e;
    lck_mtx_lock(&p1277_auto_lock);v=(int)p150_fast_opt;lck_mtx_unlock(&p1277_auto_lock);
    e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(!p1463_repair_boot || hakios_display_requested_on()!=1)return EBUSY;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=!p148_auto_owned && !p1277_auto_blocks();
    if(ok)p150_fast_opt=(uint32_t)v;
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:EBUSY;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p150_ufs_retry,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p150_fast_ctl,"I","Guarded post-restore UFS-only fast re-admission; no I/O bypass");
static int p148_window_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p148_gov_window,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(!p1463_repair_boot || hakios_display_requested_on()!=1)return EBUSY;
    __atomic_store_n(&p148_gov_window,(uint32_t)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_gov_window,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p148_window_ctl,"I","Opt-in guarded OFF 200ms governor window, not while Auto Idle active");
SYSCTL_QUAD(_kern_hakios,OID_AUTO,p127148_gov_choices,CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,&p148_gov_dark_choices,"200ms window selections, not CPU wakeups");

#include "hakios.p12713_ufs.h"
#include "hakios.p1533_floor.h"

/* A native reservation sets io_abort before waking boost_event. The
 * ordinary boost predicate does not cover it. Check after wait assertion
 * as well as on return, and only interrupt an ACTIVE pulse. */
static bool p1541_floor_urgent(void){
    return __atomic_load_n(&p1533_phase,__ATOMIC_ACQUIRE)==2 &&
        (__atomic_load_n(&p1533_io_abort,__ATOMIC_ACQUIRE) ||
         __atomic_load_n(&p1533_cancel,__ATOMIC_ACQUIRE));
}

static void
gov_thread(void *arg __unused, wait_result_t wr __unused)
{
	uint64_t then = mach_absolute_time(), start = then, last_second = then, last_log = then, second, log_every;

	nanoseconds_to_absolutetime(NSEC_PER_SEC, &second);
	log_every = second * log_seconds;
	p1277_psci_query_once(); /* optional read-only capability SMC, no suspend */
    p1566_on=hakios_p1566_requested()!=0;
    p1568_on=hakios_p1568_requested()!=0;
    p1593_on=p1463_repair_boot && p1568_on;
    p1594_on=p1593_on;
    p1595_on=p1594_on;
    p1596_on=p1595_on;
    p1603_on=p1596_on;
    p1603_psci_probe_once(p1568_on); /* Phase 3A: read-only PSCI capability probe, never suspends */
    if(p1594_on && !p1594_bus_wake_call)
        p1594_bus_wake_call=thread_call_allocate(p1594_bus_wake_worker,NULL);
    uint32_t p1566_bigmask=0;
    if(p1566_on){
        const ml_topology_info_t *top=ml_get_topology_info();
        for(unsigned i=0;i<top->num_cpus && i<MAX_CPUS;i++){
            unsigned id=top->cpus[i].cpu_id;
            if(id<32 && ((top->cpus[i].phys_id>>8)&0xff)==clusters[1].affinity)p1566_bigmask|=1u<<id;
        }
        hakios_p1566_shadow_config(p1566_bigmask,false);
        hakios_p1566_account_enable();
    }
	measure(1);     /* the idle times so far, and which cores have been idle: the first window starts here */
	for (;;) {
		uint64_t now, ns, deadline, span_ms;
		bool tried = false;

		/*
		 * The window waited out, but woken by a boost (hakios_exynos_cpufreq_touch/frame) to raise a cluster at once. The
		 * wait is asserted before the check, so a wakeup between the two is not lost: it ends the wait at once.
		 */
		(void)p1605_3b2_pin_little(p1605_big_c2_busy());
		for (;;) {
			now = mach_absolute_time();
			deadline = then + window_span(now);     /* (a boost starting shortens it, under scion) */
			if (now >= deadline || p1541_floor_urgent()) {
				break;
			}
			(void)assert_wait_deadline((event_t)&boost_event, THREAD_UNINT, deadline);
			if ((!tried && boost_due(now)) || p1541_floor_urgent()) {
				(void)thread_wakeup_prim((event_t)&boost_event, FALSE, THREAD_AWAKENED);
			}
			(void)thread_block(NULL);
			now = mach_absolute_time();
            if(p1541_floor_urgent())break;
            p13_ufs_service(now);
			if (boost_due(now)) {
				/* (not woken by itself again this window: a request the APM refused waits for the next) */
				tried = true;
				boost(now);
			}
			ramp_check(mach_absolute_time());
		}
        bool floor_urgent=p1541_floor_urgent();
        /* Do not reset load accounting for a sub-ms urgent wake. Restore
         * using the normal policy/ceiling path and keep the old window. */
        if(floor_urgent){
            p1533_tick(now);
            uint32_t max=ceiling_now(&clusters[0]);
            if(__atomic_load_n(&p1533_phase,__ATOMIC_ACQUIRE)==3 && clusters[0].online &&
               clusters[0].cur && clusters[0].cur<1053000u && clusters[0].floor==1053000u && max>=1053000u)
                set_rate(&clusters[0],1053000u,max);
            if(__atomic_load_n(&p1533_phase,__ATOMIC_ACQUIRE)==3 && clusters[0].cur>=1053000u)
                p1533_tick(mach_absolute_time());
            continue;
        }
		measure(now - then > 0 ? now - then : 1);
        p152_start_tick();
        /* Existing boot ramp, first real present and quiet input; this is
         * a readiness proxy, not proof of every launchd service check-in. */
        if(p1463_repair_boot && hakios_p1546_enabled() && !hakios_p1546_ready() &&
           __atomic_load_n(&p152_start_done,__ATOMIC_ACQUIRE) && __atomic_load_n(&frame_last,__ATOMIC_ACQUIRE) &&
           hakios_display_requested_on()==1 && hakios_p152_ready() && hakios_p123_input_quiet(now))
            hakios_p1546_mark_ready();
        p1521_wake_cpu_trace();
		p12753_guard_tick(now); /* opt-in independent boot guard, no profile ownership */
		p1274_tick(now); /* bounded direct TMU, recorder and lower-only OFF policy */
		p12753_audit_tick(now); /* delayed battery audit; bounded legacy policy leases */
		p12752_idle_tick(now); /* explicit independent quiet-window evidence */
        p13_ufs_service(now); /* governor-owned ACPM, outside all UFS locks */
		p1279_auto_admit(); /* one autonomous owner; same admission locks */
        p1277_auto_tick(now); /* independent same-boot automatic qualification */
		if(!__atomic_load_n(&hakios_p1274_trace_late,__ATOMIC_ACQUIRE))
			p1273_trace_tick(now); /* existing legacy governor window */
		p1273_cap_tick(now); /* lower-only, bounded, explicit OFF experiment */
		p4_cpu_probe(now); /* on-demand 5s read-only, no new kernel thread */
		p7_cpu_probe(now); /* P7 ring captures USB-disconnected samples */
		p8_probe(now); /* P8 single-build unified ring, read only; no new worker */
		if (__atomic_load_n(&p6_mode,__ATOMIC_RELAXED)) {
			__atomic_fetch_add(&p6_windows,1,__ATOMIC_RELAXED);
			p6_probe(now);
		}
		absolutetime_to_nanoseconds(now - then, &ns);
		span_ms = ns / NSEC_PER_MSEC;
		then = now;
		if (now - last_second >= second) {
			last_second = now;
			cool(&clusters[0]);
			cool(&clusters[1]);
			if (p1463_repair_boot && p1568_on) {
				unsigned p92_lvl = p1592_therm_step(&p1592_therm, true, hakios_thermal_max_mc());
				__atomic_store_n(&p1592_pub_lvl, p92_lvl, __ATOMIC_RELAXED);
				__atomic_store_n(&p1592_pub_trips, p1592_therm.trips, __ATOMIC_RELAXED);
				__atomic_store_n(&p1592_pub_releases, p1592_therm.releases, __ATOMIC_RELAXED);
			}
			if (p1595_on && __atomic_load_n(&p152_start_done, __ATOMIC_ACQUIRE) != 0 && p1595_mfc_idle_retries < (unsigned)P1595_MFC_IDLE_RETRIES) {
				unsigned m_off = 0, m_g = 0, m_w = 0;
				hakios_p1594_mfc_stats_get(&m_off, &m_g, &m_w);
				if (!m_off && m_g == 0u) {
					p1595_mfc_idle_retries++;
					hakios_p1595_mfc_try_idle();
				}
			}
			if (p1594_on && gov_policy == 2) {
				uint64_t p94_last = MAX(__atomic_load_n(&p1593_active_last, __ATOMIC_ACQUIRE),
				    __atomic_load_n(&touch_last, __ATOMIC_ACQUIRE));
				uint64_t p94_qns = 0;
				if (p94_last && now >= p94_last) absolutetime_to_nanoseconds(now - p94_last, &p94_qns);
				else if (!p94_last) absolutetime_to_nanoseconds(now, &p94_qns);
				bool ufs_raw94 = hakios_p124_ufs_busy() || hakios_p12712_ufs_state() != 0u;
				bool ufs_busy94 = (!p1596_on || __atomic_load_n(&p1594_bus_scaled, __ATOMIC_ACQUIRE) == 0u) && ufs_raw94;
				bool start94 = __atomic_load_n(&p152_start_done, __ATOMIC_ACQUIRE) != 0 && hakios_p152_ready() != 0;
				bool acpm94 = hakios_p1594_acpm_clean();
				unsigned fingers94 = __atomic_load_n(&fingers, __ATOMIC_ACQUIRE);
				bool interactive94 = interactive(now);
				uint64_t psr94 = hakios_p1594_dpu_psr_idle_ms(now);
				bool gpu94 = hakios_p1594_gpu_is_off();
				bool mfc94 = hakios_p1594_mfc_is_idle();
				bool raw_ok94 = p1594_bus_raw_eligible(true,
				    start94, acpm94, p1594_bus_st.fault, fingers94, interactive94,
				    p94_qns / NSEC_PER_MSEC, psr94, gpu94, mfc94, ufs_busy94);
				uint32_t block94 = (!start94?P96D_B_START:0u) |
				    (!acpm94?P96D_B_ACPM:0u) | (p1594_bus_st.fault?P96D_B_FAULT:0u) |
				    (fingers94?P96D_B_FINGERS:0u) | (interactive94?P96D_B_ACTIVE:0u) |
				    (p94_qns/NSEC_PER_MSEC < P1592_PARK_QUIET_MS?P96D_B_ACTIVE:0u) |
				    (psr94<P1594_BUS_PSR_QUIET_MS?P96D_B_PSR:0u) |
				    (!gpu94?P96D_B_GPU:0u) | (!mfc94?P96D_B_MFC:0u) |
				    (ufs_busy94?P96D_B_UFS:0u) |
				    (__atomic_load_n(&p1594_bus_wake_req,__ATOMIC_ACQUIRE)?P96D_B_WAKE:0u);
				lck_mtx_lock(&p1594_bus_lock);
				if (p1596_on) {
				    p96d_clock_tick();
				    if (raw_ok94 && !p1594_bus_st.scaled && p1594_bus_st.quiet_windows < P1596_BUS_QUIET_WINDOWS)
				        block94 |= P96D_B_QUIET;
				    p96d_block_update(block94, (ufs_raw94?1u:0u) | (ufs_busy94?2u:0u));
				}
				unsigned act94 = p1596_on
				    ? p1596_bus_eval(&p1594_bus_st, raw_ok94,
				        __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u)
				    : p1594_bus_eval(&p1594_bus_st, raw_ok94,
				        __atomic_load_n(&p1594_bus_wake_req, __ATOMIC_ACQUIRE) != 0u);
				if (act94 == 1u) {
				    if (p1606_bus_st.scaled) p1606_bus_restore_locked(1u);
				    p1594_bus_enter_locked();
				} else if (act94 == 2u) {
				    p1594_bus_restore_locked();
				}
				if (p1603_on && p1595_on) {
				    bool p1606_elig = p1606_active_bus_eligible(
				        __atomic_load_n(&p152_start_done, __ATOMIC_ACQUIRE) != 0,
				        acpm94, p1594_bus_st.scaled,
				        p1594_bus_st.fault || p1595_mif_st.fault || p1606_bus_st.fault,
				        p1592_therm.level, fingers94, hakios_display_requested_on(),
				        !p1606_bus_st.scaled && ufs_raw94);
				    unsigned act06 = p1606_active_bus_eval(&p1606_bus_st, p1606_elig,
				        __atomic_load_n(&p1606_bus_wake_req, __ATOMIC_ACQUIRE) != 0u);
				    if (act06 == 1u) p1606_bus_enter_locked();
				    else if (act06 == 2u) p1606_bus_restore_locked(fingers94 ? 2u : 3u);
				}
				lck_mtx_unlock(&p1594_bus_lock);
			}
			ocp_poll();
			p125_guard(); /* only revokes read-only probe, no DVFS override */
			p126_guard(); /* bounded driver trials, never changes CPU/GPU policy */
			p127_guard();
			hakios_p127_psr_poll();
			p127_bus_poll(now);
			p1605_3b2_tick();
		}
		p1533_tick(now);
		p1605_3b2_fast_tick(now);
		decide(&clusters[0], now, (uint32_t)span_ms);
        if(__atomic_load_n(&p1533_phase,__ATOMIC_ACQUIRE)==3 && clusters[0].cur>=1053000u)p1533_tick(mach_absolute_time());
		decide(&clusters[1], now, (uint32_t)span_ms);
        p1588_tick(now);
        if(p1566_on){
            hakios_p1566_shadow_config(p1566_bigmask,
                hakios_display_requested_on()==1 && interactive(now) && clusters[1].boost_floor &&
                temp_fresh(&clusters[1]) && !clusters[1].thermal && ceiling_now(&clusters[1])>=1469000u);
            static uint64_t last66;uint64_t bootns=0;absolutetime_to_nanoseconds(now,&bootns);
            if(bootns>=320ull*NSEC_PER_SEC && bootns<350ull*NSEC_PER_SEC && (!last66 || now-last66>=second)){
                last66=now;
                say("p1566-bg: at=%llu lit=%x big=%x applied=%llu/%llu cores=%x/%x/%x/%x/%x/%x/%x/%x scope=total_fg_rated_not_qos_api\n",
                    (unsigned long long)now,__atomic_load_n(&p1566_last[0],__ATOMIC_RELAXED),__atomic_load_n(&p1566_last[1],__ATOMIC_RELAXED),
                    (unsigned long long)__atomic_load_n(&p1566_applied[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_applied[1],__ATOMIC_RELAXED),
                    __atomic_load_n(&p1566_rows[0],__ATOMIC_RELAXED),__atomic_load_n(&p1566_rows[1],__ATOMIC_RELAXED),__atomic_load_n(&p1566_rows[2],__ATOMIC_RELAXED),__atomic_load_n(&p1566_rows[3],__ATOMIC_RELAXED),__atomic_load_n(&p1566_rows[4],__ATOMIC_RELAXED),__atomic_load_n(&p1566_rows[5],__ATOMIC_RELAXED),__atomic_load_n(&p1566_rows[6],__ATOMIC_RELAXED),__atomic_load_n(&p1566_rows[7],__ATOMIC_RELAXED));
            }
        }
        p1550_floor_auto_tick(mach_absolute_time());
        p1541_auto_tick(mach_absolute_time());
		if(p1274_pending_finish){unsigned reason=p1274_pending_finish;p1274_pending_finish=0;p1274_finish(reason,mach_absolute_time());}
		ramp_check(now);
		if (log_seconds != 0 && now - last_log >= log_every) {
			last_log = now;
			absolutetime_to_nanoseconds(now - start, &ns);
			if(p1279_profile){
                unsigned valid=0;
                __atomic_fetch_add(&p142_idle_seq,1,__ATOMIC_SEQ_CST);
                for(unsigned j=0;j<8 && j<MAX_CPUS;j++){
                    if(ever_idle[j] && !(hakios_cpu_exit_mask&(1u<<j)))valid|=1u<<j;
                    __atomic_store_n(&p142_idle_ticks[j],idle_before[j],__ATOMIC_SEQ_CST);
                }
                __atomic_store_n(&p142_idle_valid,valid,__ATOMIC_SEQ_CST);
                __atomic_store_n(&p142_idle_at,now,__ATOMIC_SEQ_CST);
                __atomic_fetch_add(&p142_idle_seq,1,__ATOMIC_SEQ_CST);
            }
            summary(ns / NSEC_PER_SEC);
			unsigned trial=p124_cpu_active(now);
			if(trial)say("p124-cpu: active=%u big=%u lit=%u big_boost_floor=%u lit_boost_floor=%u effective=%llu bypass=%llu load_big=%u load_lit=%u ufs_busy=%u\n",
			    trial,clusters[1].cur,clusters[0].cur,clusters[1].boost_floor,clusters[0].boost_floor,
			    (unsigned long long)__atomic_load_n(&p124_cpu_effective,__ATOMIC_RELAXED),
			    (unsigned long long)__atomic_load_n(&p124_cpu_bypass,__ATOMIC_RELAXED),
			    clusters[1].load,clusters[0].load,hakios_p124_ufs_busy()?1u:0u);
		}
	}
}

static void
cluster_setup(struct cluster *c, uint32_t asked_max, uint32_t asked_min, uint32_t max_default, uint32_t floor_default)
{
	uint32_t uv[LEVELS_MOST];
	char line[256];
	int at;

	c->n = hakios_acpm_dvfs_table(c->index, c->levels, uv, LEVELS_MOST, say);
	if (c->n > 0) {
		at = snprintf(line, sizeof(line), "cpufreq_gov: %s: the APM's table (DVFS %u), kHz/uV:", c->name, c->index);
		for (uint32_t l = 0; l < c->n && at < (int)sizeof(line) - 20; l++) {
			at += snprintf(line + at, sizeof(line) - at, " %u/%u", c->levels[l], uv[l]);
		}
		say("%s\n", line);
	} else {
		for (uint32_t l = 0; l < c->n_dt_levels; l++) {
			c->levels[l] = c->dt_levels[l];
		}
		c->n = c->n_dt_levels;
		say("cpufreq_gov: %s: the APM's table not read: the device tree's %u levels, %u to %u kHz\n", c->name, c->n,
		    c->levels[c->n - 1], c->levels[0]);
	}
	c->ceiling = MIN(asked_max ? asked_max : max_default, c->dt_max);
	c->floor = MAX(asked_min ? asked_min : floor_default, c->dt_min);
	c->ceiling = c->levels[level_at_most(c, c->ceiling)];
	c->lowest = level_at_least(c, c->dt_min);
	c->floor = MIN(c->levels[level_at_least(c, c->floor)], c->ceiling);
	c->temp_mc = NOT_READ_MC;
}

bool
hakios_exynos_cpufreq_gov_start(void)
{
	uint32_t on = 0, value = 0, lit_max = 0, lit_min = 0, big_max = 0, big_min = 0;
	uint32_t touch_big = 1469000, touch_lit = 1690000, frame_big = 1261000;
	thread_t thread;

	uint32_t diag=0;
	p124_enabled=PE_parse_boot_argn("p122",&diag,sizeof(diag)) && diag==1;
	if (!PE_parse_boot_argn("cpufreq_gov", &on, sizeof(on)) || on == 0) {
		return false;
	}
	uint32_t rev7_profile=0;
	(void)PE_parse_boot_argn("p1277",&rev7_profile,sizeof(rev7_profile));
	bool rev7_grant=rev7_profile==1 && p124_enabled && p12754_optin();
	uint32_t rev8_profile=0;
	p12781_profile=rev7_grant && PE_parse_boot_argn("p1278",&rev8_profile,sizeof(rev8_profile)) && (rev8_profile==1 || rev8_profile==2);
    uint32_t rev9=0;
    p1279_profile=p12781_profile && PE_parse_boot_argn("p1279",&rev9,sizeof(rev9)) && rev9==1;
    p1463_repair_boot=p1279_profile && rev8_profile==2;
    __atomic_store_n(&hakios_p127142_burst_enabled,p1279_profile?1u:0u,__ATOMIC_RELEASE);
	(void)PE_parse_boot_argn("p1277_active",&p1277_active_permission,sizeof(p1277_active_permission));
	bool rev7_active_boot=p1277_active_permission==1;
	p1277_active_permission=rev7_active_boot || rev7_grant;
	(void)PE_parse_boot_argn("p1277_psci",&p1277_psci_permission,sizeof(p1277_psci_permission));
	p1277_psci_permission=p1277_psci_permission==1;
	(void)PE_parse_boot_argn("p1277_g2",&p1277_g2_permission,sizeof(p1277_g2_permission));
	p1277_g2_permission=(p1277_g2_permission==1 || rev7_grant) && p124_enabled && p12754_optin();
	(void)PE_parse_boot_argn("p1277_auto_idle",&p1277_auto_permission,sizeof(p1277_auto_permission));
	bool rev7_auto_boot=p1277_auto_permission==1;
	/* Direct display repair isolates experimental Auto Idle, not thermal protection. */
	p1277_auto_permission=!p1463_repair_boot && (rev7_auto_boot || rev7_grant) && p12754_optin() && p1273_gate_enabled();
	if (PE_parse_boot_argn("cpufreq_gov_ms", &value, sizeof(value)) && value >= 20 && value <= 200) {
		window_ms = value;
	}
	value = 1;
	if (PE_parse_boot_argn("cpufreq_gov_log", &value, sizeof(value)) && value <= 3600) {
		log_seconds = value;
	}
	(void)PE_parse_boot_argn("cpufreq_gov_lit_max", &lit_max, sizeof(lit_max));
	(void)PE_parse_boot_argn("cpufreq_gov_lit_min", &lit_min, sizeof(lit_min));
	(void)PE_parse_boot_argn("cpufreq_gov_big_max", &big_max, sizeof(big_max));
	(void)PE_parse_boot_argn("cpufreq_gov_big_min", &big_min, sizeof(big_min));
	(void)PE_parse_boot_argn("gov_boost_big", &touch_big, sizeof(touch_big));
	(void)PE_parse_boot_argn("gov_boost_lit", &touch_lit, sizeof(touch_lit));
	(void)PE_parse_boot_argn("gov_frame_big", &frame_big, sizeof(frame_big));
	if (PE_parse_boot_argn("gov_boost_ms", &value, sizeof(value)) && value <= 5000) {
		boost_ms = value;
	}
	if (PE_parse_boot_argn("gov_frame_ms", &value, sizeof(value)) && value >= 20 && value <= 1000) {
		frame_ms = value;
	}
	if (PE_parse_boot_argn("gov_target", &value, sizeof(value)) && value >= 30 && value <= 95) {
		target_load = value;
	}
	if (PE_parse_boot_argn("gov_down", &value, sizeof(value)) && value >= 1 && value <= 50) {
		down_windows = value;
	}
	if (PE_parse_boot_argn("gov_policy", &value, sizeof(value)) && value >= 1 && value <= 4) {
		gov_policy = value;
	}
	(void)PE_parse_boot_argn("gov_stat", &gov_stat, sizeof(gov_stat));
	(void)PE_parse_boot_argn("gov_wake", &gov_wake, sizeof(gov_wake));
	if (boost_ms == 0) {
		touch_big = touch_lit = 0;
	}
	if (touch_big == 0 && touch_lit == 0) {
		boost_ms = 0;
	}
	if (frame_big == 0) {
		frame_ms = 0;
	}
	nanoseconds_to_absolutetime((uint64_t)boost_ms * NSEC_PER_MSEC, &boost_span);
	nanoseconds_to_absolutetime((uint64_t)frame_ms * NSEC_PER_MSEC, &frame_span);
	nanoseconds_to_absolutetime((uint64_t)BURST_MS * NSEC_PER_MSEC, &burst_span);
	nanoseconds_to_absolutetime((uint64_t)MIN(boost_ms,150u)*NSEC_PER_MSEC,&p1277_short_boost);
	nanoseconds_to_absolutetime((uint64_t)MIN(BURST_MS,60u)*NSEC_PER_MSEC,&p1277_short_burst);
	__atomic_store_n(&p1277_active_enabled,(rev7_active_boot || (p1279_profile && gov_policy==2)) && p1277_active_permission,__ATOMIC_RELEASE);
    if(p1279_profile && p1277_g2_permission)__atomic_store_n(&p1277_g2_request,1,__ATOMIC_RELEASE);
    if(p1279_profile && p1277_auto_permission)p1279_auto_pending=true;
	nanoseconds_to_absolutetime((uint64_t)LATE_MS * NSEC_PER_MSEC, &late_span);
	nanoseconds_to_absolutetime((uint64_t)MOVING_MS * NSEC_PER_MSEC, &moving_span);
	nanoseconds_to_absolutetime((uint64_t)HOLD_MS * NSEC_PER_MSEC, &hold_span);
	if (!hakios_acpm_init(say)) {
		say("cpufreq_gov: no ACPM: not started (and the fixed rates not set either)\n");
		return true;
	}
	clusters[0] = (struct cluster){ .name = "lit", .zone = "kern.hakios.temp.little_mc", .tmu_zone = 1, .index = 2, .affinity = 0,
		                        .control_mc = 76000, .dt_min = 455000, .dt_max = 1950000, .dt_levels = lit_dt,
		                        .n_dt_levels = sizeof(lit_dt) / sizeof(lit_dt[0]) };
	clusters[1] = (struct cluster){ .name = "big", .zone = "kern.hakios.temp.big_mc", .tmu_zone = 0, .index = 3, .affinity = 1,
		                        .control_mc = 83000, .dt_min = 650000, .dt_max = 2314000, .dt_levels = big_dt,
		                        .n_dt_levels = sizeof(big_dt) / sizeof(big_dt[0]) };
	value = 0;
	(void)PE_parse_boot_argn("cpufreq_ocp_regs", &ocp_regs, sizeof(ocp_regs));
	if (PE_parse_boot_argn("cpufreq_ocp", &value, sizeof(value)) && value != 0) {
		ocp_on = ocp_pmic();
	}
	value = 0;
	if (ocp_on && PE_parse_boot_argn("cpufreq_gov_big_oc", &value, sizeof(value)) && value > OCP_QUAD_KHZ) {
		big_oc = MIN(value, OCP_OC_MOST);
		clusters[1].dt_max = MAX(clusters[1].dt_max, big_oc);
		say("cpufreq_gov: cpufreq_gov_big_oc: the M3s up to %u kHz however many run -- past Samsung's limits\n", big_oc);
	}
	if (ocp_on) {
		value = 0;
		if (PE_parse_boot_argn("cpufreq_gov_big_single", &value, sizeof(value)) && value != 0) {
			big_single = MIN(value, OCP_OC_MOST);
		}
		value = 0;
		if (PE_parse_boot_argn("cpufreq_gov_big_dual", &value, sizeof(value)) && value != 0) {
			big_dual = MIN(value, OCP_OC_MOST);
		}
		value = 0;
		if (PE_parse_boot_argn("cpufreq_gov_big_quad", &value, sizeof(value)) && value != 0) {
			big_quad = MIN(value, OCP_OC_MOST);
		}
		clusters[1].dt_max = MAX(clusters[1].dt_max, MAX(big_single, MAX(big_dual, big_quad)));
		say("cpufreq_gov: the M3s by how many are busy: one %u, two %u, three or four %u kHz%s\n", big_single, big_dual,
		    big_quad, big_quad > OCP_QUAD_KHZ || big_dual > OCP_DUAL_KHZ ? " -- past Samsung's limits" : "");
	}
	/*
	 * The A55s: the APM's table has 2002000/1118750 uV over Samsung's policy top 1950000 (min-/max-freq in the star2lte
	 * tree); cpufreq_gov_lit_max=2002000 takes it. The level must be in the APM's table, as every rate here is.
	 */
	clusters[0].dt_max = 2002000;
	cluster_setup(&clusters[0], lit_max, lit_min, 1794000, 1053000);
	/* (with OCP: up to the busy-count limits above, or cpufreq_gov_big_oc's) */
	cluster_setup(&clusters[1], big_max, big_min,
	    !ocp_on ? 1794000 : big_oc != 0 ? big_oc : MAX(big_single, MAX(big_dual, big_quad)), 650000);
	if (big_oc != 0 && clusters[1].levels[level_at_most(&clusters[1], big_oc)] != big_oc) {
		big_oc = clusters[1].levels[level_at_most(&clusters[1], big_oc)];
	}
	clusters[0].touch_khz = touch_lit;
	clusters[1].touch_khz = touch_big;
	clusters[1].frame_khz = frame_big;
	clusters[0].scion_touch = scion_soc.lit_touch;
	clusters[1].scion_touch = scion_soc.big_touch;
	clusters[0].scion_safe = scion_soc.lit_safe;
	clusters[1].scion_safe = scion_soc.big_safe;
	clusters[1].burst = true;
    p152_start_init();
	clusters[0].res_khz[0] = clusters[0].res_khz[1] = clusters[0].res_khz[2] = clusters[0].res_khz[3] = 1053001;
	clusters[1].res_khz[0] = 1261000;
	clusters[1].res_khz[1] = 1469000;
	clusters[1].res_khz[2] = 1794000;
	clusters[1].res_khz[3] = 1794001;
	for (int i = 0; i < 2; i++) {
		struct cluster *c = &clusters[i];
		uint32_t found = 0;
		int e = hakios_acpm_dvfs_get(c->index, &found);

		c->cur = e == 0 ? found : 0;
		say("cpufreq_gov: %s (DVFS %u): %u to %u kHz, now %u kHz (%d)%s\n", c->name, c->index, c->floor, c->ceiling,
		    c->cur, e, i != 1 ? "" : big_oc != 0 ? "; OCP on, past Samsung: any number of M3s online; 1794000 without temperatures" :
		    ocp_on ? "; OCP on: by M3s online 1-2 2314000, 3-4 1924000 (star2lte); 1794000 without temperatures" :
		    "; and by M3s online: 1-2 2314000, 3-4 1794000; 1794000 without temperatures");
		if (c->cur == 0) {
			/* (not said: the ceiling is asked for, and from then on the rate is the one asked for) */
            uint32_t cap=p1463_repair_boot?ceiling_now(c):c->ceiling;
			set_rate(c,c->levels[level_at_most(c,cap)],cap);
		}
	}
	say("cpufreq_gov: every %u ms, the busiest core %u%% busy wanted, down after %u windows; cooling from %d C (big), %d C "
	    "(lit), the lowest level from %d C; a line every %u s\n", window_ms, target_load, down_windows,
	    clusters[1].control_mc / 1000, clusters[0].control_mc / 1000, HOT_CUT_MC / 1000, log_seconds);
	say("cpufreq_gov: boosts: touch big %u lit %u kHz for %u ms after the last finger event; frames big %u kHz while one "
	    "came in the last %u ms; %u%% busy or more: the touch-boost rate at once; all within the ceilings above\n",
	    boost_ms ? touch_big : 0, boost_ms ? touch_lit : 0, boost_ms, frame_ms ? frame_big : 0, frame_ms, SATURATED);
	say("cpufreq_gov: policy %u (kern.hakios.gov_policy; 3 scion, 2 scion without parking)\n", gov_policy);
	if (kernel_thread_start(gov_thread, NULL, &thread) != KERN_SUCCESS) {
		say("cpufreq_gov: no thread: the rates stay as they are\n");
		return true;
	}
	thread_deallocate(thread);
	__atomic_store_n(&gov_running, true, __ATOMIC_RELEASE);
	/* Publish boot opt-in only after the governor and admission guards exist. */
	if(rev7_auto_boot && p1277_auto_permission && lck_mtx_try_lock(&p1277_admission_lock)){
	    if(p1277_auto_legacy_idle())__atomic_store_n(&p1277_auto_enabled,1,__ATOMIC_RELEASE);
	    lck_mtx_unlock(&p1277_admission_lock);
	}
	return true;
}
