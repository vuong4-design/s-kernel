#define HAKIOS_SOC_FIXED
/*
 * Mali-G72 MP18 on the Galaxy S9 (starlte, Exynos 9810): bring-up in nine steps, then the job interface that
 * HakiosMali (drivers/gpu/mali/hakios.mali.cpp) gives Mesa's panfrost. The steps are listed above step_look().
 * Each step's lines go to the loader's log as well as the kernel log. Nothing is touched unless boot-arg mali=N is
 * set, and then only on the starlte SoC.
 *
 * Depends on the Exynos 9810's PMU and CMU_G3D; on the S2MPS18 PMIC (BUCK6, vdd_g3d) through ACPM
 * (hakios.exynos_acpm.c); on the TrustZone protection controller, reached by SMC to EL3 (Carbon at EL2 passes unknown
 * SMCs on to EL3); on the kernel's pmap for physical address checks; and on the TMU zone sensor for the governor
 * (hakios.exynos_tmu.c).
 *
 * Boot-args:
 *   mali=N              run the first N steps (9: all, then serve). 0 or unset: the GPU is left alone.
 *   mali_mhz=MHZ        GPU clock: 260 (default), 455 or 572 (or mali_max's level).
 *   mali_max=MHZ        a level above 572 MHz, only if the APM's own G3D table (DVFS 4) has one at or below MHZ with a
 *                       voltage BUCK6 can give (950 mV at most): added as the top level, its M/P/S solved for PLL_1018X.
 *                       Samsung's star2 tree stops at 572 (gpu_max_clock_limit); this is beyond it. Default: none.
 *   mali_dvs=1          with mali_gov=1: BUCK6 follows the level, at the APM's voltage for it + mali_dvs_margin (uV,
 *                       default 25000), never below mali_dvs_floor (uV, default 800000: gpu_default_voltage) nor above
 *                       950 mV; raised before a switch up, lowered after a switch down. Default 0: 950 mV throughout.
 *   mali_pll=0          leave PLL_G3D as the boot set it; the step stops if it is not running.
 *   mali_acpm=0         do not raise the rail. The GPU is then touched at the boot's voltage, which hung the S9+ (test only).
 *   mali_fastmap=0      walk the page tables through the GPU's caches; each buffer entered is then an MMU update of AS 0.
 *   mali_trace=1        one line per job: "tl: j SEQ f|v q QUEUED b BEGAN e ENDED", in microseconds.
 *   mali_gov=1          the clock follows the load (see gov_window()). Needs mali_pll and mali_acpm.
 *   mali_gov_frame=MHZ  clock floor while frames are shown (default 572; 0: none).
 *   mali_probe=1        sample five-second GPU busy and thermal governor counters
 *   p122=1             P12.2 causal diagnostics: constant low-overhead GPU clock-floor/queue/run histograms in all profiles;
 *                       userland can switch only observer level 0/1/2 via kern.hakios.p122_diag_mode, no policy writes.
 *   p3power=1           sample read-only G3D PMU and PLL state every five seconds
 *   p3rail=1            read BUCK6 PMIC voltage at most once every thirty seconds
 *   g3d_sleep=1         after `g3d_sleep_ms` with no GPU job and no frame, power the G3D domain off and put BUCK6
 *                       back as it was found; the first job powers it on again. Needs mali_gov=1. Opt-in.
 *   g3d_sleep_ms=MS     the screen-off grace (500..60000, default 3000).
 *                       Both can also be changed while the system runs: sysctl kern.hakios.g3d_sleep=0|1 and
 *                       kern.hakios.g3d_sleep_ms=MS (the USB console), so one image is both halves of an A/B.
 *   mali_nap_us=US      poll interval for a job still running after its first 200 us, clamped to 10..1000 (default 50).
 *   mali_irq=1          wait for the JOB interrupt (SPI 282, GIC INTID 314) instead of the 50 us naps. The done bit is
 *                       still what the wait reads; the interrupt only wakes it. After 64 jobs in a row complete without
 *                       one, the driver goes back to polling. Default 0. kern.hakios.mali_irq=0|1 changes it at runtime.
 *
 * The user client is opened by backboardd, which does not run as root. Nothing here or in hakios.mali.cpp needs root.
 *
 * Origin. The reset, cores, address space 0, first jobs, page tables, buffer addresses, job queue, waits and the report
 * follow HakiOS's Mali driver for the MT6768 (Mali-G52): kernel/bsd/dev/redwood_mali.c of
 * github.com/oosexgang/hakios-mt6768 at commit 93ea250, Apple Public Source License 2.0. Register names and meanings
 * are from Linux panfrost (drivers/gpu/drm/panfrost/panfrost_regs.h). The power, clock and rail sequence follows the
 * S9+ mainline port (github.com/SheroAbi/galaxy-s9plus-mainline-linux, GPL-2.0) and Samsung's GPL-2.0 Exynos 9810
 * kernel. Those were read for facts and not copied.
 */
#include <kern/clock.h>
#if __has_include(<kern/hakios_p125.h>)
#include <kern/hakios_p125.h>
#define P1273_GPU_TRACE 1
#endif
#include <kern/locks.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.exynos_acpm.h>
#include <sys/hakios.input.h>
#include <sys/sysctl.h>
#include <stdarg.h>
#include <sys/systm.h>
#include <vm/vm_kern.h>
#include <sys/hakios.exynos_soc.h>
#include "hakios.mali_va.h"
#include "hakios.mali_lab_policy.h" /* opt-in runtime power/rail lab with portable policy tests */
#include "hakios.thermal_provider.h"
#include "hakios.p12714_policy.h"
#include "hakios.p1546_policy.h"
#include "hakios.p1547_policy.h"
#include "hakios.p1596_gpu_shadow.h"
#include "hakios.p1597_gpu_idle.h"
#include "hakios.p1601_gpu_grace.h"
#include "hakios.p1605_psci3b2.h"
#include "hakios.p1608_mali_irq.h"
#include "hakios.p122_diag.h" /* pure read-only latency histogram and mode guards */
#include <sys/hakios.log.h>
#include <sys/hakios.xnu.h>

extern vm_offset_t phystokv(uint64_t pa);
extern boolean_t pmap_valid_address(uint64_t addr);             /* memory the kernel manages */
extern int hakios_mfc_carved(uint64_t phys);                    /* the video decoder's (hakios.exynos_mfc.c, mfc_zc; stubs.c) */
extern int hakios_scanout_carved(uint64_t phys);                /* the DPU's pool (hakios.exynos_dpu.c; stubs.c) */
extern bool hakios_p123_input_quiet(uint64_t now); /* also used by early job wake telemetry */
extern void hakios_exynos_bus_busy(void);                      /* drivers/soc/exynos/hakios.exynos_acpm.c */
extern void HakiosMaliReap(void);
extern void HakiosMaliP12711Stats(char *out,size_t size);
extern void HakiosMaliP12712Backing(unsigned page,char *out,size_t size);
extern void HakiosMaliStart(void);                              /* drivers/gpu/mali/hakios.mali.cpp */
extern uint32_t gMaliClients, gMaliBuffers, gMaliSubmits, gMaliFailed, gMaliShown;   /* hakios.mali.cpp */
extern struct mali_made { uint64_t address, size; uint32_t asked, flags; } gMaliMade[32];

/*
 * Power, clock and supply. The G3D power domain is pd-embedded_g3d in the PMU. Its status reads 0xF when it is on.
 * A read of the GPU while the domain is off is a bus hang, not an error. PLL_G3D is in CMU_G3D, outside the domain, so
 * it keeps its settings when the domain is off. The supply is BUCK6 (vdd_g3d) of the S2MPS18, reached through ACPM.
 * S-Boot leaves BUCK6 at 644 mV with the GPU at 260 MHz. On the S9+ that combination gave DATA_INVALID_FAULTs every few
 * seconds, and two kernels that reset and read the GPU before the rail was raised never came back (the SoC hung).
 * So step 2 raises B6OUT to 950 mV and reads it back before the GPU's registers are first touched.
 */

#define STARLTE_SOC_BASE        EXYNOS_SOC_BASE_PA    /* the loader's platform "starlte" */

#define PMU_PHYS                EXYNOS_PMU_PA    /* the PMU */
#define PMU_SIZE                0x5000
#define PMU_G3D_CONFIGURATION   0x4040          /* 0x14064040: [3:0] = 0xF asks for pd-embedded_g3d on, 0 off */
#define PMU_G3D_STATUS          0x4044          /* 0x14064044: [3:0] = 0xF when it is on */
#define G3D_ON                  0xfu
#define G3D_WAIT_US             100000u         /* the S9+ port waits 10 ms */
/*
 * The G3D's low-power settings from Samsung's pmucal_lpm_init, written before the domain goes off (offset, mask, value).
 * Without them the S9+ domain stopped half off (STATUS 0x002F000E) and the next GPU access was an SError.
 */
static const struct { uint32_t at, mask, value; const char *name; } g3d_lpm[] = {
	{ 0x4690, 0x3u, 0x2u, "MEMORY_EMBEDDED_G3D_OPTION" },
	{ 0x4680, 0x2u, 0x0u, "PWR_EMBEDDED_G3D_OPTION" },
	{ 0x4684, 0xfffu, 0x363u, "PWR_EMBEDDED_G3D_DURATION" },
	{ 0x15a8, 0x1u, 0x1u, "SCI_CRPPORTPWRDN" },
	{ 0x15ac, 0x1u, 0x1u, "PWR_EMBEDDED_G3D" },
};
/*
 * What those registers held before the first runtime power-off. g3d_off() is also the unload path, where nothing comes
 * back; for g3d_sleep=1 the same values are written back before the GPU is touched again, or the domain would come on
 * with its low-power configuration still in place.
 */
static uint32_t g3d_lpm_was[sizeof(g3d_lpm) / sizeof(g3d_lpm[0])];
static bool g3d_lpm_saved;

#define CMU_G3D_PHYS            EXYNOS_CMU_G3D_PA
#define CMU_G3D_SIZE            0x2000          /* the bus dividers are at +0x1800 */
#define PLL_LOCKTIME            0x000
#define MUX_G3D_USER            0x100           /* PLL_CON0_MUX_CLKCMU_EMBEDDED_G3D_USER: MUX_SEL set on, cleared off */
#define PLL_CON0                0x140           /* PLL_G3D */
#define PLL_CON2                0x148           /* PLL_CON2_LOCK while the PLL locks and the domain is on, _OFF after */
#define MUX_CLK_G3D_BUSD        0x1000
#define DIV_CLK_G3D_BUSD        0x1800
#define DIV_CLK_G3D_BUSP        0x1804
#define CLK_CON_BUSY            (1u << 16)
#define MUX_SEL                 (1u << 4)       /* PLL_CON0: the PLL's output, not the oscillator; +0x100: CMU's clock */
#define MUX_BUSY                (1u << 7)       /* PLL_CON0: the mux still moving */
#define PLL_ENABLE              (1u << 31)
#define PLL_STABLE              (1u << 29)
#define PLL_PMS                 ((0x3ffu << 16) | (0x3fu << 8) | 7u)
#define PLL_CON2_LOCK           0x30000003u
#define PLL_CON2_OFF            0x10000001u
#define PLL_FIN_KHZ             26000ull
#define PLL_LOCK_FACTOR         150u            /* PLL_LOCKTIME = P x 150 */
#define PLL_STABLE_US           20000u
#define MUX_BUSY_US             1000u
/*
 * The rates (mali_mhz): the S9+ port's three, as M, P, S on the 26 MHz oscillator. Each must fit PLL_1018X's limits
 * (26 / P from 2 to 8 MHz, 26 x M / P from 600 to 1200 MHz; Samsung's pll_spec.c). The S9+ port's own values for 455
 * and 572 MHz put the VCO below 600 MHz, and 455's reference at 1 MHz, below 2. These differ for the same rates.
 */
#define G3D_RATES_MOST          4
static struct g3d_rate { uint32_t mhz, m, p, s, uv; } g3d_rates[G3D_RATES_MOST] = {   /* uv: the APM's, 0 unknown */
	{ 260, 160, 4, 2, 0 },                  /* S-Boot's own: the VCO at 1040 MHz */
	{ 455, 140, 4, 1, 0 },                  /* 910 */
	{ 572, 176, 4, 1, 0 },                  /* 1144 */
};
static unsigned g3d_nrates = 3;                 /* a fourth only with mali_max (g3d_apm_levels()) */
static uint32_t mali_max, mali_dvs, mali_dvs_margin = 25000, mali_dvs_floor = 800000;
static uint32_t mali_mhz = 260;
static bool pll_quiet;                          /* the governor's switches: a line only when one fails */
static uint32_t mali_pll = 1;                   /* mali_pll=0: PLL_G3D as the boot left it */

#define DTZPC_SMC               0x82000410u     /* Samsung's SiP call, SMC_CMD_PREPARE_PD_ONOFF */
#define DTZPC_SAVE              0u              /* before the domain's power goes */
#define DTZPC_RESTORE           1u              /* after it has come */
#define DTZPC_G3D               EXYNOS_MALI_DTZPC_G3D

#define MALI_PHYS               EXYNOS_MALI_PA
#define MALI_SIZE               0x5000
#define MALI_G72                0x6221u         /* GPU_ID >> 16 */

SYSCTL_DECL(_kern_hakios);              /* the node is drivers/core/hakios.platform.c's */
/* One-boot, userland-only Home idle control mailbox.
 * hi_cmd is never read by the kernel render/PM paths: SpringBoard polls it
 * only when booted with hi=1, and validates each request before acting.
 * USB's built-in 'sysctl' command can set it (no shell/notify command there). */
/* P7/Clock: 0=observe; 1=verified-offscreen-only experimental policy.
 * Mode=1 does not bypass SpringBoard's independent view/owner proof. */
static uint32_t hi_policy;
SYSCTL_UINT(_kern_hakios, OID_AUTO, hi_policy,
    CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY | CTLFLAG_KERN,
    &hi_policy, 0, "Clock reduction: 0 disabled, 1 view-verified Home offscreen, 2 P9 hidden Home-icon offscene");

/* P10 userland lockscreen-source policy. Independent of P9 power.
 * No GPU/DECON MMIO, no system-sleep/CPU_OFF changes and disabled at boot.
 * Kernel exposure of the real display request is read-only, so SpringBoard
 * can safely fail OPEN when the screen is off or its state is unknown. */
extern int hakios_display_requested_on(void);
static uint32_t hi_lock_policy;
static int
hi_lock_policy_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    int value=(int)__atomic_load_n(&hi_lock_policy,__ATOMIC_RELAXED);
    int err=sysctl_io_number(req,value,sizeof(value),&value,NULL);
    if(err || req->newptr==USER_ADDR_NULL)return err;
    if(value<0 || value>2)return EINVAL;
    __atomic_store_n(&hi_lock_policy,(uint32_t)value,__ATOMIC_RELEASE);
    say("p10-lock: policy=%d 0=off 1=exact_clock_1Hz "
        "2=plus_UI_anim_timer_15Hz_only_if_all_quiet "
        "other_CA_GL_present=unchanged panel_DCS=unchanged GPU_gate=unchanged\n",value);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,hi_lock_policy,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_ANYBODY|CTLFLAG_KERN,
    NULL,0,hi_lock_policy_sysctl,"I",
    "P10 exact lockscreen clock and optional zero-animation UIKit timer policy, default 0");
static int
hi_display_requested_sysctl(__unused struct sysctl_oid *oidp,
    __unused void *arg1,__unused int arg2,struct sysctl_req *req)
{
    int value=hakios_display_requested_on();
    return SYSCTL_OUT(req,&value,sizeof(value));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,hi_display_requested,
    CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,
    NULL,0,hi_display_requested_sysctl,"I",
    "P10 read-only GenericARMPE iOS display ON=1 OFF=0 unknown=-1");
static uint32_t hi_cmd;
SYSCTL_UINT(_kern_hakios, OID_AUTO, hi_cmd, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY | CTLFLAG_KERN,
    &hi_cmd, 0, "S9 Home idle oneboot: 0 stop; 1 main; 2 secondary; 3 Settings; 101..148 gate source; 199 top; 200 layers; 201 stop");

static vm_offset_t pmu, cmu_g3d, mali;
static uint32_t reached, gpu_id, shader_mask, l2_mask, last_step, step;
static bool powered_here;               /* step 2 switched the domain on: off again if the steps end short */
static bool gpu_answered;               /* step 4 read a G72: a soft reset before the power goes */
/*
 * g3d_sleep=1: the screen-off G3D test. With no job and no frame for `g3d_sleep_ms`, the G3D domain is powered off
 * through g3d_off() and BUCK6 returns to the voltage the boot left; the first job calls g3d_ensure_on(). `g3d_awake` is
 * protected by mali_job_lock. Opt-in: with it unset the GPU is left on, as before.
 */
static uint32_t g3d_sleep, g3d_sleep_ms = 3000;
static bool g3d_awake;
static bool g3d_lab_gpu_safe = true; /* false means no GPU job may be submitted until verified recovery */
static bool g3d_lab_protection_ok = true; /* DTZPC must be restored before ANY GPU MMIO */
static uint64_t g3d_last_busy;          /* the end of the last job, by mach_absolute_time */
static uint64_t g3d_off_at;
/* G3D Power Lab. Defaults are the existing production ON/950mV path.
 * No new boot arguments are required: USB sysctl selects each phase. */
static uint32_t g3d_lab_gate, g3d_lab_idle_ms = 10000, g3d_lab_mv = 950;
static uint32_t g3d_lab_phase; /* 0..99, user-set phase marker; NO hardware effect */
/* P5: runtime-only read-only display/GPU diagnostics; never a boot arg. */
static uint32_t p5_mode, p5_phase, p5_threads;
static uint32_t p68_mode; /* read-only PMU/quiet-window correlation, independent of real G3D gating */
/* P9: user-opt-in production screen-OFF GPU policy. Never infer OFF from quiet frames alone. */
static uint32_t p9_auto_gpu;
static unsigned p1537_gpu_used,p1537_gpu_active,p1537_gpu_result,p1537_gpu_off0,p1537_gpu_job_ok,p1537_gpu_wake_failed;
static unsigned p1538_gpu_round,p1538_gpu_off_delta;
static uint64_t p1537_gpu_until;
/* All lease fields are serialized by mali_job_lock. */
static unsigned p1539_gpu_used,p1539_gpu_lease,p1539_gpu_jobs,p1539_gpu_limit,p1539_gpu_stop,p1539_gpu_forced;
static uint64_t p1539_gpu_start,p1539_gpu_end,p1539_gpu_off_ns0,p1539_gpu_off_ns;
/* Explicit adaptive lease only; protected by mali_job_lock. Atomic
 * grace publication is a hint until it is rechecked under that lock. */
static unsigned p1542_gpu_adaptive,p1542_gpu_hint,p1542_gpu_grace=10000,p1542_gpu_long_streak,p1542_gpu_present_last;
/* Boot-global ticket namespace (24 slots) for the bounded auto lifecycle. */
static unsigned p1596_gpu_shadow_profile, p1596_gpu_shadow_rows, p1596_gpu_shadow_ticket;
static uint64_t p1596_gpu_shadow_first_job;
static unsigned p1547_gpu_ticket_base;
static unsigned p1547_present_ticket(unsigned local){return local?p1547_gpu_ticket_base+local:0;}
static unsigned p1542_grace_next(unsigned *streak,uint64_t off_ns,uint64_t wake_ns){
    if(off_ns<5000000000ULL || wake_ns>3000000ULL){*streak=0;return 15000;}
    if(off_ns>=15000000000ULL && wake_ns<=2000000ULL){
        if(*streak<2)(*streak)++;
        if(*streak>=2)return 8000;
    }else *streak=0;
    return 10000;
}
extern void hakios_p1542_present_arm(unsigned ticket);
extern uint64_t hakios_p1542_present_take(unsigned ticket,unsigned *generation);
static void p1542_gpu_present_finish(unsigned ticket){
    ticket=p1547_present_ticket(ticket);
    if(!ticket || ticket<=p1542_gpu_present_last)return;
    p1542_gpu_present_last=ticket;
    unsigned generation=0;
    uint64_t at=hakios_p1542_present_take(ticket,&generation);
    say("p1542-gpu-present: ticket=%u signal_at=%llu gen=%u scope=first_notification_after_job_not_scanout\n",ticket,(unsigned long long)at,generation);
}
extern int hakios_battery_temperature(void);
/* P12: request P9 autonomous G3D gate once per boot, ONLY after STEPS
 * and the governor are running. Opt-in boot argument, default OFF. */
static uint32_t p12_gpu_boot_auto, p12_gpu_boot_status;
static uint32_t g3d_lab_rail_probe, g3d_lab_fault, g3d_lab_monitor_started;
static uint32_t g3d_lab_off_count, g3d_lab_wake_count, g3d_lab_wake_failed;
static uint32_t g3d_lab_shadow_count, g3d_lab_denied_count, g3d_lab_job_faults;
/* Counts observations, not unique idle intervals. No new PMU/rail writes. */
static uint64_t p148_gpu_block[10];
static uint64_t g3d_lab_off_residency_ns, g3d_lab_last_wake_us;
static uint64_t g3d_lab_max_wake_us, g3d_lab_total_wake_us, g3d_lab_last_wake_at;
static uint64_t g3d_lab_last_shadow_at, g3d_lab_last_rail_at;
static uint8_t g3d_lab_rail_ctrl, g3d_lab_rail_vsel;
static bool g3d_lab_rail_valid;
/* P12.7.2: immutable Panfrost properties, published before user clients.
 * Never read GPU registers for GET_PARAM after boot, including OFF.
 * 0..40 is the existing ABI, not new synthetic hardware capabilities. */
#define P1272_CAPS 41u
#define P1272_CAP_MASK ((1ull << P1272_CAPS)-1)
static uint64_t p1272_caps[P1272_CAPS],p1272_cap_mask;
static uint32_t p1272_cap_ready,p1272_live,p1272_probe_enabled,p1272_probe_used;
static uint64_t p1272_probe_until;
static uint64_t p1272_hits,p1272_off_hits,p1272_reject,p1272_param2,p1272_off_param2,p1272_mmio_denied;
static bool p1272_capture_caps(void);
static bool p1272_power_present(void);
static void mali_irq_detach(void);
static bool g3d_ensure_on(void);        /* (mali_job_lock held: the G3D back on after g3d_sleep) */
static bool g3d_power_on(void);         /* (mali_job_lock held: the power-on steps, without the g3d_sleep test) */
static void g3d_idle_gate(void);
static bool gov_rebase(void);
/* Rev7: explicit permission, runtime opt-in only. Never alias boot VSEL. */
static uint32_t p1277_gpu_dvs, p1277_dvs_live, p1277_dvs_failed;
static bool gov_dvs; /* shared with early power-off rollback */
static bool p1606_gpu_dvs_active; /* P1606 conservative 700mV-floor GPU DVS coexisting with g3d_sleep */
static uint32_t p1277_dvs_high_count, p1277_dvs_rebase_count, p1277_dvs_last_vsel;
static uint32_t p12_dvs_floor_uv=850000u,p12_dvs_wake0,p12_dvs_850_ok;
static uint32_t p12_rail_valid,p12_rail_vsel,p12_floor_policy,p12_floor_effective;
static uint64_t p12_rail_at,p12_floor_hits,p12_floor_bypass;
static uint32_t p13_anim_policy,p13_anim_reason;
static uint64_t p13_anim_hits,p13_anim_bypass;
extern bool hakios_p12713_anim_ready(uint64_t now);
static bool p1277_dvs_fallback_locked(void);
extern uint64_t hakios_exynos_tmu_age_ms(void);
extern int32_t hakios_exynos_tmu_zone_mc(unsigned zone);
static uint32_t pll_mhz(void);
static void g3d_lab_monitor_start(void);
static void p5_monitor_snapshot(uint64_t now,uint64_t up_ns,uint32_t status,
    uint32_t pll,uint32_t mux,bool awake);
static void g3d_lab_trip(uint32_t fault);
static void g3d_lab_restore_after_job_error(void);
/*
 * The JOB interrupt: SPI 282 on the G3D block, GIC INTID 314. Off by default (mali_irq=1 turns it on): the driver has
 * polled since the first job, and a wrong mask or a level line that is never quieted would cost more than the naps. When
 * it is on, the interrupt only wakes wait_job(); the done bit in JOB_INT_RAWSTAT is still the answer, so a stale or late
 * line cannot make a running job look finished. The GIC routes an SPI to the processor that attaches it, so it is
 * attached after the G3D is on and detached before the domain goes off: a read of a powered-off block is a bus hang. The
 * handler must not take mali_job_lock, which the worker holds across the whole wait.
 */
#define MALI_JOB_SPI            282u
#define MALI_JOB_INTID          314u            /* SPI 282: INTID = 32 + 282 */
/*
 * JOB_INT_MASK is an enable register, as panfrost writes it (1 opens a slot's interrupt, 0 masks it; its hard handler
 * masks with 0 and its threaded one opens again with all the bits). Jobs use JS0 (fragment) and JS1 (everything else),
 * so the two slots' done bits (0, 1) and error bits (16, 17) are opened.
 */
#define MALI_JOB_MASK           ((1u << 0) | (1u << 1) | (1u << 16) | (1u << 17))
#define MALI_IRQ_SPIN_US        20u             /* (two delays of 10 us before the first sleep) */
#define MALI_IRQ_WATCH_US       200u            /* (a lost interrupt is found by this timer, not a 50 us nap) */
#define MALI_IRQ_MISSES         64u             /* (jobs in a row done with no interrupt: poll again) */
static uint32_t p1279_irq_auto,p1279_irq_state; /* 0 manual/off,1 probation,2 observed,3 retired */
static uint64_t p1279_wait0,p1279_late0;
static uint32_t p11_dma_uncertain,p11_hash_policy;
static bool p11_profile;
static unsigned p14_gpu_floor_suppressed,p14_gpu_last_floor;
static uint64_t p14_gpu_suppressed_windows;
static uint32_t p1279_hash_mode; /* 0 legacy,2 full-range hash4 */
static uint32_t mali_irq;                       /* boot-arg mali_irq=1 */
static bool mali_irq_attached;
static uint32_t mali_irq_armed;                 /* (a job is in flight and waits on mali_wait_event) */
static uint64_t mali_irq_count;                 /* (the handler's: one per completion it woke) */
static uint64_t mali_irq_empty;                 /* (a line with nothing set, or no waiter) */
static uint64_t mali_irq_waits;                 /* (jobs finished after an interrupt) */
static uint64_t mali_irq_late;                  /* (jobs finished by the poll first) */
static uint64_t mali_irq_fallbacks;
static uint32_t mali_irq_missing;               /* (in a row, for the fallback) */
static uint64_t p1278_spins_total,p1278_naps_total,p1278_irq_fallback_total,p1278_irq_arm_fail;
static uint64_t mali_spin_rounds, mali_naps;    /* (instrumentation: the poll's 10 us rounds and sleeps) */
static bool mali_irq_arm(void);                 /* (mali_job_lock held, G3D on: clear, unmask, attach) */
static void mali_irq_off(void);                 /* (mali_job_lock held: detach, then clear if the G3D is on) */
static void mali_job_interrupt(void *context, uint32_t intid);
/*
 * The supply, through ACPM (hakios.exynos_acpm.c): BUCK6 (vdd_g3d). Only B6OUT is written, never above 0x68 (950 mV,
 * the regulator's maximum in the phone's device tree), and it is read back. B6CTRL is read for the log. The rail is put
 * back as found when this driver switches the domain off again. mali_acpm=0 does none of this.
 */
#define B6CTRL                  0x2a            /* [7:6]: 11 always on, 10 the G3D power pin's (g3d_en), 00 off */
#define B6OUT                   0x2b            /* 300 mV + 6.25 mV a step */
#define B6OUT_950MV             0x68
#define B6OUT_MOST              0x68
#define RAIL_SETTLE_US          200
#define RAIL_TRIES              10              /* 100 ms apart: ACPM may not answer early in boot */
static uint32_t mali_acpm = 1;
static bool acpm_ok, rail_changed, b6out_known;  /* b6out_known: B6OUT was read before it was written */
static uint8_t b6out_found;

SYSCTL_UINT(_kern_hakios, OID_AUTO, mali, CTLFLAG_RD | CTLFLAG_LOCKED, &reached, 0,
    "how far the Mali came up: 9 is the GPU there for programs (drivers/gpu/mali/hakios.mali.c)");
/*
 * What a user program reports about the GPU (written by userland/src/mali_test.c). Also logged once a minute, so it
 * survives in the kept end of the log.
 */
static uint32_t user_said;
SYSCTL_UINT(_kern_hakios, OID_AUTO, mali_user, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, &user_said, 0,
    "what user space found: 1 a job ran, 2 no service, 3 no client, 4 no buffer, 5 no mapping, 6 the job did nothing");

/*
 * kern.hakios.say: a line from a program, into the kernel's log (a job's own output is kept nowhere):
 * sysctlbyname("kern.hakios.say", NULL, NULL, line, strlen(line)).
 */
#define KEPT_LINES 96
static char kept_lines[KEPT_LINES][200];
static uint32_t kept_next;
static LCK_GRP_DECLARE(kept_lock_group, "hakios-said");
static LCK_MTX_DECLARE(kept_lock, &kept_lock_group);

/* A line from the kernel itself, kept and said again every minute as kern.hakios.say's "!" ones are. */
void
hakios_keep(const char *format, ...)
{
	char line[200];
	va_list ap;

	va_start(ap, format);
	vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	printf("%s\n", line);
	lck_mtx_lock(&kept_lock);
	strlcpy(kept_lines[kept_next % KEPT_LINES], line, sizeof(kept_lines[0]));
	kept_next++;
	lck_mtx_unlock(&kept_lock);
}

static int
say_line(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	char line[512];
	size_t length = req->newlen;

	if (req->newptr == USER_ADDR_NULL) {
		return 0;
	}
	if (length > sizeof(line) - 1) {
		length = sizeof(line) - 1;
	}
	if (SYSCTL_IN(req, line, length) != 0) {
		return EINVAL;
	}
	line[length] = 0;
	printf("%s%s", line, length != 0 && line[length - 1] == '\n' ? "" : "\n");
	if (line[0] == '!') {                   /* kept, and said again every minute (mali_thread) */
		lck_mtx_lock(&kept_lock);
		strlcpy(kept_lines[kept_next % KEPT_LINES], line + 1, sizeof(kept_lines[0]));
		kept_next++;
		lck_mtx_unlock(&kept_lock);
	}
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, say, CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    say_line, "A", "");

/*
 * gl_test's result: who drew it (1 the Mali, 2 the processor) times 1000, plus the share of the picture inside the
 * triangle in percent; and the middle pixel, red in the low byte.
 */
static uint32_t gl_said, gl_middle;
/*
 * sysctl kern.hakios.bind_cpu=N: the calling thread runs on logical processor N from now on (-1: on any). The
 * scheduler of this kernel does not tell big cores from small ones. On the X6826B, CoreAnimation's render thread spent
 * 14 to 18 ms a frame unbound. The Metal driver binds its render thread and its worker to the big cores.
 */
extern void *cpu_to_processor(int cpu);
extern void *thread_bind(void *processor);
/* thread_block is declared by <kern/sched_prim.h>. */
extern unsigned int real_ncpus;

static int
bind_cpu(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int cpu = -1, error;

	error = SYSCTL_IN(req, &cpu, sizeof(cpu));
	if (error != 0 || req->newptr == USER_ADDR_NULL) {
		return error;
	}
	if (cpu >= (int)real_ncpus) {
		return EINVAL;
	}
	(void)thread_bind(cpu < 0 ? NULL : cpu_to_processor(cpu));
	(void)thread_block(THREAD_CONTINUE_NULL); /* yield, so the new binding takes effect now */
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, bind_cpu, CTLTYPE_INT | CTLFLAG_WR | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    bind_cpu, "I", "bind the calling thread to a logical processor");

SYSCTL_UINT(_kern_hakios, OID_AUTO, mali_gl, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, &gl_said, 0, "");
SYSCTL_UINT(_kern_hakios, OID_AUTO, mali_gl_middle, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, &gl_middle, 0, "");
SYSCTL_UINT(_kern_hakios, OID_AUTO, mali_id, CTLFLAG_RD | CTLFLAG_LOCKED, &gpu_id, 0, "GPU_ID");

static inline uint32_t
rd(vm_offset_t base, uint32_t at)
{
	return *(volatile uint32_t *)(base + at);
}

static inline void
wr(vm_offset_t base, uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)(base + at) = value;
	__asm__ volatile ("dsb sy");
}

/* The G3D low-power registers of g3d_off(): saved before it writes them, put back before the GPU is touched again. */
static void
g3d_lpm_save(void)
{
	if (pmu == 0) {
		return;
	}
	for (unsigned i = 0; i < sizeof(g3d_lpm) / sizeof(g3d_lpm[0]); i++) {
		g3d_lpm_was[i] = rd(pmu, g3d_lpm[i].at);
	}
	g3d_lpm_saved = true;
}

static void
g3d_lpm_restore(void)
{
	if (pmu == 0 || !g3d_lpm_saved) {
		return;
	}
	for (unsigned i = 0; i < sizeof(g3d_lpm) / sizeof(g3d_lpm[0]); i++) {
		uint32_t now = rd(pmu, g3d_lpm[i].at);

		wr(pmu, g3d_lpm[i].at, (now & ~g3d_lpm[i].mask) | (g3d_lpm_was[i] & g3d_lpm[i].mask));
	}
	g3d_lpm_saved = false;
	say("mali: g3d_sleep: the G3D's low-power PMU settings are back as they were\n");
}

/* Until (register & mask) == want, for at most `us` microseconds by the clock (delay() may sleep far longer than asked). */
static bool
wait_for(vm_offset_t base, uint32_t at, uint32_t mask, uint32_t want, uint32_t us)
{
	uint64_t deadline;

	nanoseconds_to_absolutetime((uint64_t)us * NSEC_PER_USEC, &deadline);
	deadline += mach_absolute_time();
	while ((rd(base, at) & mask) != want) {
		if (mach_absolute_time() >= deadline) {
			return (rd(base, at) & mask) == want;
		}
	}
	return true;
}

/* `us` microseconds, by the clock */
static void
pause_us(uint32_t us)
{
	uint64_t deadline;

	nanoseconds_to_absolutetime((uint64_t)us * NSEC_PER_USEC, &deadline);
	deadline += mach_absolute_time();
	while (mach_absolute_time() < deadline) {
	}
}

/*
 * The GPU's registers are at 0x17500000 (0x5000 bytes; the device tree's mali@17500000). A Bifrost GPU needs no
 * firmware. GPU_ID >> 16 reads 0x6221 on this phone: architecture 6.2, product 1, the G72. Interrupts are SPI 282 (job),
 * 281 (MMU) and 283 (GPU), GIC INTIDs 314, 313 and 315 on the GIC-400. The JOB one can be used (mali_irq=1); the other
 * two are not used and the driver polls.
 * Coherency is none. The GPU does not look into the processors' caches, so the CPU cleans its cache around what the
 * GPU reads and writes in kernel memory (job pages, page tables). Program buffers are write-combined.
 */

/* The register offsets and bit names are panfrost's. */

#define GPU_ID              0x000
#define GPU_L2_FEATURES     0x004
#define GPU_CORE_FEATURES   0x008
#define GPU_TILER_FEATURES  0x00c
#define GPU_MEM_FEATURES    0x010
#define GPU_MMU_FEATURES    0x014       /* [7:0] bits of GPU address, [15:8] bits of physical address */
#define GPU_AS_PRESENT      0x018
#define GPU_JS_PRESENT      0x01c
#define GPU_INT_RAWSTAT     0x020
#define GPU_INT_CLEAR       0x024
#define GPU_INT_MASK        0x028
#define GPU_CMD             0x030
#define THREAD_MAX_THREADS  0x0a0
#define SHADER_PRESENT      0x100
#define SHADER_PRESENT_HI   0x104
#define TILER_PRESENT       0x110
#define L2_PRESENT          0x120
#define SHADER_READY        0x140
#define TILER_READY         0x150
#define L2_READY            0x160
#define SHADER_PWRON        0x180
#define TILER_PWRON         0x190
#define L2_PWRON            0x1a0
#define COHERENCY_FEATURES  0x300
#define COHERENCY_ENABLE    0x304
#define COHERENCY_NONE      31u
#define THREAD_TLS_ALLOC    0x310
#define IRQ_RESET_COMPLETED (1u << 8)
#define GPU_CMD_SOFT_RESET  1u
#define GPU_CMD_HARD_RESET  2u
#define GPU_JM_CONFIG       0xf00
#define GPU_SHADER_CONFIG   0xf04
#define GPU_TILER_CONFIG    0xf08
#define GPU_L2_MMU_CONFIG   0xf0c
#define L2_MMU_LIMIT_EXTERNAL (0xfu << 24)    /* outstanding external reads [25:24], writes [27:26]: 0, no limit */
#define RESET_WAIT_US       100000
#define CORES_WAIT_US       50000

#define JOB_INT_RAWSTAT     0x1000
#define JOB_INT_CLEAR       0x1004
#define JOB_INT_MASK        0x1008
#define JS1                 0x1880      /* job slot 1, where compute-like jobs go */
#define JS_STATUS           0x24
#define JS_HEAD_NEXT_LO     0x40
#define JS_HEAD_NEXT_HI     0x44
#define JS_AFFINITY_NEXT_LO 0x50
#define JS_AFFINITY_NEXT_HI 0x54
#define JS_CONFIG_NEXT      0x58
#define JS_COMMAND_NEXT     0x60
#define JS_CONFIG           ((3u << 8) | (3u << 12) | (8u << 16))  /* AS 0, caches flushed both ends */

#define AS0                 0x2400
#define AS_TRANSTAB_LO      0x00
#define AS_TRANSTAB_HI      0x04
#define AS_MEMATTR_LO       0x08
#define AS_MEMATTR_HI       0x0c
#define AS_COMMAND          0x18
#define AS_FAULTSTATUS      0x1c
#define AS_STATUS           0x28
#define AS_ACTIVE           1u
#define AS_WAIT_US          50000
#define AS_TRANSCFG_LO      0x30
#define AS_TRANSCFG_HI      0x34

/*
 * A reset as Linux panfrost makes it (panfrost_gpu_soft_reset(), panfrost_gpu_init_quirks()): interrupts masked, the
 * reset's own interrupt cleared, a soft reset, and a hard one (GPU_CMD = 2) if that does not finish. Afterwards two
 * settings are written again, since a reset clears them: COHERENCY_ENABLE = none, and, as panfrost does on a G72,
 * the L2_MMU_CONFIG limits on outstanding external reads and writes cleared. False if no reset finished.
 */
static bool
gpu_reset(void)
{
	wr(mali, GPU_INT_MASK, 0);
	wr(mali, GPU_INT_CLEAR, IRQ_RESET_COMPLETED);
	wr(mali, GPU_CMD, GPU_CMD_SOFT_RESET);
	if (!wait_for(mali, GPU_INT_RAWSTAT, IRQ_RESET_COMPLETED, IRQ_RESET_COMPLETED, RESET_WAIT_US)) {
		say("mali: the soft reset did not finish (GPU_INT_RAWSTAT %#x): a hard reset\n", rd(mali, GPU_INT_RAWSTAT));
		wr(mali, GPU_CMD, GPU_CMD_HARD_RESET);
		if (!wait_for(mali, GPU_INT_RAWSTAT, IRQ_RESET_COMPLETED, IRQ_RESET_COMPLETED, RESET_WAIT_US)) {
			return false;
		}
	}
	wr(mali, GPU_INT_CLEAR, 0xffffffffu);
	wr(mali, COHERENCY_ENABLE, COHERENCY_NONE);
	wr(mali, GPU_L2_MMU_CONFIG, rd(mali, GPU_L2_MMU_CONFIG) & ~L2_MMU_LIMIT_EXTERNAL);
	return true;
}

/*
 * The cores, powered in panfrost's order (panfrost_gpu_power_on()): the L2 first, then the shader cores, then the
 * tiler, each waited for. False, and which one, if one did not come up.
 */
static bool
gpu_cores_on(const char **which)
{
	uint32_t tiler = rd(mali, TILER_PRESENT);

	wr(mali, L2_PWRON, l2_mask);
	if (!wait_for(mali, L2_READY, l2_mask, l2_mask, CORES_WAIT_US)) {
		*which = "the L2";
		return false;
	}
	wr(mali, SHADER_PWRON, shader_mask);
	if (!wait_for(mali, SHADER_READY, shader_mask, shader_mask, CORES_WAIT_US)) {
		*which = "the shader cores";
		return false;
	}
	wr(mali, TILER_PWRON, tiler);
	if (!wait_for(mali, TILER_READY, tiler, tiler, CORES_WAIT_US)) {
		*which = "the tiler";
		return false;
	}
	return true;
}

/*
 * The smallest job there is, in a page of the kernel's own: a job header that says "write value", and its payload:
 * where to write, what kind of value (a 32-bit immediate), and the value. The target is the same page, 0x800 further
 * on. `gpu` is the address the GPU knows the page by: its physical address in identity mode, or wherever the page
 * tables map it. The processor's caches are cleaned on both sides, since the GPU does not look into them.
 */
static bool
run_write_job(vm_offset_t page, uint64_t gpu, const char *what)
{
	volatile uint32_t *job = (volatile uint32_t *)page, *target = (volatile uint32_t *)(page + 0x800);
	bool ok;

	bzero((void *)page, PAGE_SIZE);
	job[4] = (2u << 1) | 1u | (1u << 16);   /* write value; 64-bit pointers; job index 1 */
	job[8] = (uint32_t)(gpu + 0x800);
	job[9] = (uint32_t)((gpu + 0x800) >> 32);
	job[10] = 6;                            /* a 32-bit immediate */
	job[12] = 0xc0ffee01u;
	FlushPoC_DcacheRegion(page, PAGE_SIZE);

	wr(mali, JOB_INT_MASK, 0);
	wr(mali, JOB_INT_CLEAR, 0xffffffffu);
	wr(mali, JS1 + JS_HEAD_NEXT_LO, (uint32_t)gpu);
	wr(mali, JS1 + JS_HEAD_NEXT_HI, (uint32_t)(gpu >> 32));
	wr(mali, JS1 + JS_AFFINITY_NEXT_LO, shader_mask);
	wr(mali, JS1 + JS_AFFINITY_NEXT_HI, 0);
	wr(mali, JS1 + JS_CONFIG_NEXT, JS_CONFIG);
	wr(mali, JS1 + JS_COMMAND_NEXT, 1);     /* start */
	(void)wait_for(mali, JOB_INT_RAWSTAT, (1u << 1) | (1u << 17), 1u << 1, 100000);

	FlushPoC_DcacheRegion(page, PAGE_SIZE);
	ok = *target == 0xc0ffee01u;
	say("mali: %u: %s: interrupts %#x, slot status %#x, MMU fault %#x, job status %#x, the word %#x%s\n", step, what,
	    rd(mali, JOB_INT_RAWSTAT), rd(mali, JS1 + JS_STATUS), rd(mali, AS0 + AS_FAULTSTATUS), job[0], *target,
	    ok ? " -- the GPU ran it" : " -- NOT WRITTEN");
	wr(mali, JOB_INT_CLEAR, 0xffffffffu);
	return ok;
}

static bool
as0_update(uint64_t transtab, uint32_t transcfg)
{
	if(!wait_for(mali, AS0 + AS_STATUS, AS_ACTIVE, 0, AS_WAIT_US))return false;   /* no command while one runs (panfrost) */
	wr(mali, AS0 + AS_TRANSTAB_LO, (uint32_t)transtab);
	wr(mali, AS0 + AS_TRANSTAB_HI, (uint32_t)(transtab >> 32));
	wr(mali, AS0 + AS_TRANSCFG_LO, transcfg);
	wr(mali, AS0 + AS_TRANSCFG_HI, 0);
	wr(mali, AS0 + AS_MEMATTR_LO, 0x88888888u);     /* every attribute: write-back, the GPU's own caches */
	wr(mali, AS0 + AS_MEMATTR_HI, 0x88888888u);
	wr(mali, AS0 + AS_COMMAND, 1);                  /* update */
	return wait_for(mali, AS0 + AS_STATUS, AS_ACTIVE, 0, AS_WAIT_US);
}

/*
 * Page tables in the format Linux panfrost uses for Bifrost: AArch64 stage-1 tables with 4 KB pages (AS_TRANSCFG
 * mode 6). They translate 35 bits of GPU address in three levels: pt_top is indexed by bits 34..30, the next table by
 * 29..21, the last by 20..12. An entry holds the page's address, the access flag, inner shareable, read/write (AP 01),
 * memory attribute 0, and low bits 11 ("page").
 *
 * Where the walk starts. The G52 had 35 bits of GPU address, so INA_BITS (AS_TRANSCFG [10:6]) is 55 - 35 = 20 and the
 * walk starts at pt_top. The G72 is expected to have 48 bits. Both Linux drivers walk four levels from level 0 on such
 * a GPU: Samsung's kbase always, and panfrost with INA_BITS = 55 - 48. Nothing shows that a G72 honours INA_BITS = 20
 * with a walk from level 1. So on a GPU of more than 39 bits, the tables get a level 0 as well: one more page (pt_root),
 * whose entry 0 points at pt_top. Every GPU address here is below 2^35, so its other entries stay empty. AS_TRANSTAB
 * points at pt_root and INA_BITS = 55 - the GPU's bits. pt_transtab is what AS_TRANSTAB holds in either case.
 */
#define PTE_TABLE           3ull
#define PTE_PAGE            3ull
#define PTE_AF              (1ull << 10)
#define PTE_SH_INNER        (3ull << 8)
#define PTE_AP_RW           (1ull << 6)
#define PTE_AP_RO           (3ull << 6)         /* read only: a write is a permission fault (hakios_mali_map_read_only) */
#define PTE_ADDRESS         0x0000fffffffff000ull
#define GPU_VA_BITS         35u
#define GPU_PA_BITS_NEEDED  36u         /* the S9's memory: 0x80000000-0xFFFFFFFF and 0x880000000-0x8FFFFFFFF */
#define TRANSCFG_AARCH64    6u                          /* [3:0]: AArch64 tables, 4 KB pages (2 is identity) */
#define TRANSCFG_INA(bits)  ((55u - (bits)) << 6)       /* [10:6]: 55 - the bits of input address */
#define TRANSCFG_WALK_WB    ((2u << 24) | (1u << 30))   /* the walk's reads write-back, read-allocate (kbase's) */
#define TRANSCFG_WALK_NC    (1u << 24)                  /* ... not cached */
#define PT_FOUR_LEVELS_BITS 40u                         /* from here on, a GPU's walk is given level 0 as well */
/*
 * Boot-arg mali_fastmap (1 unless =0). The GPU walks its tables uncached, so an entry the processor wrote and cleaned
 * is what the next walk reads. A newly entered buffer then needs no MMU command, because an empty entry is one no TLB
 * holds. Before this, each new buffer was an UPDATE of address space 0 plus a wait: 2.4 ms a buffer, about 320 buffers
 * every five seconds in the window server. Removing a buffer still updates.
 */
static int mali_fastmap = 1;

static uint64_t *pt_top, *pt_root;      /* pt_root: level 0, on a GPU of more than 39 bits (above) */
static uint64_t pt_top_phys, pt_root_phys, pt_transtab;
static uint32_t pt_gpu_bits = GPU_VA_BITS;  /* the GPU's own, from step 4 (48 at most is used) */

static inline bool
pt_four_levels(void)
{
	return pt_gpu_bits >= PT_FOUR_LEVELS_BITS;
}

/* AS_TRANSCFG for the tables: AArch64, 4 KB pages, the input bits the walk starts from, how it reads */
static inline uint32_t
pt_transcfg(void)
{
	return TRANSCFG_AARCH64 | TRANSCFG_INA(pt_four_levels() ? pt_gpu_bits : GPU_VA_BITS) |
	       (mali_fastmap ? TRANSCFG_WALK_NC : TRANSCFG_WALK_WB);
}
static uint32_t pt_refused;             /* addresses not taken into, or not followed through, the tables */

/*
 * The kernel's address of the table an entry points to. NULL for an empty entry, and for an address that is not memory
 * the kernel manages (reported the first few times). The check comes before phystokv(), which panics on an address
 * outside kernel memory, and before the cache is cleaned over the table. PixOS on another phone panicked cleaning the
 * cache over an unchecked address. All tables are the kernel's own pages, so this should not refuse. If it does, an
 * entry was overwritten.
 */
static uint64_t *
table_of(uint64_t entry)
{
	uint64_t phys = entry & PTE_ADDRESS;

	if (!(entry & 1)) {
		return NULL;
	}
	if (phys == 0 || !pmap_valid_address(phys)) {
		if (pt_refused++ < 4) {
			printf("mali: a table entry %#llx points outside the kernel's memory: not followed\n", entry);
		}
		return NULL;
	}
	return (uint64_t *)phystokv(phys);
}

static uint64_t *
pt_page(uint64_t *phys)
{
	vm_offset_t page = 0;

	if (kmem_alloc(kernel_map, &page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		return NULL;
	}
	*phys = kvtophys(page);
	if (*phys == 0 || !pmap_valid_address(*phys)) {
		kmem_free(kernel_map, page, PAGE_SIZE);
		return NULL;
	}
	FlushPoC_DcacheRegion(page, PAGE_SIZE);  /* its zeroes in memory, where the GPU's walk reads them */
	return (uint64_t *)page;
}

/* The table below `entry`, made if there is none yet. */
static uint64_t *
pt_below(uint64_t *entry)
{
	uint64_t phys;
	uint64_t *table;

	if (*entry & 1) {
		return table_of(*entry);
	}
	table = pt_page(&phys);
	if (table == NULL) {
		return NULL;
	}
	*entry = phys | PTE_TABLE;
	FlushPoC_DcacheRegion((vm_offset_t)entry, sizeof(*entry));
	return table;
}

/* One 4 KB page of physical memory at GPU address `gpu`, read only unless `writable` (with the lock held, or before
 * anyone else runs). */
static bool
map_page_entry(uint64_t gpu, uint64_t phys, bool writable, bool managed_only, uint64_t **written)
{
	uint64_t *middle, *bottom, *entry;

	if (gpu >= (1ull << GPU_VA_BITS)) {
		return false;
	}
    // Private createBO already requires kernel-managed memory. Validate
    // exactly once here; never admit either carved import exception.
    if (managed_only) {
        if (!phys || !pmap_valid_address(phys)) return false;
    } else if (phys == 0 || (!pmap_valid_address(phys) && !hakios_scanout_carved(phys) && !hakios_mfc_carved(phys))) {
		/*
		 * The GPU is given memory the kernel manages and nothing else (not a register block, not firmware memory),
		 * except the DPU's scan-out pool, where the display surfaces the window server draws into are.
		 */
		if (pt_refused++ < 4) {
			printf("mali: physical address %#llx is not memory the kernel manages: not entered at %#llx\n", (unsigned long long)phys, (unsigned long long)gpu);
		}
		return false;
	}
	if (pt_top == NULL && (pt_top = pt_page(&pt_top_phys)) == NULL) {
		return false;
	}
	if (pt_four_levels() && pt_root == NULL) {
		/* level 0 above it: entry 0 covers GPU addresses 0 to 2^39, and every one here is below 2^35 */
		if ((pt_root = pt_page(&pt_root_phys)) == NULL) {
			return false;
		}
		pt_root[0] = pt_top_phys | PTE_TABLE;
		FlushPoC_DcacheRegion((vm_offset_t)pt_root, sizeof(pt_root[0]));
	}
	pt_transtab = pt_root != NULL ? pt_root_phys : pt_top_phys;
	if ((middle = pt_below(&pt_top[(gpu >> 30) & 31])) == NULL || (bottom = pt_below(&middle[(gpu >> 21) & 511])) == NULL) {
		return false;
	}
	entry = &bottom[(gpu >> 12) & 511];
	*entry = (phys & PTE_ADDRESS) | PTE_AF | PTE_SH_INNER | (writable ? PTE_AP_RW : PTE_AP_RO) | PTE_PAGE;
    *written=entry;
	return true;
}
static bool
map_page_as(uint64_t gpu,uint64_t phys,bool writable)
{
    uint64_t *entry=NULL;
    if(!map_page_entry(gpu,phys,writable,false,&entry))return false;
    FlushPoC_DcacheRegion((vm_offset_t)entry,sizeof(*entry));
    return true;
}

static bool
map_page(uint64_t gpu, uint64_t phys)
{
	return map_page_as(gpu, phys, true);
}

/* The entries of `size` bytes from GPU address `gpu` emptied, as far as there are tables (with the lock held). */
static void
unmap_pages(uint64_t gpu, uint64_t size)
{
	if (pt_top == NULL) {
		return;
	}
	for (uint64_t at = gpu; at < gpu + size; at += 4096) {        /* the GPU's pages, not the kernel's 16 KB */
		uint64_t *table = table_of(pt_top[(at >> 30) & 31]), *entry;

		if (table == NULL) {
			continue;
		}
		table = table_of(table[(at >> 21) & 511]);
		if (table == NULL) {
			continue;
		}
		entry = &table[(at >> 12) & 511];
		*entry = 0;
		FlushPoC_DcacheRegion((vm_offset_t)entry, sizeof(*entry));
	}
}

/* P1574: same leaf entries and PoC visibility, one flush per bounded
 * contiguous PTE span. Caller holds job + MMU locks. Never cross a leaf. */
static void
p1574_unmap_private_pages(uint64_t gpu,uint64_t size,uint64_t stats[2])
{
    if(!pt_top)return;
    while(size){
        unsigned index=(gpu>>12)&511u;
        uint64_t pages=size/4096u;
        if(pages>16u)pages=16u;
        if(pages>512u-index)pages=512u-index;
        uint64_t *middle=table_of(pt_top[(gpu>>30)&31u]);
        uint64_t *bottom=middle?table_of(middle[(gpu>>21)&511u]):NULL;
        if(bottom){
            for(unsigned i=0;i<pages;i++)bottom[index+i]=0;
            FlushPoC_DcacheRegion((vm_offset_t)&bottom[index],pages*sizeof(*bottom));
            stats[0]+=pages;stats[1]++;
        }
        gpu+=pages*4096u;size-=pages*4096u;
    }
}

/* PLL_G3D as it is, said; its PLL_CON0 back. */
static uint32_t
pll_say(const char *when)
{
	uint32_t con0 = rd(cmu_g3d, PLL_CON0);
	uint32_t m = (con0 >> 16) & 0x3ff, p = (con0 >> 8) & 0x3f, s = con0 & 7;
	uint32_t khz = p != 0 ? (uint32_t)(PLL_FIN_KHZ * m / ((uint64_t)p << s)) : 0;

	say("mali: %u: PLL_G3D %s: PLL_CON0 %#x: M %u, P %u, S %u, %u.%03u MHz from 26 MHz; %s, %s; the G3D on %s%s; "
	    "PLL_CON2 %#x\n", step, when, con0, m, p, s, khz / 1000, khz % 1000, (con0 & PLL_ENABLE) ? "enabled" :
	    "not enabled", (con0 & PLL_STABLE) ? "stable" : "NOT STABLE", (con0 & MUX_SEL) ? "the PLL" : "the oscillator",
	    (con0 & MUX_BUSY) ? " (the mux still moving)" : "", rd(cmu_g3d, PLL_CON2));
	return con0;
}

static bool
pll_is(const struct g3d_rate *r)
{
	uint32_t con0 = rd(cmu_g3d, PLL_CON0);

	return ((con0 >> 16) & 0x3ff) == r->m && ((con0 >> 8) & 0x3f) == r->p && (con0 & 7) == r->s &&
	       (con0 & (PLL_ENABLE | PLL_STABLE | MUX_SEL)) == (PLL_ENABLE | PLL_STABLE | MUX_SEL);
}

/*
 * PLL_G3D to rate `r`, in the order the S9+ port uses (s9p-g3d.c). PLL_CON2 = 0x30000003 (S-Boot's 0x10000001 keeps the
 * PLL from locking), then the lock time. The G3D moves to the oscillator and the mux is waited for. The PLL is stopped
 * and its dividers cleared, M/P/S set, then ENABLE. STABLE is waited for, and the G3D moves back to the PLL with the mux
 * waited for. On failure the PLL is put back as it was found.
 */
static bool
pll_switch(const struct g3d_rate *r)
{
	uint32_t old_con0 = rd(cmu_g3d, PLL_CON0), old_locktime = rd(cmu_g3d, PLL_LOCKTIME), v;
	const char *failed;

	if (!pll_quiet) {
		say("mali: %u: PLL_G3D to %u MHz (M %u, P %u, S %u): PLL_CON2 = %#x, PLL_LOCKTIME = %u, the G3D on the "
		    "oscillator, the PLL relocked, the G3D back on it\n", step, r->mhz, r->m, r->p, r->s, PLL_CON2_LOCK,
		    r->p * PLL_LOCK_FACTOR);
	}
	wr(cmu_g3d, PLL_CON2, PLL_CON2_LOCK);
	wr(cmu_g3d, PLL_LOCKTIME, r->p * PLL_LOCK_FACTOR);
	wr(cmu_g3d, PLL_CON0, rd(cmu_g3d, PLL_CON0) & ~MUX_SEL);
	if (!wait_for(cmu_g3d, PLL_CON0, MUX_BUSY, 0, MUX_BUSY_US)) {
		failed = "the mux did not move to the oscillator";
		goto restore;
	}
	v = rd(cmu_g3d, PLL_CON0) & ~(PLL_ENABLE | PLL_PMS);
	wr(cmu_g3d, PLL_CON0, v);
	v |= r->m << 16 | r->p << 8 | r->s;
	wr(cmu_g3d, PLL_CON0, v);
	wr(cmu_g3d, PLL_CON0, v | PLL_ENABLE);
	if (!wait_for(cmu_g3d, PLL_CON0, PLL_STABLE, PLL_STABLE, PLL_STABLE_US)) {
		failed = "the PLL did not lock";
		goto restore;
	}
	wr(cmu_g3d, PLL_CON0, rd(cmu_g3d, PLL_CON0) | MUX_SEL);
	if (!wait_for(cmu_g3d, PLL_CON0, MUX_BUSY, 0, MUX_BUSY_US) || !pll_is(r)) {
		failed = "the mux did not move back to the PLL";
		goto restore;
	}
	if (!pll_quiet) {
		(void)pll_say("switched");
	}
	return true;

restore:
	(void)pll_say(failed);
	say("mali: %u: %s: PLL_G3D put back as it was found (PLL_CON0 %#x)\n", step, failed, old_con0);
	wr(cmu_g3d, PLL_CON0, rd(cmu_g3d, PLL_CON0) & ~MUX_SEL);
	if (wait_for(cmu_g3d, PLL_CON0, MUX_BUSY, 0, MUX_BUSY_US)) {
		wr(cmu_g3d, PLL_CON0, rd(cmu_g3d, PLL_CON0) & ~PLL_ENABLE);
		wr(cmu_g3d, PLL_LOCKTIME, old_locktime);
		wr(cmu_g3d, PLL_CON0, old_con0 & ~MUX_SEL);
		if (!(old_con0 & PLL_ENABLE) || wait_for(cmu_g3d, PLL_CON0, PLL_STABLE, PLL_STABLE, PLL_STABLE_US)) {
			wr(cmu_g3d, PLL_CON0, old_con0);
			(void)wait_for(cmu_g3d, PLL_CON0, MUX_BUSY, 0, MUX_BUSY_US);
		}
	}
	(void)pll_say("put back");
	return false;
}

/* The rail's voltage, said; its B6OUT in `out`. False if ACPM did not answer. */
static bool
rail_read(const char *when, uint8_t *out)
{
	uint8_t ctrl = 0, vsel = 0;
    p12_rail_valid=0;
	int error = hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, B6CTRL, &ctrl);

	if (error == 0) {
		error = hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, B6OUT, &vsel);
	}
	if (error != 0) {
		say("mali: %u: ACPM: BUCK6 (vdd_g3d) %s: NOT READ, error %d\n", step, when, error);
		return false;
	}
	say("mali: %u: ACPM: BUCK6 (vdd_g3d) %s: B6CTRL %#x ([7:6] = %u: %s), B6OUT %#x = %u mV\n", step, when, ctrl,
	    (ctrl >> 6) & 3, (ctrl >> 6) == 3 ? "always on" : (ctrl >> 6) == 2 ? "the G3D power pin's" : (ctrl >> 6) == 1 ?
	    "on in standby" : "OFF", vsel, 300 + vsel * 25 / 4);
	*out = vsel;
    p12_rail_vsel=vsel;p12_rail_at=mach_absolute_time();p12_rail_valid=1;
	return true;
}

/*
 * B6OUT = `vsel`, read back. This is the only PMIC register the driver writes, and never above 950 mV. Tried
 * RAIL_TRIES times, 100 ms apart, since the S9+ port found ACPM not answering early in boot.
 */
static bool
rail_set(uint8_t vsel)
{
	uint8_t now = 0;
    p12_rail_valid=0;

	if (vsel > B6OUT_MOST) {
		return false;
	}
	for (int attempt = 1; attempt <= RAIL_TRIES; attempt++) {
		int error = hakios_acpm_pmic_write(HAKIOS_ACPM_PMIC_PMIC, B6OUT, vsel);

		if (error == 0) {
			error = hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, B6OUT, &now);
		}
		if (error == 0 && now == vsel) {
			pause_us(RAIL_SETTLE_US);
            p12_rail_vsel=now;p12_rail_at=mach_absolute_time();p12_rail_valid=1;
			return true;
		}
		say("mali: %u: ACPM: B6OUT = %#x, attempt %d of %d: %s %#x\n", step, vsel, attempt, RAIL_TRIES,
		    error ? "error" : "it reads", error ? (unsigned)error : now);
		delay_for_interval(100, NSEC_PER_MSEC);
	}
	return false;
}

/* One SMC to EL3 (through Carbon at EL2): x0 back. */
static uint64_t
smc(uint64_t function, uint64_t first, uint64_t second, uint64_t third)
{
	register uint64_t x0 __asm__("x0") = function;
	register uint64_t x1 __asm__("x1") = first;
	register uint64_t x2 __asm__("x2") = second;
	register uint64_t x3 __asm__("x3") = third;

	__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
            "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	return x0;
}

/* Forward declaration: the failed-PMU-OFF recovery must restore
 * TrustZone protection and CMU bus dividers before GPU MMIO. */
static bool step_dtzpc(void);

/* Faults latch until a verified restore or reboot. Never clear g3d_sleep
 * while the domain may be OFF: that would allow GPU MMIO without wake. */
static void
g3d_lab_trip(uint32_t fault)
{
	if (g3d_lab_fault == 0) {
		g3d_lab_fault = fault;
		say("g3d-lab: FAULT=%u latched; further automatic OFF transitions blocked\n", fault);
	}
}

/*
 * Power the G3D domain off again, undoing step 2. A GPU that answered is reset first, so nothing runs when the power
 * goes. If the protection cannot be saved, or the domain does not go off, it is switched on again and left on: a
 * half-off domain must not be read. BUCK6 is put back as found once the domain is off.
 */
static void
g3d_off(void)
{
	uint64_t answer;

	if (gpu_answered) {
        /* Boot failure cleanup and runtime gate both reach this helper.
         * A stale answered flag is not permission to reset an OFF block. */
        if(!p1272_power_present() || !g3d_lab_protection_ok){
            g3d_lab_trip(4);g3d_lab_gpu_safe=false;
            __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
            return;
        }
		say("mali: before the power goes: a reset\n");
		if (!gpu_reset()) {
			/* Fail closed: an incomplete reset is NOT safe to power gate.
			 * Keep the PMU on and let the operator roll back. */
			say("mali: g3d_lab: reset did not finish (GPU_INT_RAWSTAT %#x): power OFF REFUSED\n",
			    rd(mali, GPU_INT_RAWSTAT));
			g3d_lab_trip(1);
			g3d_lab_gpu_safe = false;
			return;
		}
		gpu_answered = false;
	}
	if ((rd(pmu, PMU_G3D_STATUS) & G3D_ON) != G3D_ON) {
		/* No save: the protection controller is inside the domain and cannot be saved without power. */
		say("mali: the G3D domain is not on (status %#x): no DTZPC save; its configuration [3:0] = 0\n",
		    rd(pmu, PMU_G3D_STATUS));
		wr(pmu, PMU_G3D_CONFIGURATION, rd(pmu, PMU_G3D_CONFIGURATION) & ~G3D_ON);
		(void)wait_for(pmu, PMU_G3D_STATUS, G3D_ON, 0, G3D_WAIT_US);
		goto clocks;
	}
	say("mali: switching the G3D domain off again, as it was found: first Samsung's low-power settings for it\n");
	g3d_lpm_save();
	for (unsigned i = 0; i < sizeof(g3d_lpm) / sizeof(g3d_lpm[0]); i++) {
		uint32_t was = rd(pmu, g3d_lpm[i].at);

		wr(pmu, g3d_lpm[i].at, (was & ~g3d_lpm[i].mask) | g3d_lpm[i].value);
		say("mali: PMU +%#x %s: %#x -> %#x\n", g3d_lpm[i].at, g3d_lpm[i].name, was, rd(pmu, g3d_lpm[i].at));
	}
	answer = smc(DTZPC_SMC, DTZPC_SAVE, DTZPC_G3D, 0);
	say("mali: SMC %#x (%u, %#x): the DTZPC save, returned %#llx\n", DTZPC_SMC, DTZPC_SAVE, DTZPC_G3D, answer);
	if ((uint32_t)answer == 0)
		g3d_lab_protection_ok = false; /* validated only after successful RESTORE */
	if ((uint32_t)answer != 0) {
		say("mali: the protection was not saved: the domain is left ON\n");
		g3d_lab_trip(2);
		g3d_lab_gpu_safe = false;
		g3d_lpm_restore();
		powered_here = false;
		return;
	}
	wr(pmu, PMU_G3D_CONFIGURATION, rd(pmu, PMU_G3D_CONFIGURATION) & ~G3D_ON);
	if (!wait_for(pmu, PMU_G3D_STATUS, G3D_ON, 0, G3D_WAIT_US)) {
		say("mali: the domain did not go off: status %#x after %u ms; switching it on again\n", rd(pmu, PMU_G3D_STATUS),
		    G3D_WAIT_US / 1000);
		g3d_lab_trip(3);
		g3d_lab_gpu_safe = false;
		wr(pmu, PMU_G3D_CONFIGURATION, rd(pmu, PMU_G3D_CONFIGURATION) | G3D_ON);
		if (wait_for(pmu, PMU_G3D_STATUS, G3D_ON, G3D_ON, G3D_WAIT_US)) {
			/* Also validate bus dividers, not just the TZ SMC return code. */
			powered_here = true;
			g3d_lab_protection_ok = step_dtzpc();
			say("mali: on again; the DTZPC/bus restore %s; domain ON, gpu_safe=%u\n",
			    g3d_lab_protection_ok ? "verified" : "FAILED", g3d_lab_protection_ok ? 1u : 0u);
		} else {
			say("mali: NOT ON AGAIN EITHER: status %#x; nothing of the G3D is to be touched\n", rd(pmu, PMU_G3D_STATUS));
		}
		g3d_lpm_restore();
		powered_here = false;
		return;
	}
clocks:
    /* A failed partial-domain OFF is not permission to remove its PLL
     * or lower BUCK6. This also covers boot cleanup. */
    if((rd(pmu,PMU_G3D_STATUS)&G3D_ON)!=0){
        g3d_lab_gpu_safe=false;g3d_lab_trip(3);
        __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
        return;
    }
	wr(cmu_g3d, MUX_G3D_USER, rd(cmu_g3d, MUX_G3D_USER) & ~MUX_SEL);
	wr(cmu_g3d, PLL_CON0, rd(cmu_g3d, PLL_CON0) & ~MUX_SEL);
	wr(cmu_g3d, PLL_CON2, PLL_CON2_OFF);
	say("mali: the G3D domain: configuration %#x, status %#x; CMU_G3D +0x100 %#x, PLL_CON0 %#x, PLL_CON2 %#x\n",
	    rd(pmu, PMU_G3D_CONFIGURATION), rd(pmu, PMU_G3D_STATUS), rd(cmu_g3d, MUX_G3D_USER), rd(cmu_g3d, PLL_CON0),
	    rd(cmu_g3d, PLL_CON2));
	if (rail_changed) {
		say("mali: BUCK6 back as it was found: B6OUT %#x (%u mV)\n", b6out_found, 300 + b6out_found * 25 / 4);
		if (b6out_found <= B6OUT_MOST && rail_set(b6out_found)) {
			rail_changed = false;
		} else {
			say("mali: B6OUT not put back (it reads otherwise, or ACPM did not answer)\n");
			if(p1277_dvs_live){p1277_dvs_failed=1;p1277_dvs_live=0;gov_dvs=false;g3d_lab_trip(5);}
		}
	}
	powered_here = false;
}

/*
 * The steps. mali=N runs the first N and stops; 0 or unset leaves the GPU alone. Each step says what it will touch
 * before it does. A step that does not find what it needs ends the sequence.
 *   1  reads   the PMU's G3D configuration and status; CMU_G3D's PLL, muxes and bus dividers; BUCK6 through ACPM.
 *              Nothing is written, and the GPU itself is not read: the rail is as S-Boot left it.
 *   2  writes  B6OUT = 950 mV, read back (or the sequence ends). PLL_G3D to the rate (mali_mhz). If the domain is
 *              off, then its power-on.
 *   3  asks    if step 2 switched the domain on: the DTZPC restore by SMC to EL3, then the bus dividers.
 *   4  reads   GPU_ID (must be a G72), MMU_FEATURES (at least 35 bits of GPU address, 36 of physical), the core masks.
 *   5  writes  a reset (soft, hard if that does not finish); COHERENCY_ENABLE = none; L2_MMU_CONFIG limits cleared.
 *   6  writes  the L2, the shader cores and the tiler powered up, each waited for.
 *   7  runs    one job, in identity mode (address space 0, no tables): it writes a word into memory.
 *   8  runs    the same job through the GPU's own page tables.
 *   9  serves  HakiosMali starts: programs can use the GPU.
 * sysctl kern.hakios.mali reports the last step done. 9 means the GPU is there for programs.
 */

/* 1: what the boot has left, read only; not the GPU itself. */
static bool
step_look(void)
{
	uint32_t status;

	say("mali: 1: mapping the PMU (%#lx), CMU_G3D (%#lx) and the GPU (%#lx); nothing is written in this step\n", PMU_PHYS,
	    CMU_G3D_PHYS, MALI_PHYS);
	pmu = ml_io_map(PMU_PHYS, PMU_SIZE);
	cmu_g3d = ml_io_map(CMU_G3D_PHYS, CMU_G3D_SIZE);
	mali = ml_io_map(MALI_PHYS, MALI_SIZE);
	if (pmu == 0 || cmu_g3d == 0 || mali == 0) {
		say("mali: 1: cannot map them\n");
		return false;
	}
	say("mali: 1: reading the PMU's G3D configuration (%#lx) and status (%#lx)\n", PMU_PHYS + PMU_G3D_CONFIGURATION,
	    PMU_PHYS + PMU_G3D_STATUS);
	status = rd(pmu, PMU_G3D_STATUS);
	say("mali: 1: G3D configuration %#x, status %#x: the domain is %s\n", rd(pmu, PMU_G3D_CONFIGURATION), status,
	    (status & G3D_ON) == G3D_ON ? "on" : (status & G3D_ON) == 0 ? "off" : "NEITHER ON NOR OFF");
	say("mali: 1: reading CMU_G3D (outside the domain: it answers with the domain off)\n");
	(void)pll_say("as found");
	say("mali: 1: CMU_G3D +0x100 %#x (the G3D on %s), MUX_CLK_G3D_BUSD %#x, DIV_CLK_G3D_BUSD %#x, DIV_CLK_G3D_BUSP %#x\n",
	    rd(cmu_g3d, MUX_G3D_USER), (rd(cmu_g3d, MUX_G3D_USER) & MUX_SEL) ? "CMU's clock" : "the oscillator",
	    rd(cmu_g3d, MUX_CLK_G3D_BUSD), rd(cmu_g3d, DIV_CLK_G3D_BUSD), rd(cmu_g3d, DIV_CLK_G3D_BUSP));
	say("mali: 1: the GPU's own registers are not read before step 2 has raised its supply (S-Boot's 260 MHz at 644 mV "
	    "hung the S9+'s SoC when its GPU was read and reset)\n");
	if (mali_acpm && (acpm_ok = hakios_acpm_init(say))) {
		b6out_known = rail_read("as found", &b6out_found);
	} else if (mali_acpm) {
		say("mali: 1: no ACPM: the rail cannot be raised, and step 2 will stop there\n");
	}
	return true;
}

/*
 * The APM's own G3D levels (fvmap, DVFS index 4: Apollo cal-if/exynos9810/acpm_dvfs_exynos9810.h:7, the mali node's
 * g3d_cmu_cal_id 0xb040004 at star2lte_kor_26.dts:5323): read once, said, each of our rates given the voltage the APM
 * applies with it (or with the slowest of its levels at least as fast), and with mali_max a level above 572 MHz added
 * when the APM has one. Samsung's star2 tree: gpu_dvfs_table 572/546/455/338/299/260 MHz, gpu_max_clock_limit 572000
 * (dts:5330, :5336), gpu_default_voltage 800000 (:5340); BUCK6 (vdd_g3d) regulator-max-microvolt 950000 (:9055).
 */
#define G3D_DVFS                4
#define G3D_SAMSUNG_MAX_MHZ     572
#define G3D_UV_MOST             950000u
#define G3D_APM_LEVELS          24

/* M, P, S for `mhz` on PLL_1018X (Apollo pll_spec.c:169-178: 26 / P 2..8 MHz, M 64..1023, S 0..6, VCO 600..1200 MHz) */
static bool
g3d_mps(uint32_t mhz, struct g3d_rate *r)
{
	for (int s = 6; s >= 0; s--) {                  /* the highest VCO that fits first */
		uint64_t vco = (uint64_t)mhz * 1000 << s;       /* kHz */

		if (vco < 600000 || vco > 1200000) {
			continue;
		}
		for (uint32_t p = 4; p <= 13; p++) {
			if ((vco * p) % 26000 == 0 && vco * p / 26000 >= 64 && vco * p / 26000 <= 1023) {
				r->mhz = mhz;
				r->m = (uint32_t)(vco * p / 26000);
				r->p = p;
				r->s = (uint32_t)s;
				return true;
			}
		}
	}
	return false;
}

static void
g3d_apm_levels(void)
{
	static bool done;
	uint32_t khz[G3D_APM_LEVELS], uv[G3D_APM_LEVELS], n, len = 0;
	char line[400];

	if (done || !acpm_ok) {
		return;
	}
	done = true;
	line[0] = 0;
	n = hakios_acpm_dvfs_table(G3D_DVFS, khz, uv, G3D_APM_LEVELS, say);
	if (n == 0) {
		say("mali: 2: the APM's G3D table (DVFS %u) was not read: the three rates, BUCK6 at 950 mV\n", G3D_DVFS);
		return;
	}
	for (uint32_t l = 0; l < n && len < sizeof(line) - 24; l++) {
		len += (uint32_t)snprintf(line + len, sizeof(line) - len, " %u/%u", khz[l], uv[l]);
	}
	say("mali: 2: the APM's G3D table (DVFS %u), kHz/uV:%s; its fastest %u MHz (Samsung's limit %u MHz)\n", G3D_DVFS,
	    line, khz[0] / 1000, G3D_SAMSUNG_MAX_MHZ);
	for (unsigned i = 0; i < g3d_nrates; i++) {
		for (uint32_t l = 0; l < n && khz[l] >= g3d_rates[i].mhz * 1000; l++) {
			g3d_rates[i].uv = uv[l];        /* the fastest first: the last that is fast enough */
		}
	}
	if (mali_max > G3D_SAMSUNG_MAX_MHZ && g3d_nrates < G3D_RATES_MOST) {
		struct g3d_rate r = { 0 };
		uint32_t l = 0;

		while (l < n && khz[l] > mali_max * 1000) {
			l++;
		}
		if (l >= n || khz[l] <= G3D_SAMSUNG_MAX_MHZ * 1000) {
			say("mali: 2: mali_max=%u: the APM has no G3D level above %u MHz up to it: nothing added\n", mali_max,
			    G3D_SAMSUNG_MAX_MHZ);
		} else if (uv[l] > G3D_UV_MOST) {
			say("mali: 2: mali_max=%u: the APM's %u kHz wants %u uV, above BUCK6's 950 mV: not added\n", mali_max,
			    khz[l], uv[l]);
		} else if (khz[l] % 1000 != 0 || !g3d_mps(khz[l] / 1000, &r)) {
			say("mali: 2: mali_max=%u: no PLL_1018X M/P/S gives %u kHz exactly: not added\n", mali_max, khz[l]);
		} else {
			r.uv = uv[l];
			g3d_rates[g3d_nrates++] = r;
			say("mali: 2: mali_max=%u: %u MHz added above Samsung's 572 (M %u, P %u, S %u: the VCO at %u MHz; the APM's "
			    "voltage %u uV)\n", mali_max, r.mhz, r.m, r.p, r.s, r.mhz << r.s, r.uv);
		}
	}
	for (unsigned i = 0; i < g3d_nrates; i++) {
		say("mali: 2: %u MHz: the APM's voltage %u uV\n", g3d_rates[i].mhz, g3d_rates[i].uv);
	}
}

/* 2: the supply, the clock, power. */
static bool
step_power(void)
{
	const struct g3d_rate *rate = NULL;
	uint32_t status = rd(pmu, PMU_G3D_STATUS) & G3D_ON;

	if (status != G3D_ON && status != 0) {
		say("mali: 2: the domain is neither on nor off (status %#x): left alone\n", rd(pmu, PMU_G3D_STATUS));
		return false;
	}
	/* the rail first, before the clock moves and before anything of the GPU is touched */
	if (!mali_acpm) {
		say("mali: 2: mali_acpm=0: BUCK6 left as found -- the GPU will be touched at the boot's voltage\n");
	} else if (!acpm_ok) {
		say("mali: 2: no ACPM: BUCK6 cannot be raised; the GPU is not touched at the boot's voltage\n");
		return false;
	} else if (!b6out_known && !(b6out_known = rail_read("as found, read again", &b6out_found))) {
		say("mali: 2: B6OUT cannot be read: not written either (ACPM does not answer); the GPU is not touched at the "
		    "boot's voltage\n");
		return false;
	} else {
		/* b6out_found is immutable rollback evidence, NOT the current rail.
		 * A runtime DVS/OFF cycle can leave a different VSEL. Read anew
		 * before clock, PMU, DTZPC or reset. */
		uint8_t now = 0;
		if (!rail_read("before power-on", &now)) return false;
		if (p1277_gpu_dvs && now > B6OUT_950MV) return false;
		if (now < B6OUT_950MV) {
			rail_changed = true;
			if (!rail_set(B6OUT_950MV)) {
				say("mali: 2: BUCK6 raise not verified; no GPU power-on\n");
				return false;
			}
			now = B6OUT_950MV;
		}
		if (p1277_gpu_dvs) {
			p1277_dvs_last_vsel = now;
			p1277_dvs_high_count++;
		}
	}
	/* the clock: PLL_G3D at the rate asked for */
	g3d_apm_levels();
	for (unsigned i = 0; i < g3d_nrates; i++) {
		if (g3d_rates[i].mhz == mali_mhz) {
			rate = &g3d_rates[i];
		}
	}
	if (rate == NULL) {
		say("mali: 2: mali_mhz=%u is not one of the rates (260, 455, 572, or mali_max's): 260\n", mali_mhz);
		rate = &g3d_rates[0];
	}
	if (pll_is(rate)) {
		say("mali: 2: PLL_G3D runs at %u MHz already, the G3D on it: not touched\n", rate->mhz);
	} else if (!mali_pll) {
		uint32_t con0 = pll_say("left as found (mali_pll=0)");

		if ((con0 & (PLL_ENABLE | PLL_STABLE)) != (PLL_ENABLE | PLL_STABLE)) {
			say("mali: 2: PLL_G3D does not run, and mali_pll=0 leaves it so: the GPU would have no clock\n");
			return false;
		}
	} else if (!pll_switch(rate)) {
		return false;
	}
	if (status == G3D_ON) {
		say("mali: 2: the domain is on already: no power-on; it is left on whatever happens\n");
		return true;
	}
	/* the power-on: PLL_CON2 and PLL_CON0's MUX_SEL as the switch left them (or the boot, with mali_pll=0) */
	say("mali: 2: the power-on: PLL_CON2 = %#x (was %#x), PLL_CON0 |= MUX_SEL, CMU_G3D +0x100 |= bit 4 (was %#x)\n",
	    PLL_CON2_LOCK, rd(cmu_g3d, PLL_CON2), rd(cmu_g3d, MUX_G3D_USER));
	powered_here = true;            /* from the first write on, the way back is g3d_off() */
	wr(cmu_g3d, PLL_CON2, PLL_CON2_LOCK);
	wr(cmu_g3d, PLL_CON0, rd(cmu_g3d, PLL_CON0) | MUX_SEL);
	wr(cmu_g3d, MUX_G3D_USER, rd(cmu_g3d, MUX_G3D_USER) | MUX_SEL);
	say("mali: 2: writing the PMU's G3D configuration [3:0] = 0xf (was %#x), then waiting up to %u ms for its status\n",
	    rd(pmu, PMU_G3D_CONFIGURATION), G3D_WAIT_US / 1000);
	wr(pmu, PMU_G3D_CONFIGURATION, (rd(pmu, PMU_G3D_CONFIGURATION) & ~G3D_ON) | G3D_ON);
	if (!wait_for(pmu, PMU_G3D_STATUS, G3D_ON, G3D_ON, G3D_WAIT_US)) {
		say("mali: 2: the domain did not come up: status %#x after %u ms\n", rd(pmu, PMU_G3D_STATUS), G3D_WAIT_US / 1000);
		return false;
	}
	say("mali: 2: the domain is on: status %#x\n", rd(pmu, PMU_G3D_STATUS));
	return true;
}

/*
 * Step 3, after our power-on: EL3 restores the G3D's TrustZone protection (DTZPC restore), then the bus dividers are
 * set. Without the restore, the first GPU access is refused by the bus with an SError.
 */
static bool
step_dtzpc(void)
{
	uint64_t answer;

	if (!powered_here) {
		say("mali: 3: the boot left the domain on: its protection and bus dividers stand (the S9+ port restores them only "
		    "after a power-on of its own); nothing done\n");
		return true;
	}
	say("mali: 3: about to make SMC %#x (%u, %#x, 0): the DTZPC restore, after the G3D's power-on; Carbon, at EL2, passes "
	    "it on to EL3\n", DTZPC_SMC, DTZPC_RESTORE, DTZPC_G3D);
	answer = smc(DTZPC_SMC, DTZPC_RESTORE, DTZPC_G3D, 0);
	say("mali: 3: SMC %#x returned %#llx\n", DTZPC_SMC, answer);
	if ((uint32_t)answer != 0) {
		say("mali: 3: not 0: %s; the GPU is not read (it would be an SError)\n", (uint32_t)answer == 0xffffffffu ?
		    "the call is not known to whoever answered it (SMCCC's NOT_SUPPORTED)" : "a refusal");
		return false;
	}
	say("mali: 3: the bus dividers: MUX_CLK_G3D_BUSD = 0, DIV_CLK_G3D_BUSD = 0 (the PLL's rate), DIV_CLK_G3D_BUSP = 3 (a "
	    "quarter of it); were %#x, %#x, %#x\n", rd(cmu_g3d, MUX_CLK_G3D_BUSD), rd(cmu_g3d, DIV_CLK_G3D_BUSD),
	    rd(cmu_g3d, DIV_CLK_G3D_BUSP));
	wr(cmu_g3d, MUX_CLK_G3D_BUSD, 0);
	wr(cmu_g3d, DIV_CLK_G3D_BUSD, 0);
	wr(cmu_g3d, DIV_CLK_G3D_BUSP, 3);
	if (!wait_for(cmu_g3d, DIV_CLK_G3D_BUSP, CLK_CON_BUSY, 0, MUX_BUSY_US)) {
		say("mali: 3: DIV_CLK_G3D_BUSP still busy: %#x\n", rd(cmu_g3d, DIV_CLK_G3D_BUSP));
		return false;
	}
	return true;
}

/*
 * The panfrost interface that Mesa's panfrost needs in order to draw. HakiosMali (IOKit) answers it, and this is the
 * hardware half: parameters, GPU addresses, pages entered into and taken out of the tables, and jobs. Every client
 * shares address space 0, and one job runs at a time. Overlapping jobs and per-client address spaces are not done.
 *
 * These are here, before the power-on below, because that power-on and step_serve() take them: the G3D's power must not
 * change under a job or an MMU update.
 */
static LCK_GRP_DECLARE(mali_lock_group, "hakios-mali");
static LCK_MTX_DECLARE(mali_lock, &mali_lock_group);
/*
 * Held while a job runs, and by anything that must not change the address space under one (an UPDATE when entries are
 * taken out). Taken before mali_lock, never after. mali_lock is not held for the length of a job, because making a
 * buffer used to wait for the running job to finish (2.5 ms a buffer).
 */
static LCK_MTX_DECLARE(mali_job_lock, &mali_lock_group);

/*
 * g3d_sleep=1, the way back: step 2's supply/clock/power, the low-power PMU settings put back, step 3's DTZPC restore
 * and bus dividers, then the parts of steps 5 and 6 a power cycle clears (a reset, no coherency, the L2/shader/tiler
 * cores) and address space 0. Called with mali_job_lock held, so no job and no MMU update can be in flight. False: the
 * GPU is left as it came, and the next caller tries again. This is the work alone: g3d_ensure_on() checks the flags, and
 * kern.hakios.g3d_sleep=0 uses it to bring the domain back when no job may come to do it.
 */
extern void hakios_p1594_bus_wake_reason_sync(unsigned source);
static bool
g3d_power_on(void)
{
	const char *which = NULL;
	uint64_t now, began;
	hakios_p1594_bus_wake_reason_sync(32u); /* P96D_SRC_MALI */
	began = mach_absolute_time();

	__atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
    g3d_lab_gpu_safe=false;
    mali_irq_detach();
	say("mali: g3d_sleep: the first work after the power went: the G3D is coming back on\n");
	if (!step_power()) {
		g3d_lab_wake_failed++;
		g3d_lab_trip(4);
		g3d_lpm_restore();
		say("mali: g3d_sleep: step 2 did not bring the domain up: no job is run\n");
		return false;
	}
	g3d_lpm_restore();
	/* After an incomplete PMU-OFF cycle, step_power() can observe the
	 * domain already ON and leave powered_here=false. A pending DTZPC
	 * restore must NEVER be skipped just because PMU reports ON. */
	if (!g3d_lab_protection_ok)
		powered_here = true;
	if (!step_dtzpc()) {
		g3d_lab_protection_ok = false;
		g3d_lab_wake_failed++;
		g3d_lab_trip(4);
		say("mali: g3d_sleep: step 3 did not restore the protection: no job is run\n");
		return false;
	}
	g3d_lab_protection_ok = true;
    if(!p1272_power_present()){
        g3d_lab_wake_failed++;g3d_lab_trip(4);return false;
    }
	if (!gpu_reset()) {
		g3d_lab_wake_failed++;
		g3d_lab_trip(4);
		say("mali: g3d_sleep: the GPU did not finish a reset: no job is run\n");
		return false;
	}
	if (!gpu_cores_on(&which)) {
		g3d_lab_wake_failed++;
		g3d_lab_trip(4);
		say("mali: g3d_sleep: %s did not power up: no job is run\n", which);
		return false;
	}
	lck_mtx_lock(&mali_lock);
    bool as_ok=as0_update(pt_transtab, pt_transcfg());
	lck_mtx_unlock(&mali_lock);
    if(!as_ok){
        g3d_lab_wake_failed++;g3d_lab_trip(5);
        __atomic_store_n(&p11_dma_uncertain,1,__ATOMIC_RELEASE);
        if(p1277_dvs_live){p1277_dvs_failed=1;p1277_dvs_live=0;gov_dvs=false;}
        if(p1606_gpu_dvs_active){p1606_gpu_dvs_active=false;gov_dvs=false;}
        return false;
    }
	gpu_answered = true;
	g3d_awake = true;
	/* All reset/protection/AS0 work ran at the verified high rail.
	 * Rebase BEFORE publishing live/arming IRQ. Failed rail recovery
	 * leaves p1272_live=0 and job dispatch fenced. */
	if (!gov_rebase()) {
		g3d_lab_wake_failed++;
		g3d_lab_gpu_safe = false;
		g3d_lab_trip(5);
		return false;
	}
	g3d_lab_gpu_safe = true;
	__atomic_store_n(&p1272_live,1,__ATOMIC_RELEASE);
	if (mali_irq) {
		(void)mali_irq_arm();           /* (the domain is on: the GIC line can be attached again) */
	}
	now = mach_absolute_time();
	__atomic_store_n(&g3d_last_busy, now, __ATOMIC_RELAXED);
	if (g3d_off_at != 0) {
		uint64_t off_ns, wake_ns;

		absolutetime_to_nanoseconds(began >= g3d_off_at ? began - g3d_off_at : 0, &off_ns);
		absolutetime_to_nanoseconds(now - began, &wake_ns);
		g3d_lab_off_residency_ns += off_ns;
		g3d_lab_last_wake_us = wake_ns / 1000;
		g3d_lab_total_wake_us += g3d_lab_last_wake_us;
		if (g3d_lab_last_wake_us > g3d_lab_max_wake_us)
			g3d_lab_max_wake_us = g3d_lab_last_wake_us;
		g3d_lab_last_wake_at = now;
		g3d_lab_wake_count++;
		say("mali: g3d_sleep: the G3D is on again after %llu ms; %u MHz, %u shader cores\n", off_ns / 1000000,
		    pll_mhz(), __builtin_popcount(shader_mask));
		g3d_off_at = 0;
	}
	return true;
}

/* PMU and CMU are outside the GPU domain. This is an additional check
 * under mali_job_lock, not a substitute for the verified restore path.
 * Do not infer MMIO safety from !g3d_sleep or reached alone. */
static bool
p1272_power_present(void)
{
    return mali && pmu && cmu_g3d &&
        (rd(pmu,PMU_G3D_STATUS)&G3D_ON)==G3D_ON &&
        (rd(cmu_g3d,PLL_CON0)&(PLL_ENABLE|PLL_STABLE))==(PLL_ENABLE|PLL_STABLE) &&
        (rd(cmu_g3d,MUX_G3D_USER)&MUX_SEL);
}
static bool
p1272_mmio_ok(void)
{
    return g3d_awake && g3d_lab_gpu_safe && g3d_lab_protection_ok && p1272_power_present();
}
static bool
p1272_require_mmio(void)
{
    if(p1272_mmio_ok())return true;
    __atomic_fetch_add(&p1272_mmio_denied,1,__ATOMIC_RELAXED);
    /* Do not latch a normal, known-OFF query as a fault. A caller
     * expecting live MMIO, however, cannot resume on stale TLB state. */
    g3d_lab_gpu_safe=false;
    __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
    g3d_lab_trip(4);
    return false;
}

/* Called with mali_job_lock held by the job worker before a submission. */
static bool
g3d_ensure_on(void)
{
	if (g3d_awake || !g3d_sleep) {
		return p1272_require_mmio();
	}
	/* A failed power-on is not safe to retry for every queued job. The
	 * operator can issue g3d_lab_reset=1 or reboot with Lab defaults. */
	if (g3d_lab_fault != 0)
		return false;
	return g3d_power_on() && p1272_require_mmio();
}

/* 4: which GPU, and what it has. */
static bool
step_gpu(void)
{
	uint32_t mmu, va_bits, pa_bits, shaders_hi, as_present, js_present, tiler;

	say("mali: 4: reading GPU_ID at %#lx, the first read of the GPU: should the run end here, the domain says on and the "
	    "GPU does not answer (its supply, its clock, or its protection)\n", MALI_PHYS);
	gpu_id = rd(mali, GPU_ID);
	say("mali: 4: GPU_ID %#x: architecture %u.%u revision %u, product %u, version r%up%u, status %u\n", gpu_id,
	    gpu_id >> 28, (gpu_id >> 24) & 0xf, (gpu_id >> 20) & 0xf, (gpu_id >> 16) & 0xf, (gpu_id >> 12) & 0xf,
	    (gpu_id >> 4) & 0xff, gpu_id & 0xf);
	if ((gpu_id >> 16) != MALI_G72) {
		if (((gpu_id >> 16) & 0xf00f) != 0x6001) {
			say("mali: 4: not a Mali-G72 (GPU_ID >> 16 should be %#x): nothing more is done with it\n", MALI_G72);
			return false;
		}
		say("mali: 4: a G72 of another revision than the %#x expected: going on\n", MALI_G72);
	}
	mmu = rd(mali, GPU_MMU_FEATURES);
	va_bits = mmu & 0xff;
	pa_bits = (mmu >> 8) & 0xff;
	say("mali: 4: MMU_FEATURES %#x: %u bits of GPU address, %u of physical (the page tables want %u and %u; the G52 "
	    "the driver was written for had 0x2823)\n", mmu, va_bits, pa_bits, GPU_VA_BITS, GPU_PA_BITS_NEEDED);
	if (va_bits < GPU_VA_BITS) {
		say("mali: 4: fewer than %u bits of GPU address: the page tables here start at bit 34; not going on\n", GPU_VA_BITS);
		return false;
	}
	if (pa_bits < GPU_PA_BITS_NEEDED) {
		say("mali: 4: fewer than %u bits of physical address, and this phone's memory reaches 0x8FFFFFFFF: not going on\n",
		    GPU_PA_BITS_NEEDED);
		return false;
	}
	pt_gpu_bits = va_bits > 48 ? 48 : va_bits;
	say("mali: 4: the GPU's tables will be walked %s; AS_TRANSCFG %#x\n", pt_four_levels() ?
	    "from level 0, four levels, as kbase and panfrost have a GPU of this many bits walk them" :
	    "from level 1, three levels, as on the G52", pt_transcfg());
	shader_mask = rd(mali, SHADER_PRESENT);
	shaders_hi = rd(mali, SHADER_PRESENT_HI);
	tiler = rd(mali, TILER_PRESENT);
	l2_mask = rd(mali, L2_PRESENT);
	as_present = rd(mali, GPU_AS_PRESENT);
	js_present = rd(mali, GPU_JS_PRESENT);
	say("mali: 4: shader cores %#x (%u of them; above bit 31 %#x), tiler %#x, L2 %#x; address spaces %#x, job slots %#x\n",
	    shader_mask, __builtin_popcount(shader_mask), shaders_hi, tiler, l2_mask, as_present, js_present);
	say("mali: 4: L2_FEATURES %#x, CORE_FEATURES %#x, TILER_FEATURES %#x, MEM_FEATURES %#x, THREAD_MAX_THREADS %u, "
	    "THREAD_TLS_ALLOC %u, COHERENCY_FEATURES %#x\n", rd(mali, GPU_L2_FEATURES), rd(mali, GPU_CORE_FEATURES),
	    rd(mali, GPU_TILER_FEATURES), rd(mali, GPU_MEM_FEATURES), rd(mali, THREAD_MAX_THREADS), rd(mali, THREAD_TLS_ALLOC),
	    rd(mali, COHERENCY_FEATURES));
	if (shader_mask == 0 || shaders_hi != 0) {
		say("mali: 4: shader cores %#x:%08x: the jobs are given 32 bits of affinity; not going on\n", shaders_hi, shader_mask);
		return false;
	}
	if (!(as_present & 1) || (js_present & 3) != 3 || tiler == 0 || l2_mask == 0) {
		say("mali: 4: no address space 0, job slots 0 and 1, tiler or L2: not going on\n");
		return false;
	}
	gpu_answered = true;
	return true;
}

/* 5: a reset, no coherency, and panfrost's setting after a reset. */
static bool
step_reset(void)
{
	say("mali: 5: JM_CONFIG %#x, SHADER_CONFIG %#x, TILER_CONFIG %#x, L2_MMU_CONFIG %#x before the reset\n",
	    rd(mali, GPU_JM_CONFIG), rd(mali, GPU_SHADER_CONFIG), rd(mali, GPU_TILER_CONFIG), rd(mali, GPU_L2_MMU_CONFIG));
	say("mali: 5: writing GPU_INT_MASK = 0, GPU_CMD = 1 (soft reset; 2, hard, if it does not finish), then "
	    "COHERENCY_ENABLE = %u (none) and L2_MMU_CONFIG &= ~%#x\n", COHERENCY_NONE, L2_MMU_LIMIT_EXTERNAL);
	if (!gpu_reset()) {
		say("mali: 5: GPU_ID %#x, but it did not finish a reset (GPU_INT_RAWSTAT %#x)\n", gpu_id, rd(mali, GPU_INT_RAWSTAT));
		return false;
	}
	say("mali: 5: reset; COHERENCY_ENABLE reads %#x, L2_MMU_CONFIG %#x\n", rd(mali, COHERENCY_ENABLE),
	    rd(mali, GPU_L2_MMU_CONFIG));
	return true;
}

/* 6: the cores. */
static bool
step_cores(void)
{
	uint32_t tiler = rd(mali, TILER_PRESENT);
	const char *which = NULL;

	say("mali: 6: writing L2_PWRON %#x, then SHADER_PWRON %#x, then TILER_PWRON %#x, each waited for\n", l2_mask,
	    shader_mask, tiler);
	if (!gpu_cores_on(&which)) {
		say("mali: 6: %s did not power up: L2 ready %#x, shaders %#x, tiler %#x\n", which, rd(mali, L2_READY),
		    rd(mali, SHADER_READY), rd(mali, TILER_READY));
		return false;
	}
	say("mali: 6: GPU_ID %#x (Mali-G72 r%up%u), %u shader cores %#x, tiler %#x, L2 %#x: all powered\n", gpu_id,
	    (gpu_id >> 12) & 0xf, (gpu_id >> 4) & 0xff, __builtin_popcount(shader_mask), shader_mask, tiler, l2_mask);
	return true;
}

/*
 * Steps 7 and 8 run the same job twice. The first run is in identity mode, which needs no tables, so it shows whether
 * the job manager works at all. The second maps the page in the GPU's tables, which shows whether they work. Address
 * space 0 stays on the tables afterwards, since drawing needs them. The page's entry is removed when the steps end.
 */
#define FIRST_JOB_GPU       0x00100000ull

static vm_offset_t job_page;

static bool
step_job_identity(void)
{
	if (kmem_alloc(kernel_map, &job_page, PAGE_SIZE, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		job_page = 0;
		say("mali: 7: no page for the first jobs\n");
		return false;
	}
	say("mali: 7: address space 0 in identity mode (AS_TRANSCFG 2); one job on slot 1 at %#llx\n", kvtophys(job_page));
	as0_update(0, 2);                       /* identity: a GPU address is the physical one */
	return run_write_job(job_page, kvtophys(job_page), "first job, identity mode");
}

static bool
step_job_tables(void)
{
	if (!map_page(FIRST_JOB_GPU, kvtophys(job_page))) {
		say("mali: 8: no memory for page tables\n");
		return false;
	}
	say("mali: 8: the page at GPU address %#llx in the GPU's tables (AS_TRANSTAB %#llx, %s levels, AS_TRANSCFG %#x), "
	    "address space 0 on them; the same job again\n", FIRST_JOB_GPU, pt_transtab, pt_four_levels() ? "four" : "three",
	    pt_transcfg());
	as0_update(pt_transtab, pt_transcfg());
	return run_write_job(job_page, FIRST_JOB_GPU, "second job, through the GPU's page tables");
}

/* 9: there for programs. */
static bool
step_serve(void)
{
	say("mali: 9: HakiosMali started: programs can draw with the GPU (Mesa's panfrost; drivers/gpu/mali/hakios.mali.cpp)\n");

	/*
	 * From here the GPU counts as on. g3d_sleep=1 must know that: otherwise the first job would re-run the power-on
	 * steps on a domain that never went off. Only this thread writes g3d_awake; users of it take mali_job_lock.
	 */
	lck_mtx_lock(&mali_job_lock);
	g3d_awake = true;
    if(!p1272_mmio_ok() || !p1272_capture_caps()){
        g3d_lab_trip(4);g3d_lab_gpu_safe=false;
        lck_mtx_unlock(&mali_job_lock);
        say("mali: P12.7.2 capability capture refused; user service not published\n");
        return false;
    }
    __atomic_store_n(&p1272_live,1,__ATOMIC_RELEASE);
    __atomic_store_n(&reached,9,__ATOMIC_RELEASE);
    __atomic_store_n(&p1272_cap_ready,1,__ATOMIC_RELEASE);
	__atomic_store_n(&g3d_last_busy, mach_absolute_time(), __ATOMIC_RELAXED);
	if (mali_irq) {
		(void)mali_irq_arm();           /* (before HakiosMaliStart: the first client job sees the line) */
	}
	lck_mtx_unlock(&mali_job_lock);
	HakiosMaliStart();
	return true;
}

static const struct {
	const char *name;
	bool (*make)(void);
} steps[] = {
	{ "what the boot left, read only", step_look },
	{ "the supply, the clock, power", step_power },
	{ "after a power-on: the DTZPC restore, the bus dividers", step_dtzpc },
	{ "GPU_ID and what the GPU has", step_gpu },
	{ "a reset", step_reset },
	{ "the cores", step_cores },
	{ "a job in identity mode", step_job_identity },
	{ "a job through page tables", step_job_tables },
	{ "HakiosMali", step_serve },
};
#define STEPS ((uint32_t)(sizeof(steps) / sizeof(steps[0])))

/*
 * Waits for a job without keeping a core busy: a short poll, then sleeps of mali_nap_us at a time. The wait used to
 * spin (delay(10) in a loop) for as long as the GPU worked, which took a whole core of the four during each frame.
 * With mali_irq=1 the short poll is 20 us and the sleep is on the JOB interrupt; the done bit is still read here. A job
 * that completes without an interrupt 64 times in a row puts the driver back on the timer (mali_irq_fallback()).
 */
static int mali_wait_event;
/* P1586: IRQ sleep is armed before the final raw-status check. The
 * watchdog, power ownership, serialization and completion test stay intact. */
static uint64_t p1586_irq_arm_recheck, p1586_irq_blocks;
static uint64_t p1586_submit_acquire_count, p1586_submit_acquire_ticks;
unsigned hakios_p1575_mali_profile(void);
static uint32_t mali_nap_us = 50;       /* boot-arg mali_nap_us (10 to 1000) */
static LCK_MTX_DECLARE(mali_wait_lock, &mali_lock_group);

/* (want 0: any bit of mask) */
static inline bool
job_bits(uint32_t value, uint32_t mask, uint32_t want)
{
	return want == 0 ? (value & mask) != 0 : (value & mask) == want;
}

/*
 * The JOB interrupt. It is attached after the G3D is on and detached before it goes off: the block's registers are a bus
 * hang while the domain is off, and a level-triggered SPI left enabled with no waiter would storm. The handler masks the
 * line and wakes wait_job(); the worker reads JOB_INT_RAWSTAT, clears the slot's bits and unmasks. Clearing here would
 * erase the very bit the worker reads, and the job would look hung and be reset on every completion.
 */
extern kern_return_t gic_v3_spi_attach(uint32_t intid, bool edge, void (*handler)(void *context, uint32_t intid),
    void *context);
extern void gic_v3_spi_mask(uint32_t intid);
extern void gic_v3_spi_unmask(uint32_t intid);
extern void gic_v3_spi_detach(uint32_t intid);

static void
mali_job_interrupt(__unused void *context, uint32_t intid)
{
	/* P12.7.2: IRQ context must never touch powered-domain MMIO.
     * Mask first; the job worker owns the raw status/clear under the
     * power lock. A stale/spurious wake cannot complete a job because
     * wait_job rechecks the actual slot bits. "empty" now means idle or
     * unavailable software state, not a sampled zero raw register. */
    gic_v3_spi_mask(intid);
    if(!__atomic_load_n(&p1272_live,__ATOMIC_ACQUIRE) ||
       !__atomic_load_n(&mali_irq_armed,__ATOMIC_ACQUIRE)){
        __atomic_add_fetch(&mali_irq_empty,1,__ATOMIC_RELAXED);
        return;
    }
	__atomic_add_fetch(&mali_irq_count, 1, __ATOMIC_RELEASE);
	wakeup((caddr_t)&mali_wait_event);
}

/* mali_job_lock held, G3D on: the block's stale bits gone, its interrupts unmasked, the GIC line attached if wanted. */
static bool
mali_irq_arm(void)
{
	if (!mali_irq)return false;
    if((p1279_irq_auto && g3d_lab_fault) || !p1272_require_mmio()){
        if(p1279_irq_auto){p1278_irq_arm_fail++;p1279_irq_state=3;mali_irq=0;mali_irq_detach();}
        return false;
    }
	wr(mali, JOB_INT_CLEAR, 0xffffffffu);
	wr(mali, JOB_INT_MASK, MALI_JOB_MASK); /* (1 opens a slot; 0 is a mask, which is what the last run wrote) */
	if (!mali_irq_attached) {
		if (gic_v3_spi_attach(MALI_JOB_INTID, false, mali_job_interrupt, NULL) != KERN_SUCCESS) {
			say("mali: job irq: SPI %u (GIC INTID %u) did not attach; polling\n", MALI_JOB_SPI, MALI_JOB_INTID);
			mali_irq = 0;
            if(p1279_irq_auto){p1278_irq_arm_fail++;p1279_irq_state=3;}
			return false;
		}
		mali_irq_attached = true;
		say("mali: job irq=1: SPI %u (GIC INTID %u) attached; JOB_INT_MASK %#x (wrote %#x); the done bit is still "
		    "the answer\n", MALI_JOB_SPI, MALI_JOB_INTID, rd(mali, JOB_INT_MASK), MALI_JOB_MASK);
		{
			static uint32_t p1608_irq_said;
			if (!__atomic_exchange_n(&p1608_irq_said, 1u, __ATOMIC_RELAXED)) {
				say("p1608-mali-irq: pre_sleep_fast_poll_guard=1\n");
			}
		}
	}
	return true;
}

/* mali_job_lock held: the GIC line given back, the block's registers left as they are. */
static void
mali_irq_detach(void)
{
	if (mali_irq_attached) {
		gic_v3_spi_detach(MALI_JOB_INTID);
		mali_irq_attached = false;
	}
}

/* mali_job_lock held: the line detached (its handler finished), then the block's bits cleared if it is on. */
static void
mali_irq_off(void)
{
	mali_irq_detach();
	if (p1272_mmio_ok()) {
		wr(mali, JOB_INT_CLEAR, 0xffffffffu);
	}
}

/* 64 jobs in a row done with no interrupt: the timer is cheaper than a line that is not working. mali_job_lock held. */
static void
mali_irq_fallback(void)
{
	say("mali: job irq: %u jobs in a row completed without one (JOB_INT_RAWSTAT %#x, JOB_INT_MASK %#x); polling from "
	    "now on\n", MALI_IRQ_MISSES, rd(mali, JOB_INT_RAWSTAT), rd(mali, JOB_INT_MASK));
	mali_irq = 0;
	mali_irq_missing = 0;
	mali_irq_fallbacks++;p1278_irq_fallback_total++;
    if(p1279_irq_auto)p1279_irq_state=3;
	/*
	 * Detach only: the completed job's bit is what its caller reads next, and clearing it here would make the job
	 * that just finished look hung, for a reset. The worker clears the bits itself once it has read them.
	 */
	mali_irq_detach();
}

/* Called under the job lock only, after the raw completion bit was read.
 * Do not clear it here; existing completion path still owns the bit.
 * A quick poll completion is not an IRQ miss. */
static void p1279_irq_observe(void){
    if(!p1279_irq_auto || !mali_irq)return;
    if(g3d_lab_fault){p1279_irq_state=3;mali_irq=0;p1278_irq_fallback_total++;mali_irq_detach();return;}
    if(p1279_irq_state!=1)return;
    uint64_t good=mali_irq_waits-p1279_wait0,late=mali_irq_late-p1279_late0;
    if(good+late>=128 && late>(good+late)/10){
        p1279_irq_state=3;mali_irq=0;p1278_irq_fallback_total++;mali_irq_detach();
        say("p1279-irq: probation retired waits=%llu late=%llu\n",(unsigned long long)good,(unsigned long long)late);
    }else if(good>=1024){
        p1279_irq_state=2;
        say("p1279-irq: probation observed waits=%llu late=%llu; not power qualification\n",(unsigned long long)good,(unsigned long long)late);
    }
}
static bool
wait_job(uint32_t at, uint32_t mask, uint32_t want, uint32_t ms)
{
	uint64_t deadline, gen = 0;

	/*
	 * mali_irq=1: two 10 us polls for the jobs that end at once, then sleeps on the JOB interrupt. The sleep's timeout
	 * is the watchdog: 200 us is long enough that a lost interrupt costs one timer, not the 1 s hang deadline. The done
	 * bit is read after every wake; an interrupt that arrives while the job is still running only costs the read.
	 */
	if (mali_irq_attached) {
		gen = __atomic_load_n(&mali_irq_count, __ATOMIC_ACQUIRE);
		for (uint32_t i = 0; i < MALI_IRQ_SPIN_US / 10; i++) {
			if (job_bits(rd(mali, at), mask, want)) {
				return true;
			}
			delay(10);
			mali_spin_rounds++;p1278_spins_total++;
		}
		uint64_t naps0 = mali_naps;
		clock_interval_to_deadline(ms, NSEC_PER_MSEC, &deadline);
		while (mach_absolute_time() < deadline) {
			if (job_bits(rd(mali, at), mask, want)) {
				bool slept = mali_naps != naps0;
				bool irq_arrived = __atomic_load_n(&mali_irq_count, __ATOMIC_ACQUIRE) != gen;
				enum p1608_mali_irq_outcome out = p1608_mali_irq_classify(slept, irq_arrived);
				if (out == P1608_MALI_IRQ_LATE) {
					mali_irq_late++;
					if (++mali_irq_missing >= MALI_IRQ_MISSES) {
						mali_irq_fallback();
					}
					p1279_irq_observe();
				} else if (out == P1608_MALI_IRQ_WAKE) {
					mali_irq_missing = 0;
					mali_irq_waits++;
					p1279_irq_observe();
				} else if (irq_arrived) {
					mali_irq_missing = 0;
				}
				return true;
			}
			uint64_t nap;

			clock_interval_to_deadline(MALI_IRQ_WATCH_US, NSEC_PER_USEC, &nap);
			/* Register the waiter before re-reading completion. Otherwise an
			 * IRQ between the raw read and sleep is lost until the watchdog.
			 * No IRQ-context MMIO; raw slot bits remain authoritative. */
			if (!hakios_p1575_mali_profile()) {
				lck_mtx_lock(&mali_wait_lock);
				(void)lck_mtx_sleep_deadline(&mali_wait_lock, LCK_SLEEP_DEFAULT, (event_t)&mali_wait_event, THREAD_UNINT, nap);
				lck_mtx_unlock(&mali_wait_lock);
				mali_naps++;p1278_naps_total++;
			} else if (assert_wait_deadline((event_t)&mali_wait_event, THREAD_UNINT, nap) == THREAD_WAITING) {
				if (job_bits(rd(mali, at), mask, want)) {
					(void)clear_wait(current_thread(), THREAD_AWAKENED);
					__atomic_fetch_add(&p1586_irq_arm_recheck, 1, __ATOMIC_RELAXED);
				} else {
					__atomic_fetch_add(&p1586_irq_blocks, 1, __ATOMIC_RELAXED);
					mali_naps++;p1278_naps_total++;
				}
				(void)thread_block(THREAD_CONTINUE_NULL);
			}
		}
        bool done=job_bits(rd(mali,at),mask,want);
        if(!done && p1279_irq_auto){p1279_irq_state=3;mali_irq=0;p1278_irq_fallback_total++;mali_irq_detach();}
        return done;
	}
	for (int i = 0; i < 20; i++) {
		if (job_bits(rd(mali, at), mask, want)) {
			return true;
		}
		delay(10);
		mali_spin_rounds++;p1278_spins_total++;
	}
	clock_interval_to_deadline(ms, NSEC_PER_MSEC, &deadline);
	while (mach_absolute_time() < deadline) {
		if (job_bits(rd(mali, at), mask, want)) {
			return true;
		}
		uint64_t nap;

		clock_interval_to_deadline(mali_nap_us, NSEC_PER_USEC, &nap);
		lck_mtx_lock(&mali_wait_lock);
		(void)lck_mtx_sleep_deadline(&mali_wait_lock, LCK_SLEEP_DEFAULT, (event_t)&mali_wait_event, THREAD_UNINT, nap);
		lck_mtx_unlock(&mali_wait_lock);
		mali_naps++;p1278_naps_total++;
	}
	return job_bits(rd(mali, at), mask, want);
}

#define MMU_INT_RAWSTAT     0x2000
#define MMU_INT_CLEAR       0x2004
#define AS_LOCKADDR_LO      0x10
#define AS_LOCKADDR_HI      0x14
#define AS_COMMAND_LOCK     2
#define AS_COMMAND_FLUSH_PT 4
#define JS0                 0x1800      /* fragment jobs; everything else goes to slot 1 */
/* GPU addresses for programs' buffers: 32 MB to 4 GB, given out and taken back (hakios.mali_va.h). */
static struct mali_va mali_va;          /* with mali_lock held */

/*
 * The last buffers given GPU addresses, and whether each has been taken out of the tables since. A translation fault is
 * a job writing into a freed buffer or past the end of one, and this says which. A freed address can be given out
 * again, so the newest buffer at an address is the one reported. Protected by mali_lock.
 */
#define MALI_RECENT 4096
static struct {
	uint64_t address, size;
	uint32_t freed, kind;                   /* kind: 0 not said, 1 a panfrost BO, 2 an IOSurface, 3 a client's pages */
	uint32_t width, height, row_bytes, format, offset;
} mali_recent[MALI_RECENT];
static uint32_t mali_recent_next;

/* What a buffer just made is, for describe_address. */
void
hakios_mali_tag(uint64_t address, uint32_t kind, uint32_t width, uint32_t height, uint32_t row_bytes,
    uint32_t format, uint32_t offset)
{
	lck_mtx_lock(&mali_lock);
	for (int i = 0; i < MALI_RECENT; i++) {
		if (mali_recent[i].address == address && mali_recent[i].size != 0 && !mali_recent[i].freed) {
			mali_recent[i].kind = kind;
			mali_recent[i].width = width;
			mali_recent[i].height = height;
			mali_recent[i].row_bytes = row_bytes;
			mali_recent[i].format = format;
			mali_recent[i].offset = offset;
		}
	}
	lck_mtx_unlock(&mali_lock);
}

static void
say_kind(int i)
{
	if (mali_recent[i].kind == 2) {
		printf("mali:     an IOSurface %ux%u, %u bytes a row, format %#x, from byte %u\n", mali_recent[i].width,
		    mali_recent[i].height, mali_recent[i].row_bytes, mali_recent[i].format, mali_recent[i].offset);
	} else {
		printf("mali:     %s\n", mali_recent[i].kind == 1 ? "a panfrost BO" :
		    mali_recent[i].kind == 3 ? "pages of a client's own (kHakiosMaliUserMemory)" : "made by nothing that said");
	}
}

static void
describe_address(uint64_t address)
{
	int below = -1;

	/* newest first: an address given out again belongs to its last buffer */
	for (uint32_t n = 0; n < MALI_RECENT; n++) {
		int i = (int)((mali_recent_next - 1 - n) % MALI_RECENT);

		if (mali_recent[i].size == 0) {
			continue;
		}
		if (address >= mali_recent[i].address && address < mali_recent[i].address + mali_recent[i].size) {
			printf("mali:   the fault is %#llx into a buffer of %#llx bytes at %#llx, %s\n",
			    address - mali_recent[i].address, mali_recent[i].size, mali_recent[i].address,
			    mali_recent[i].freed ? "FREED already" : "still there (a page not entered?)");
			say_kind(i);
			return;
		}
		if (mali_recent[i].address <= address && (below < 0 || mali_recent[i].address > mali_recent[below].address ||
		    (mali_recent[i].address == mali_recent[below].address && !mali_recent[i].freed))) {
			below = i;
		}
	}
	if (below >= 0) {
		printf("mali:   the fault is %#llx past the end of a buffer of %#llx bytes at %#llx (%s)\n",
		    address - (mali_recent[below].address + mali_recent[below].size), mali_recent[below].size,
		    mali_recent[below].address, mali_recent[below].freed ? "freed" : "live");
		say_kind(below);
	} else {
		printf("mali:   the fault is in no buffer of the last %u\n", MALI_RECENT);
	}
}

/* The last job that did not finish. The periodic report in mali_thread prints it. */
static struct {
	uint32_t count, slot, raw, status, mmu, fault, fault_address;
	uint64_t chain, transtab, walk[3];      /* the tables the GPU had, and their entries for the fault's address */
} last_failure;

#include "hakios.p1572_batch.h"
/* Private createBO only, VA not published. Preserve validation and
 * table allocation/parent flushes for every entry. Flush each bounded
 * contiguous leaf span before releasing the lock, including on failure.
 * Caller still rolls back the entire unpublished VA on any failure. */
static uint64_t p1576_map[4];
uint64_t hakios_p1576_map_evidence(unsigned i);
uint64_t hakios_p1576_map_evidence(unsigned i){
    return i<4?__atomic_load_n(&p1576_map[i],__ATOMIC_RELAXED):0;
}
bool
hakios_mali_map_private_batch(uint64_t gpu,uint64_t phys,unsigned pages)
{
    if(!p1572_batch_range(gpu,phys,pages,1ull<<GPU_VA_BITS))return false;
    bool ok=true;
    unsigned done=0,flushes=0;
    lck_mtx_lock(&mali_lock);
    while(done<pages && ok){
        uint64_t at=gpu+(uint64_t)done*P1572_PAGE;
        unsigned span=512u-((at>>12)&511u);
        if(span>pages-done)span=pages-done;
        uint64_t *first=NULL;
        unsigned written=0;
        for(;written<span;written++){
            uint64_t p=phys+(uint64_t)(done+written)*P1572_PAGE;
            uint64_t *entry=NULL;
            if(!map_page_entry(at+(uint64_t)written*P1572_PAGE,p,true,true,&entry)){
                ok=false;break;
            }
            if(!first)first=entry;
        }
        if(written){FlushPoC_DcacheRegion((vm_offset_t)first,written*sizeof(*first));flushes++;}
        done+=written;
    }
    lck_mtx_unlock(&mali_lock);
    __atomic_fetch_add(&p1576_map[0],1,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p1576_map[1],done,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p1576_map[2],flushes,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p1576_map[3],!ok,__ATOMIC_RELAXED);
    return ok;
}

bool
hakios_mali_map(uint64_t gpu, uint64_t phys)
{
	bool done;

	lck_mtx_lock(&mali_lock);
	done = map_page(gpu, phys);
	lck_mtx_unlock(&mali_lock);
	return done;
}

/* As hakios_mali_map(), for the GPU to read only: pages a program may only read (hakios.mali.cpp's userBuffer) */
bool
hakios_mali_map_read_only(uint64_t gpu, uint64_t phys)
{
	bool done;

	lck_mtx_lock(&mali_lock);
	done = map_page_as(gpu, phys, false);
	lck_mtx_unlock(&mali_lock);
	return done;
}

bool
hakios_mali_ready(void)
{
	return __atomic_load_n(&p1272_cap_ready,__ATOMIC_ACQUIRE)!=0;
}

/* Boot-only register reader. Invoked only by capture under mali_job_lock
 * after successful core/table tests and before publishing HakiosMali. */
static bool
p1272_read_cap_on(uint32_t which, uint64_t *value)
{
	static const uint16_t simple[] = {
		[5] = 0xe00,    /* STACK_PRESENT (none on Bifrost: reads 0) */
		[6] = 0x018, [7] = 0x01c, [8] = 0x004, [9] = 0x008, [10] = 0x00c, [11] = 0x010, [12] = 0x014,
		[13] = 0x0ac, [14] = 0x0a0, [15] = 0x0a4, [16] = 0x0a8, [17] = 0x300,
		[18] = 0x0b0, [19] = 0x0b4, [20] = 0x0b8, [21] = 0x0bc,
	};

	switch (which) {
	case 0:
		*value = gpu_id >> 16;
		return true;
	case 1:
		*value = gpu_id & 0xffff;
		return true;
	case 2:
	case 3:
	case 4:
		*value = rd(mali, 0x100 + (which - 2) * 0x10) | ((uint64_t)rd(mali, 0x104 + (which - 2) * 0x10) << 32);
		return true;
	case 38:                                /* NR_CORE_GROUPS: as Linux panfrost counts them, one per L2 */
		*value = __builtin_popcount(l2_mask) != 0 ? (uint64_t)__builtin_popcount(l2_mask) : 1;
		return true;
	case 39:
		/*
		 * THREAD_TLS_ALLOC (0x310) reads 0 on the G52. Panfrost then sized a spilling shader's stack by
		 * THREAD_MAX_THREADS, but the G72 gives each core more stacks than that and wrote past the end: every write
		 * fault of the uber shaders, up to 0x15870 past a 0x60000 buffer. Never less than the THREAD_MAX_THREADS
		 * fallback, whatever the register says.
		 */
		*value = rd(mali, THREAD_TLS_ALLOC);
		if (*value < rd(mali, THREAD_MAX_THREADS)) {
			*value = rd(mali, THREAD_MAX_THREADS);
		}
		{
			static int said;
			if (!said++) {
				printf("mali: THREAD_TLS_ALLOC %#x, THREAD_MAX_THREADS %#x, SHADER_PRESENT %#x\n", rd(mali, THREAD_TLS_ALLOC),
				    rd(mali, THREAD_MAX_THREADS), rd(mali, SHADER_PRESENT));
			}
		}
		return true;
	case 40:
		/*
		 * AFBC_FEATURES: 0. Mesa reads 0 as AFBC SUPPORTED, not as none (Mesa 25.0.7 pan_props.c,
		 * panfrost_query_afbc(): architecture 5 or later and the register 0), as Linux panfrost answers
		 * on a GPU without the register. So panfrost renders into AFBC textures here (a G72 has AFBC;
		 * seen under drm-shim as the G72, tools/mali-drmshim-check.sh: the triangle's render target is
		 * written AFBC). PAN_MESA_DEBUG=noafbc in a program's environment turns it off, for telling
		 * an AFBC fault from any other on the phone.
		 */
		*value = 0;
		return true;
	default:
		if (which >= 22 && which <= 37) {
			*value = rd(mali, 0x0c0 + (which - 22) * 4);
			return true;
		}
		if (which < sizeof(simple) / sizeof(simple[0]) && simple[which] != 0) {
			*value = rd(mali, simple[which]);
			return true;
		}
		return false;
	}
}

/* The complete existing ABI must be captured, including legitimate
 * zero-valued registers (STACK_PRESENT, AFBC_FEATURES). Never use zero
 * as a cache-miss sentinel. Cache is written once and never invalidated
 * by a power cycle or a GPU fault. */
static bool
p1272_capture_caps(void)
{
    if(__atomic_load_n(&p1272_cap_ready,__ATOMIC_ACQUIRE) || !p1272_mmio_ok())return false;
    uint64_t valid=0;
    for(uint32_t i=0;i<P1272_CAPS;i++){
        if(!p1272_read_cap_on(i,&p1272_caps[i]))return false;
        valid|=1ull<<i;
    }
    if(valid!=P1272_CAP_MASK)return false;
    p1272_cap_mask=valid;
    say("mali: P12.7.2 capability cache captured: count=%u mask=%llx shader=%llx\n",
        P1272_CAPS,(unsigned long long)valid,(unsigned long long)p1272_caps[2]);
    return true;
}
bool
hakios_mali_parameter(uint32_t which,uint64_t *value)
{
    if(!value || !hakios_mali_ready() || which>=P1272_CAPS ||
       !(p1272_cap_mask&(1ull<<which))){
        __atomic_fetch_add(&p1272_reject,1,__ATOMIC_RELAXED);
        return false;
    }
    *value=p1272_caps[which];
    __atomic_fetch_add(&p1272_hits,1,__ATOMIC_RELAXED);
    if(which==2)__atomic_fetch_add(&p1272_param2,1,__ATOMIC_RELAXED);
    /* This is a software availability hint, not PMU residency proof. */
    if(!__atomic_load_n(&p1272_live,__ATOMIC_ACQUIRE)){
        __atomic_fetch_add(&p1272_off_hits,1,__ATOMIC_RELAXED);
        if(which==2)__atomic_fetch_add(&p1272_off_param2,1,__ATOMIC_RELAXED);
    }
    return true;
}
static int
p1272_gpu_caps_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,__unused int arg2,struct sysctl_req *req)
{
    char buf[400];
    bool ready=hakios_mali_ready();
    snprintf(buf,sizeof(buf),"version=1 ready=%u mask=%llx hits=%llu off_hits=%llu param2=%llu off_param2=%llu reject=%llu denied=%llu live=%u",
        ready?1u:0u,(unsigned long long)(ready?p1272_cap_mask:0),
        (unsigned long long)__atomic_load_n(&p1272_hits,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1272_off_hits,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1272_param2,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1272_off_param2,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1272_reject,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1272_mmio_denied,__ATOMIC_RELAXED),
        __atomic_load_n(&p1272_live,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1272_gpu_caps,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p1272_gpu_caps_sysctl,"A","P12.7.2 immutable GPU capability cache and MMIO guards");

/*
 * `size` bytes of GPU addresses between 32 MB and 4 GB (hakios.mali_va.h). `executable`: a buffer the GPU may run code
 * from (Linux's flags without PANFROST_BO_NOEXEC). Such a buffer never crosses a 16 MB line, which is panfrost's rule
 * and Mesa assumes it (a Bifrost blend shader's address is 32 bits). 0: none left, or a size of nothing.
 */
uint64_t
hakios_mali_address(uint64_t size, bool executable)
{
	uint64_t address;

	lck_mtx_lock(&mali_lock);
	address = mali_va_alloc(&mali_va, size, executable);
	if (address != 0) {
		mali_recent[mali_recent_next % MALI_RECENT].address = address;
		mali_recent[mali_recent_next % MALI_RECENT].size = size;
		mali_recent[mali_recent_next % MALI_RECENT].freed = 0;
		mali_recent[mali_recent_next % MALI_RECENT].kind = 0;
		mali_recent_next++;
	}
	lck_mtx_unlock(&mali_lock);
	return address;
}

/* P1582: observational job-lock owner classes. The sample before waiting
 * is not proof of which holder delayed the waiter. A zero class is unknown.
 * Keep the actual lock/unlock and all MMIO/ordering checks unchanged. */
enum { P1582_UNKNOWN, P1582_SUBMIT, P1582_GOV, P1582_GATE, P1582_UNMAP,
       P1582_LEGACY_UNMAP, P1582_MAPPED, P1582_JOB_CLASSES };
static unsigned p1582_job_owner;
static uint64_t p1582_job_hold[P1582_JOB_CLASSES][3];
static uint64_t p1582_job_wait[P1582_JOB_CLASSES][2];
unsigned hakios_p1575_mali_profile(void);
static uint64_t p1582_hold_begin(unsigned kind)
{
    if(!hakios_p1575_mali_profile() ||
       __atomic_load_n(&p1582_job_hold[kind][0],__ATOMIC_RELAXED)>=65536u)return 0;
    uint64_t now=mach_absolute_time();
    __atomic_store_n(&p1582_job_owner,kind,__ATOMIC_RELEASE);
    return now;
}
static void p1582_hold_end(unsigned kind,uint64_t start)
{
    if(!start)return;
    uint64_t held=mach_absolute_time()-start;
    __atomic_fetch_add(&p1582_job_hold[kind][0],1,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p1582_job_hold[kind][1],held,__ATOMIC_RELAXED);
    // Writers here hold mali_job_lock, so no competing writer to this maximum.
    if(held>__atomic_load_n(&p1582_job_hold[kind][2],__ATOMIC_RELAXED))
        __atomic_store_n(&p1582_job_hold[kind][2],held,__ATOMIC_RELAXED);
    __atomic_store_n(&p1582_job_owner,P1582_UNKNOWN,__ATOMIC_RELEASE);
}
static void p1582_wait_sample(unsigned kind,uint64_t ticks)
{
    if(kind>=P1582_JOB_CLASSES)kind=P1582_UNKNOWN;
    __atomic_fetch_add(&p1582_job_wait[kind][0],1,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p1582_job_wait[kind][1],ticks,__ATOMIC_RELAXED);
}

void
hakios_mali_unmap(uint64_t gpu, uint64_t size)
{
	lck_mtx_lock(&mali_lock);
	for (int i = 0; i < MALI_RECENT; i++) {
		if (mali_recent[i].address == gpu && mali_recent[i].size != 0) {
			mali_recent[i].freed = 1;
		}
	}
	unmap_pages(gpu, size);
	lck_mtx_unlock(&mali_lock);
	lck_mtx_lock(&mali_job_lock); uint64_t hold82=p1582_hold_begin(P1582_LEGACY_UNMAP);                   /* an entry taken out: the TLB may hold it */
	lck_mtx_lock(&mali_lock);
	/* With the G3D off (g3d_sleep=1) its MMU has nothing cached: g3d_ensure_on() does the full update when it powers on. */
	if (p1272_mmio_ok()) {
		as0_update(pt_transtab, pt_transcfg());
	} else if (!pmu || (rd(pmu,PMU_G3D_STATUS)&G3D_ON)!=0) {
        /* Unverified/partial ON: no TLB update is safe. Latch and
         * quarantine this GPU VA until reboot, rather than reissue it.
         * Explicit recovery resets the GPU and rebuilds its tables. */
        (void)p1272_require_mmio();
        lck_mtx_unlock(&mali_lock);
        p1582_hold_end(P1582_LEGACY_UNMAP,hold82);lck_mtx_unlock(&mali_job_lock);
        return;
    }
	/* only now, with nothing of the buffer left in the tables or the MMU, are its addresses free to be given again */
	(void)mali_va_free(&mali_va, gpu, size);
	lck_mtx_unlock(&mali_lock);
	p1582_hold_end(P1582_LEGACY_UNMAP,hold82);lck_mtx_unlock(&mali_job_lock);
}

/* BO disposal, unlike rollback of a never-submitted mapping, must retain
 * the physical backing when a TLB update cannot be proved complete. */
// P1581: first 128 already-qualified small private disposals. Tick
// aggregates only, no serial/MMIO/ownership change. Publish after unlock.
static unsigned p1581_unmap_reserved;
static uint64_t p1581_unmap_ticks[10];
static unsigned p1584_unmap_reserved;
static uint64_t p1584_unmap_ticks[10];
static void
p1581_unmap_account(const uint64_t values[9],uint64_t total)
{
    for(unsigned i=0;i<9;i++)__atomic_fetch_add(&p1581_unmap_ticks[i],values[i],__ATOMIC_RELAXED);
    uint64_t old=__atomic_load_n(&p1581_unmap_ticks[9],__ATOMIC_RELAXED);
    while(old<total && !__atomic_compare_exchange_n(&p1581_unmap_ticks[9],&old,total,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
}
static bool
p1574_unmap_checked(uint64_t gpu,uint64_t size,uint64_t *stats,bool *busy83)
{
    if(busy83)*busy83=false;
    if(stats && (!size || ((gpu|size)&4095u) || gpu>=(1ull<<GPU_VA_BITS) || size>(1ull<<GPU_VA_BITS)-gpu))return false;
    if(busy83 && !lck_mtx_try_lock(&mali_job_lock)){*busy83=true;return false;}
    bool ok=false,on=false,off=false,asok81=true;
    bool trace81=stats && size<65536u && __atomic_fetch_add(&p1581_unmap_reserved,1u,__ATOMIC_RELAXED)<128u;
    bool medium84=stats && size>=65536u && size<1048576u && __atomic_fetch_add(&p1584_unmap_reserved,1u,__ATOMIC_RELAXED)<128u;
    bool timing84=trace81 || medium84;
    uint64_t began81=timing84?mach_absolute_time():0,job81=0,mmu81=0,pte81=0,as81=0,start81=0;
    unsigned owner82=trace81?__atomic_load_n(&p1582_job_owner,__ATOMIC_ACQUIRE):0;
    if(!busy83)lck_mtx_lock(&mali_job_lock);
    if(timing84)job81=mach_absolute_time();
    uint64_t hold82=p1582_hold_begin(P1582_UNMAP);
    lck_mtx_lock(&mali_lock);
    if(timing84)mmu81=mach_absolute_time();
    if(__atomic_load_n(&p11_dma_uncertain,__ATOMIC_ACQUIRE))goto out;
    on=p1272_mmio_ok();
    off=!g3d_awake && pmu && (rd(pmu,PMU_G3D_STATUS)&G3D_ON)==0;
    if(!on && !off)goto out;
    if(timing84)start81=mach_absolute_time();
    if(stats)p1574_unmap_private_pages(gpu,size,stats);
    else unmap_pages(gpu,size);
    if(timing84)pte81=mach_absolute_time()-start81;
    if(on){
        if(timing84)start81=mach_absolute_time();
        asok81=as0_update(pt_transtab,pt_transcfg());
        if(timing84)as81=mach_absolute_time()-start81;
    }
    if(on && !asok81){
        __atomic_store_n(&p11_dma_uncertain,1,__ATOMIC_RELEASE);
        g3d_lab_gpu_safe=false;
        __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
        g3d_lab_trip(4);
        goto out;
    }
    for(int i=0;i<MALI_RECENT;i++)
        if(mali_recent[i].address==gpu && mali_recent[i].size)mali_recent[i].freed=1;
    (void)mali_va_free(&mali_va,gpu,size);
    ok=true;
out:
    lck_mtx_unlock(&mali_lock);
    p1582_hold_end(P1582_UNMAP,hold82);lck_mtx_unlock(&mali_job_lock);
    if(timing84){
        uint64_t total=mach_absolute_time()-began81;
        const uint64_t values[9]={1,!ok,on,off,job81-began81,mmu81-job81,pte81,as81,total};
        if(trace81){p1581_unmap_account(values,total);p1582_wait_sample(owner82,job81-began81);}
        else {
            for(unsigned i=0;i<9;i++)__atomic_fetch_add(&p1584_unmap_ticks[i],values[i],__ATOMIC_RELAXED);
            uint64_t old=__atomic_load_n(&p1584_unmap_ticks[9],__ATOMIC_RELAXED);
            while(old<total && !__atomic_compare_exchange_n(&p1584_unmap_ticks[9],&old,total,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
        }
    }
    return ok;
}
bool
hakios_mali_unmap_checked(uint64_t gpu,uint64_t size)
{
    return p1574_unmap_checked(gpu,size,NULL,NULL);
}
bool
hakios_mali_unmap_private_checked(uint64_t gpu,uint64_t size,uint64_t stats[2])
{
    if(!stats)return false;
    return p1574_unmap_checked(gpu,size,stats,NULL);
}
bool
hakios_p1583_try_unmap_private(uint64_t gpu,uint64_t size,uint64_t stats[2],bool *busy)
{
    if(!stats || !busy)return false;
    return p1574_unmap_checked(gpu,size,stats,busy);
}

/*
 * After entries change, the GPU's MMU must forget what it cached of the tables. The address space is updated as a whole,
 * since an UPDATE drops everything the MMU cached for it. A region lock with a table flush was not enough: a fragment
 * job faulted on a page whose entry had been written and cleaned to memory. Jobs run one at a time to their end, so
 * the GPU is idle whenever this runs.
 */
void
hakios_mali_mapped(void)
{
	if (mali_fastmap) {
		return;         /* see TRANSCFG_WALK_NC */
	}
	lck_mtx_lock(&mali_job_lock); uint64_t hold82=p1582_hold_begin(P1582_MAPPED);
	/* With the G3D off (g3d_sleep=1) its MMU has nothing cached; the power-on in g3d_ensure_on() updates it. */
	if (!p1272_mmio_ok()) {
        if(!pmu || (rd(pmu,PMU_G3D_STATUS)&G3D_ON)!=0)(void)p1272_require_mmio();
		p1582_hold_end(P1582_MAPPED,hold82);lck_mtx_unlock(&mali_job_lock);
		return;
	}
	lck_mtx_lock(&mali_lock);
	as0_update(pt_transtab, pt_transcfg());
	lck_mtx_unlock(&mali_lock);
	p1582_hold_end(P1582_MAPPED,hold82);lck_mtx_unlock(&mali_job_lock);
}

/* The entries of each level for GPU address `gpu`, as far as there are tables (with the lock held). */
static void
walk_tables(uint64_t gpu, uint64_t walk[3])
{
	uint64_t *table = pt_top;
	static const unsigned shift[3] = { 30, 21, 12 };

	walk[0] = walk[1] = walk[2] = 0;
	for (int level = 0; level < 3 && table != NULL; level++) {
		walk[level] = table[(gpu >> shift[level]) & (level == 0 ? 31 : 511)];
		table = level < 2 ? table_of(walk[level]) : NULL;
	}
}

/*
 * Runs one job chain, from GPU address `chain`, to its end before returning. Fragment jobs (`fragment`) go on slot 0,
 * the rest on slot 1. Returns 0 when it finished; otherwise the slot status of a fault, or MALI_HUNG when it neither
 * finished nor failed within a second. After a failure the GPU is reset, so the next job finds it working.
 */
#define MALI_HUNG       0xffu
/* Wake timing is collected under the existing job serialization, never
 * by reading registers of a sleeping GPU. Direct callers retain old ABI. */
static uint64_t p1583_submit_ticks[7];
static void p1583_submit_account(uint64_t start,uint64_t wake,uint64_t setup,uint64_t waited,uint64_t end,unsigned status){
    const uint64_t v[7]={1,status!=0,wake-start,setup-wake,waited-setup,end-waited,end-start};
    for(unsigned i=0;i<7;i++)__atomic_fetch_add(&p1583_submit_ticks[i],v[i],__ATOMIC_RELAXED);
}
struct p1273_wake_info {uint64_t begin,end;uint32_t attempted,success;};
static uint32_t
mali_submit_observed(uint64_t chain, bool fragment,struct p1273_wake_info *obs,uint32_t owner,uint64_t queued)
{
	uint32_t slot = fragment ? 0 : 1, js = fragment ? JS0 : JS1, raw, status = 0;
	bool finished;

	/* Acquisition latency is separate from GPU execution while holding the lock. */
	uint64_t acquire86=hakios_p1575_mali_profile()?mach_absolute_time():0;
	lck_mtx_lock(&mali_job_lock); uint64_t hold82=p1582_hold_begin(P1582_SUBMIT);
	if(acquire86 && hold82 && hold82>=acquire86){
	    __atomic_fetch_add(&p1586_submit_acquire_count,1,__ATOMIC_RELAXED);
	    __atomic_fetch_add(&p1586_submit_acquire_ticks,hold82-acquire86,__ATOMIC_RELAXED);
	}
	if(obs){
		obs->attempted=!g3d_awake;
		obs->begin=mach_absolute_time();
	}
	bool p37_wake=p1537_gpu_active && !g3d_awake && g3d_lab_off_count-p1537_gpu_off0==(p1539_gpu_lease?p1539_gpu_jobs+1:1u);
    bool adaptive_wake=p37_wake && p1542_gpu_adaptive && p1539_gpu_lease;
    uint64_t wake_begin=adaptive_wake?mach_absolute_time():0,off_at=adaptive_wake?g3d_off_at:0;
    bool input_quiet=adaptive_wake && hakios_p123_input_quiet(wake_begin);
	bool on=g3d_ensure_on();
    uint64_t wake_end=adaptive_wake?mach_absolute_time():0,job_end=0;
    if(p37_wake && !on)p1537_gpu_wake_failed=1;
	if(obs){
		obs->end=mach_absolute_time();
		obs->success=on;
#if P1273_GPU_TRACE
		if(obs->attempted && on && !__atomic_load_n(&hakios_p1274_trace_late,__ATOMIC_ACQUIRE) && __atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE)==2){
			uint64_t zero=0;
			(void)__atomic_compare_exchange_n(&hakios_p1273_trace_trigger,&zero,obs->begin,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
		}
#endif
	}
	if (!on) {
		p1582_hold_end(P1582_SUBMIT,hold82);lck_mtx_unlock(&mali_job_lock);
		return 0xff;
	}
    if(p1277_dvs_live && hakios_p12714_enabled() &&
        (hakios_p12714_frame_budget()!=60 || hakios_exynos_tmu_zone_mc(2)>=70000 ||
         hakios_exynos_tmu_zone_mc(2)<1000 || hakios_exynos_tmu_age_ms()>2000)){
        if(!p1277_dvs_fallback_locked()){p1582_hold_end(P1582_SUBMIT,hold82);lck_mtx_unlock(&mali_job_lock);return 0xff;}
    }
	uint64_t wake83=hold82?mach_absolute_time():0,setup83=0,wait83=0,end83=0;
	lck_mtx_lock(&mali_lock);
	/* No previous job remains under this serialization. A stale IRQ
     * may have masked the line while idle; clear both slots first. */
    wr(mali,JOB_INT_CLEAR,0xffffffffu);
	__atomic_store_n(&mali_irq_armed, mali_irq_attached ? 1u : 0u, __ATOMIC_RELEASE);
    if(mali_irq_attached)gic_v3_spi_unmask(MALI_JOB_INTID);
	wr(mali, js + JS_HEAD_NEXT_LO, (uint32_t)chain);
	wr(mali, js + JS_HEAD_NEXT_HI, (uint32_t)(chain >> 32));
	wr(mali, js + JS_AFFINITY_NEXT_LO, shader_mask);
	wr(mali, js + JS_AFFINITY_NEXT_HI, 0);
	wr(mali, js + JS_CONFIG_NEXT, JS_CONFIG);
	wr(mali, js + JS_COMMAND_NEXT, 1);
	lck_mtx_unlock(&mali_lock);
	/*
	 * Done, or failed: a job that faults raises its slot's failure bit at once, and is not waited on for the whole second
	 * (it was: the wait asked for the done bit alone). One still running after the second has hung (status 0x8, ACTIVE).
	 */
	if(hold82)setup83=mach_absolute_time();
	(void)wait_job(JOB_INT_RAWSTAT, (1u << slot) | (1u << (slot + 16)), 0, 1000);
	if(hold82)wait83=mach_absolute_time();
	raw = rd(mali, JOB_INT_RAWSTAT);
	finished = (raw & ((1u << slot) | (1u << (slot + 16)))) == (1u << slot);
	lck_mtx_lock(&mali_lock);
	if (!finished) {
		raw = rd(mali, JOB_INT_RAWSTAT);
		status = (raw & (1u << (slot + 16))) ? rd(mali, js + JS_STATUS) : MALI_HUNG;
		last_failure.count++;
		last_failure.slot = slot;
		last_failure.raw = raw;
		last_failure.status = rd(mali, js + JS_STATUS);
		last_failure.mmu = rd(mali, MMU_INT_RAWSTAT);
		last_failure.fault = rd(mali, AS0 + AS_FAULTSTATUS);
		last_failure.fault_address = rd(mali, AS0 + 0x20);
		last_failure.chain = chain;
		last_failure.transtab = rd(mali, AS0 + AS_TRANSTAB_LO) | ((uint64_t)rd(mali, AS0 + AS_TRANSTAB_HI) << 32);
		walk_tables(last_failure.fault_address | ((uint64_t)rd(mali, AS0 + 0x24) << 32), last_failure.walk);
		printf("mali: a job on slot %u did not finish: interrupts %#x, status %#x, MMU %#x fault %#x at %#x\n", slot, raw,
		    last_failure.status, last_failure.mmu, last_failure.fault, last_failure.fault_address);
		describe_address(last_failure.fault_address | ((uint64_t)rd(mali, AS0 + 0x24) << 32));
		const char *which = NULL;

		/* An unsuccessful reset is not permission to keep touching
         * registers or submit future jobs. IRQ callback quiesced first. */
        mali_irq_detach();
        __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
        /* A faulted job can reach reset BEFORE the worker's post-job
         * voltage handler. Retire the pilot here, with submission fenced,
         * and never reset at an unverified low rail. */
        if(p1277_dvs_live){
            g3d_lab_job_faults++;g3d_lab_trip(6);
            if(p1606_gpu_dvs_active){p1606_gpu_dvs_active=false;gov_dvs=false;if(acpm_ok && b6out_known)(void)rail_set(B6OUT_950MV);}
            lck_mtx_unlock(&mali_lock);
            bool high=p1277_dvs_fallback_locked();
            lck_mtx_lock(&mali_lock);
            if(!high){
                __atomic_store_n(&p11_dma_uncertain,1,__ATOMIC_RELEASE);
                __atomic_store_n(&mali_irq_armed,0,__ATOMIC_RELEASE);
                lck_mtx_unlock(&mali_lock);p1582_hold_end(P1582_SUBMIT,hold82);lck_mtx_unlock(&mali_job_lock);
                return MALI_HUNG;
            }
        }
        if(!gpu_reset() || !gpu_cores_on(&which)){
            __atomic_store_n(&p11_dma_uncertain,1,__ATOMIC_RELEASE);
            g3d_lab_gpu_safe=false;g3d_lab_trip(4);
            __atomic_store_n(&mali_irq_armed,0,__ATOMIC_RELEASE);
            lck_mtx_unlock(&mali_lock);p1582_hold_end(P1582_SUBMIT,hold82);lck_mtx_unlock(&mali_job_lock);
            return MALI_HUNG;
        }
        if(!as0_update(pt_transtab,pt_transcfg())){
            __atomic_store_n(&p11_dma_uncertain,1,__ATOMIC_RELEASE);
            g3d_lab_gpu_safe=false;g3d_lab_trip(4);
            __atomic_store_n(&mali_irq_armed,0,__ATOMIC_RELEASE);
            lck_mtx_unlock(&mali_lock);p1582_hold_end(P1582_SUBMIT,hold82);lck_mtx_unlock(&mali_job_lock);
            return MALI_HUNG;
        }
        __atomic_store_n(&p1272_live,1,__ATOMIC_RELEASE);
        if(mali_irq)(void)mali_irq_arm();
		wr(mali, MMU_INT_CLEAR, 0xffffffffu);
	}
	wr(mali, JOB_INT_CLEAR, (1u << slot) | (1u << (slot + 16)));
	__atomic_store_n(&mali_irq_armed, 0, __ATOMIC_RELEASE);
	if (mali_irq_attached) {
		gic_v3_spi_unmask(MALI_JOB_INTID);      /* (the handler masked it; the slot's bits are clear now) */
	}
    if(p37_wake){if(finished && !status){p1537_gpu_job_ok=1;if(p1539_gpu_lease)p1539_gpu_jobs++;}else p1537_gpu_wake_failed=1;}
    if(adaptive_wake && finished && !status){
        job_end=mach_absolute_time();uint64_t off_ns=0,wake_ns=0;
        if(off_at && wake_begin>=off_at)absolutetime_to_nanoseconds(wake_begin-off_at,&off_ns);
        if(wake_end>=wake_begin)absolutetime_to_nanoseconds(wake_end-wake_begin,&wake_ns);
        /* Short OFF or slow wake raises hysteresis. Only repeated long
         * OFF with a fast wake permits the modest 8s experiment. */
        uint64_t gpu_wake_ns=g3d_lab_last_wake_us?g3d_lab_last_wake_us*1000ULL:wake_ns;
        unsigned next=p1596_gpu_shadow_profile
            ?p1597_gpu_grace_next(&p1542_gpu_long_streak,off_ns,gpu_wake_ns,wake_ns)
            :p1542_grace_next(&p1542_gpu_long_streak,off_ns,wake_ns);
        if(p1596_gpu_shadow_profile){
            next=p1601_gpu_grace_trim(next,input_quiet,off_ns,gpu_wake_ns,wake_ns);
        }
        __atomic_store_n(&p1542_gpu_grace,next,__ATOMIC_RELEASE);
        hakios_p1542_present_arm(p1547_present_ticket(p1539_gpu_jobs));
        if (p1596_gpu_shadow_profile) {
            p1596_gpu_shadow_first_job = job_end;
            p1596_gpu_shadow_ticket = p1547_present_ticket(p1539_gpu_jobs);
        }
        /* No log or wait under mali_lock: capture fields and emit below. */
    }
	__atomic_store_n(&g3d_last_busy, mach_absolute_time(), __ATOMIC_RELAXED);
	lck_mtx_unlock(&mali_lock);
    // Capture under the existing lock; format/emit outside it.
    bool log82=adaptive_wake && finished && !status;
    unsigned ticket82=log82?p1547_present_ticket(p1539_gpu_jobs):0;
    unsigned grace82=log82?__atomic_load_n(&p1542_gpu_grace,__ATOMIC_ACQUIRE):0;
    if(hold82)end83=mach_absolute_time();
    p1582_hold_end(P1582_SUBMIT,hold82);lck_mtx_unlock(&mali_job_lock);
    if(hold82)p1583_submit_account(hold82,wake83,setup83,wait83,end83,status);
    if(log82){
        static unsigned p1601_gpu_witnessed;
        if(grace82==(unsigned)P1601_GPU_QUIET_GRACE_MS && !__atomic_exchange_n(&p1601_gpu_witnessed,1u,__ATOMIC_ACQ_REL))
            say("p1601-gpu: quiet_grace_ms=%u floor=1500 interactive_preserved=1\n",grace82);
        say("p1542-gpu-job: ticket=%u off_at=%llu wake_begin=%llu wake_end=%llu job_end=%llu owner=%u queued=%llu fragment=%u input_quiet=%u next_grace=%u scope=first_completed_job_not_producer\n",ticket82,(unsigned long long)off_at,(unsigned long long)wake_begin,(unsigned long long)wake_end,(unsigned long long)job_end,owner,(unsigned long long)queued,(unsigned)fragment,(unsigned)input_quiet,grace82);
    }
	return status;
}

uint32_t
hakios_mali_submit(uint64_t chain,bool fragment)
{
	return mali_submit_observed(chain,fragment,NULL,0,0);
}

/*
 * Jobs in a queue, run by a thread of their own. A submission returns at once with the job's number, and callers wait
 * for that number (hakios_mali_wait). Jobs run one at a time, in the order given, which panfrost needs: a pass's vertex
 * and tiler chain comes before its fragment chain, and a pass comes before any pass that reads its output. Without the
 * queue each submission ran to its end before returning. A frame with blur passes then alternated between the CPU and
 * the GPU at every pass, which cost 11 to 17 ms of CPU time per frame.
 */
#define MALI_QUEUE      64
extern uint32_t hakios_p127545_panel_generation(void);
static uint32_t p127545_fragment_gen;
bool hakios_p127545_gpu_ready(uint32_t gen);
bool hakios_p127545_gpu_ready(uint32_t gen){return gen && __atomic_load_n(&p127545_fragment_gen,__ATOMIC_ACQUIRE)==gen;}
static struct {
	uint64_t chain, seq, queued;
	uint32_t panel_generation;
	uint32_t owner;                 /* the client's number (hakios_mali_enqueue_for), 0: none */
#if P1273_GPU_TRACE
	uint64_t trace_generation,trace_tid,trace_task;
	uint32_t trace_pid;
#endif
	bool fragment;
} mali_queue[MALI_QUEUE];

/* boot-arg mali_trace=1: a line for every job, "tl: j SEQ f|v q QUEUED b BEGAN e ENDED" in us of mach_absolute_time */
static uint32_t mali_trace;
static unsigned mali_queue_head, mali_queue_count;
static uint64_t mali_queued_seq, mali_done_seq;
static LCK_MTX_DECLARE(mali_queue_lock, &mali_lock_group);
static unsigned p1566_wait_on,p1568_wait_on;
/* The complete original boot-only predicate is evaluated before the
 * Mali worker publishes its IOService. Not a live safety grant. */
static uint64_t p1575_profile_ns;
static unsigned p1575_profile_ready;
unsigned hakios_p1575_mali_profile(void);
unsigned hakios_p1575_mali_profile(void){
    return __atomic_load_n(&p1575_profile_ready,__ATOMIC_ACQUIRE) &&
        __atomic_load_n(&p1568_wait_on,__ATOMIC_RELAXED);
}
uint64_t hakios_p1575_profile_evidence(unsigned i);
uint64_t hakios_p1575_profile_evidence(unsigned i){
    if(!__atomic_load_n(&p1575_profile_ready,__ATOMIC_ACQUIRE))return 0;
    return i==0?1:i==1?hakios_p1575_mali_profile():i==2?p1575_profile_ns:0;
}
static uint64_t p1567_bo_kind[3],p1567_bo_immediate[3],p1567_bo_changed,p1567_bo_uncertain;
void hakios_p1567_waitbo_detail(unsigned kind,unsigned outcome,bool same);
void hakios_p1567_waitbo_detail(unsigned kind,unsigned outcome,bool same){
    if(!__atomic_load_n(&p1566_wait_on,__ATOMIC_RELAXED) || kind>=3)return;
    __atomic_fetch_add(&p1567_bo_kind[kind],1u,__ATOMIC_RELAXED);
    if(outcome&1u)__atomic_fetch_add(&p1567_bo_immediate[kind],1u,__ATOMIC_RELAXED);
    if(!same)__atomic_fetch_add(&p1567_bo_changed,1u,__ATOMIC_RELAXED);
    if(outcome&8u)__atomic_fetch_add(&p1567_bo_uncertain,1u,__ATOMIC_RELAXED);
}
static int p1567_wait_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[384];snprintf(out,sizeof(out),"version=1 kinds=%llu/%llu/%llu immediate=%llu/%llu/%llu changed_or_unverified=%llu dma_uncertain=%llu scope=private_user_surface_no_bypass",
        (unsigned long long)__atomic_load_n(&p1567_bo_kind[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1567_bo_kind[1],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1567_bo_kind[2],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1567_bo_immediate[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1567_bo_immediate[1],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1567_bo_immediate[2],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1567_bo_changed,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1567_bo_uncertain,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1567_wait_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1567_wait_stats,"A","WAIT_BO kind and completion evidence");
static uint64_t p1566_wait_all,p1566_wait_immediate,p1566_wait_slept,p1566_wait_failed,p1566_waitbo,p1566_waitbo_zero,p1566_waitbo_failed,p1566_waitbo_flush;
static uint64_t p1568_fast[4];
static uint64_t p1569_bo[7],p1569_fast_ticks,p1569_fast_samples;
void hakios_p1569_bo_missing(void);
void hakios_p1569_bo_missing(void){
    if(__atomic_load_n(&p1568_wait_on,__ATOMIC_RELAXED))__atomic_fetch_add(&p1569_bo[0],1u,__ATOMIC_RELAXED);
}
static int p1569_wait_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[448];snprintf(out,sizeof(out),"version=1 missing=%llu poll_pending=%llu deadline_pending=%llu uncertain=%llu fallback_done=%llu fallback_ticks=%llu fallback_samples=%llu fast_ticks=%llu fast_samples=%llu scope=kernel_wait_ticks_not_cpu_time",
        (unsigned long long)__atomic_load_n(&p1569_bo[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1569_bo[1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1569_bo[2],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1569_bo[3],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1569_bo[4],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1569_bo[5],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1569_bo[6],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1569_fast_ticks,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1569_fast_samples,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1569_wait_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1569_wait_stats,"A","Private wait timing and fallback classification");
bool hakios_p1568_private_ready(uint64_t seq);
/* Caller owns the BO table lock. Never block acquiring the queue lock
 * in this nested path. Same completion sequence as ordinary wait;
 * no new cache/fence contract, no userspace completion page. */
bool hakios_p1568_private_ready(uint64_t seq){
    if(!seq || !__atomic_load_n(&p1568_wait_on,__ATOMIC_RELAXED))return false;
    uint64_t begin69=(__atomic_load_n(&p1568_fast[0],__ATOMIC_RELAXED)%64u==0)?mach_absolute_time():0;
    if(!lck_mtx_try_lock(&mali_queue_lock)){
        __atomic_fetch_add(&p1568_fast[1],1u,__ATOMIC_RELAXED);return false;
    }
    unsigned why=__atomic_load_n(&p11_dma_uncertain,__ATOMIC_ACQUIRE)?3u:(mali_done_seq>=seq?0u:2u);
    lck_mtx_unlock(&mali_queue_lock);
    __atomic_fetch_add(&p1568_fast[why],1u,__ATOMIC_RELAXED);
    if(why)return false;
    if(begin69){__atomic_fetch_add(&p1569_fast_ticks,mach_absolute_time()-begin69,__ATOMIC_RELAXED);__atomic_fetch_add(&p1569_fast_samples,1u,__ATOMIC_RELAXED);}
    __atomic_fetch_add(&p1566_wait_all,1u,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p1566_wait_immediate,1u,__ATOMIC_RELAXED);
    return true;
}
static int p1568_fast_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[192];snprintf(out,sizeof(out),"version=1 hit=%llu busy=%llu pending=%llu uncertain=%llu scope=private_kernel_lock_fast_not_syscall_skip",
        (unsigned long long)__atomic_load_n(&p1568_fast[0],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1568_fast[1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1568_fast[2],__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1568_fast[3],__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1568_fast_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1568_fast_stats,"A","Private BO lock fast path");
void hakios_p1566_waitbo_observe(uint64_t seq,bool success,bool flushed);
void hakios_p1566_waitbo_observe(uint64_t seq,bool success,bool flushed){
    if(!__atomic_load_n(&p1566_wait_on,__ATOMIC_RELAXED))return;
    __atomic_fetch_add(&p1566_waitbo,1,__ATOMIC_RELAXED);
    if(!seq)__atomic_fetch_add(&p1566_waitbo_zero,1,__ATOMIC_RELAXED);
    if(!success)__atomic_fetch_add(&p1566_waitbo_failed,1,__ATOMIC_RELAXED);
    if(flushed)__atomic_fetch_add(&p1566_waitbo_flush,1,__ATOMIC_RELAXED);
}
static int p1566_wait_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[256];snprintf(out,sizeof(out),"version=1 all=%llu immediate=%llu slept=%llu failed=%llu waitbo=%llu seq0=%llu bo_failed=%llu surface_flush=%llu scope=all_waits_and_bo_subset_not_cpu_visibility",
        (unsigned long long)__atomic_load_n(&p1566_wait_all,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_wait_immediate,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1566_wait_slept,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_wait_failed,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1566_waitbo,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_waitbo_zero,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p1566_waitbo_failed,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p1566_waitbo_flush,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1566_wait_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1566_wait_stats,"A","Read-only GPU wait and surface flush counters");
static bool mali_worker_started;
extern unsigned hakios_p1543_wake_active(void);
extern void HakiosMaliP1543Owners(unsigned page,char *out,size_t size);
extern void HakiosMaliP1543Surface(char *out,size_t size);
static unsigned p1543_exec_gen,p1543_exec_dropped;
static struct {unsigned owner,jobs,failed;uint64_t service_ticks;} p1543_exec[16];
/* Queue lock already held; measure serialized submit service, not raw GPU busy. */
static void p1543_exec_note(unsigned gen,unsigned owner,uint64_t ticks,unsigned status){
    if(!gen || !owner)return;
    if(gen!=p1543_exec_gen){bzero(p1543_exec,sizeof(p1543_exec));p1543_exec_gen=gen;p1543_exec_dropped=0;}
    for(unsigned i=0;i<16;i++){
        if(!p1543_exec[i].owner)p1543_exec[i].owner=owner;
        if(p1543_exec[i].owner==owner){p1543_exec[i].jobs++;p1543_exec[i].failed+=status!=0;p1543_exec[i].service_ticks+=ticks;return;}
    }
    p1543_exec_dropped++;
}
static int p1543_gpu_exec_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&mali_queue_lock))return EBUSY;
    char out[800];size_t at=(size_t)snprintf(out,sizeof(out),"version=1 gen=%u dropped=%u scope=serialized_submit_service rows=",p1543_exec_gen,p1543_exec_dropped);
    for(unsigned i=0;i<16 && p1543_exec[i].owner && at<sizeof(out);i++){
        int n=snprintf(out+at,sizeof(out)-at,"%s%u:%u:%u:%llu",i?",":"",p1543_exec[i].owner,p1543_exec[i].jobs,p1543_exec[i].failed,(unsigned long long)p1543_exec[i].service_ticks);
        if(n<0 || (size_t)n>=sizeof(out)-at){lck_mtx_unlock(&mali_queue_lock);return EOVERFLOW;}at+=(size_t)n;
    }
    lck_mtx_unlock(&mali_queue_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1543_gpu_exec_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1543_gpu_exec_stats,"A","Wake completed serialized submit service owner:jobs:failed:ticks");
static int p1543_gpu_owner_stats(__unused struct sysctl_oid *o,__unused void *a,int b,struct sysctl_req *req){
    if(req->newptr || b<0 || b>3)return EINVAL;
    char out[600];HakiosMaliP1543Owners((unsigned)b,out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P1543_OWNER(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1543_gpu_owner##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p1543_gpu_owner_stats,"A","Wake owner:pid:task:fragment:other:live_name")
P1543_OWNER(0);P1543_OWNER(1);P1543_OWNER(2);P1543_OWNER(3);
static int p1543_surface_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[384];HakiosMaliP1543Surface(out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1543_surface_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1543_surface_stats,"A","Existing Mali IOSurface sequence wait and publication observations");
#if P1273_GPU_TRACE
/* Completed jobs only; the first successful wake is pinned separately.
 * Lock is already held on queue completion. No IRQ allocation or MMIO. */
#define P1273_GPU_ROWS 1024u
struct p1273_gpu_row {
	uint64_t seq,generation,job,tid,task,queued,began,ended,wake_begin,wake_end;
	uint32_t pid,owner,fragment,dropped,status,wake_attempt,wake_ok;
};
static struct p1273_gpu_row p1273_gpu_rows[P1273_GPU_ROWS],p1273_gpu_first_wake;
static uint64_t p1273_gpu_n,p1273_gpu_submitted;
static unsigned p1273_gpu_select;
static int
p1273_gpu_status_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,__unused int arg2,struct sysctl_req *req)
{
	char buf[256];
	lck_mtx_lock(&mali_queue_lock);
	snprintf(buf,sizeof(buf),"version=1 generation=%llu submitted=%llu completed=%llu overwritten=%llu first_wake=%llu slots=1024",
	    (unsigned long long)__atomic_load_n(&hakios_p1273_trace_generation,__ATOMIC_ACQUIRE),
	    (unsigned long long)p1273_gpu_submitted,(unsigned long long)p1273_gpu_n,
	    (unsigned long long)(p1273_gpu_n>P1273_GPU_ROWS?p1273_gpu_n-P1273_GPU_ROWS:0),
	    (unsigned long long)p1273_gpu_first_wake.seq);
	lck_mtx_unlock(&mali_queue_lock);
	return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1273_gpu_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1273_gpu_status_sysctl,"A","P12.7.3 GPU trace coverage");
static int
p1273_gpu_select_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,__unused int arg2,struct sysctl_req *req)
{
	int v=(int)__atomic_load_n(&p1273_gpu_select,__ATOMIC_ACQUIRE);
	int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
	if(e || !req->newptr)return e;
	if(v<0 || v>(int)P1273_GPU_ROWS)return EINVAL;
	if(__atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE)!=4)return EBUSY;
	__atomic_store_n(&p1273_gpu_select,(unsigned)v,__ATOMIC_RELEASE);
	return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1273_gpu_select,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1273_gpu_select_sysctl,"I","P12.7.3 GPU trace slot (1024 first wake)");
static int
p1273_gpu_page_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,__unused int arg2,struct sysctl_req *req)
{
	if(__atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE)!=4)return EBUSY;
	unsigned slot=__atomic_load_n(&p1273_gpu_select,__ATOMIC_ACQUIRE);
	struct p1273_gpu_row r;
	lck_mtx_lock(&mali_queue_lock);
	r=slot==P1273_GPU_ROWS?p1273_gpu_first_wake:p1273_gpu_rows[slot];
	lck_mtx_unlock(&mali_queue_lock);
	char buf[448];
	snprintf(buf,sizeof(buf),"version=1 slot=%u seq=%llu generation=%llu job=%llu tid=%llu task=%llu pid=%u owner=%u fragment=%u dropped=%u status=%u queued=%llu began=%llu ended=%llu wake_begin=%llu wake_end=%llu wake_attempt=%u wake_ok=%u",
	    slot,(unsigned long long)r.seq,(unsigned long long)r.generation,(unsigned long long)r.job,
	    (unsigned long long)r.tid,(unsigned long long)r.task,r.pid,r.owner,r.fragment,r.dropped,r.status,
	    (unsigned long long)r.queued,(unsigned long long)r.began,(unsigned long long)r.ended,
	    (unsigned long long)r.wake_begin,(unsigned long long)r.wake_end,r.wake_attempt,r.wake_ok);
	return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1273_gpu_page,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1273_gpu_page_sysctl,"A","P12.7.3 frozen GPU job record");
#endif

/*
 * A client whose job hung (did not end within the second, MALI_HUNG): the GPU is reset under it, as before, and the
 * client's other jobs already queued then are not run (they are counted as done, unrun): they are the same frame's,
 * built on the hung job's output, and would each hold the one queue for every other client for a second more (the
 * Astronomy wallpaper's 15 hung fragment jobs, docs/metal.md phase 7). A client whose jobs hung MALI_HANGS_REFUSED
 * times is refused from then on (hakios_mali_refused(): its submissions are answered done, unrun), until it goes
 * (hakios_mali_forget()). Under mali_queue_lock.
 */
#define MALI_OWNERS             16
#define MALI_HANGS_REFUSED      3
static struct {
	uint32_t owner, hangs;
	uint64_t drop_through;          /* its jobs up to this number are not run */
} mali_owners[MALI_OWNERS];
static uint32_t mali_dropped, mali_refused;

static int
owner_slot(uint32_t owner)
{
	for (int i = 0; owner != 0 && i < MALI_OWNERS; i++) {
		if (mali_owners[i].owner == owner) {
			return i;
		}
	}
	return -1;
}

/* (mali_queue_lock held) a job of `owner` numbered `seq` not to be run */
static bool
owner_drops(uint32_t owner, uint64_t seq)
{
	int i = owner_slot(owner);

	return i >= 0 && (seq <= mali_owners[i].drop_through || mali_owners[i].hangs >= MALI_HANGS_REFUSED);
}

/* (mali_queue_lock held) `owner`'s job hung: its jobs queued now are dropped */
static void
owner_hung(uint32_t owner)
{
	int i = owner_slot(owner);

	if (owner == 0) {
		return;
	}
	if (i < 0) {
		for (i = 0; i < MALI_OWNERS && mali_owners[i].owner != 0; i++) {
		}
		if (i == MALI_OWNERS) {
			i = (int)(owner % MALI_OWNERS);         /* (more hung clients than slots: one is forgotten) */
		}
		mali_owners[i].owner = owner;
		mali_owners[i].hangs = 0;
	}
	mali_owners[i].hangs++;
	mali_owners[i].drop_through = mali_queued_seq;
	printf("mali: client %u's job hung (%u so far): its %s\n", owner, mali_owners[i].hangs,
	    mali_owners[i].hangs >= MALI_HANGS_REFUSED ? "jobs are refused from now on" : "jobs queued now are not run");
}

/* Whether the client's jobs are refused (its jobs hung MALI_HANGS_REFUSED times). */
bool
hakios_mali_refused(uint32_t owner)
{
	bool refused;

	lck_mtx_lock(&mali_queue_lock);
	int i = owner_slot(owner);

	refused = i >= 0 && mali_owners[i].hangs >= MALI_HANGS_REFUSED;
	if (refused) {
		mali_refused++;
	}
	lck_mtx_unlock(&mali_queue_lock);
	return refused;
}

/* The client went: what was kept about it goes. */
void
hakios_mali_forget(uint32_t owner)
{
	lck_mtx_lock(&mali_queue_lock);
	int i = owner_slot(owner);

	if (i >= 0) {
		mali_owners[i].owner = 0;
	}
	lck_mtx_unlock(&mali_queue_lock);
}

/*
 * Counters for the last second, read by hakios_mali_second() for the display's fps_log (MiniIOMobileFramebuffer.cpp):
 * time the GPU ran jobs, job count, time they waited in the queue. Protected by mali_queue_lock.
 */
static uint64_t sec_busy, sec_queued;
static uint32_t sec_jobs;

/* PLL_G3D's rate as its registers say, in MHz; 26 when the G3D is on the oscillator */
static uint32_t
pll_mhz(void)
{
	uint32_t con0 = rd(cmu_g3d, PLL_CON0), m = (con0 >> 16) & 0x3ff, p = (con0 >> 8) & 0x3f, s = con0 & 7;

	if (!(con0 & MUX_SEL)) {
		return (uint32_t)(PLL_FIN_KHZ / 1000);
	}
	return p != 0 ? (uint32_t)(PLL_FIN_KHZ * m / ((uint64_t)p << s) / 1000) : 0;
}

/*
 * mali_gov=1: the GPU's clock follows its load, as drivers/power/exynos/hakios.exynos_cpufreq.c does for the cores.
 * Each GOV_WINDOW_MS, the share of that window the GPU spent running jobs is measured. The clock goes to the lowest of
 * the three rates at which that load would be at most GOV_TARGET%. It goes up at once, and down only after GOV_DOWN
 * windows in a row. It never exceeds the G3D temperature cap. The switch is pll_switch(), run between jobs and under
 * mali_job_lock, because the G3D runs from the 26 MHz oscillator while the PLL switches. Three failed switches in a
 * row stop the governor, and the clock stays where it is.
 */
#define GOV_WINDOW_MS   16
#define GOV_TARGET      50              /* percent. Low, because a frame waits for its jobs */
#define GOV_DOWN        5
#define GOV_IDLE_MS     50              /* asleep with no jobs: a window ends anyway, the clock may come down */
#define GOV_CAP1_MC     85000           /* the G3D's sensor: 455 MHz at most from here */
#define GOV_CAP2_MC     95000           /* 260 MHz from here */
#define GOV_HYST_MC     5000
#define GOV_NOT_READ_MC (-273000)
#define GOV_LEVELS      g3d_nrates
extern int32_t hakios_exynos_tmu_zone_mc(unsigned zone);       /* 2: the G3D's (hakios.exynos_tmu.c; stubs.c) */
static uint32_t mali_gov;
/* S9 diagnostic only: 5-second governor decision summaries (mali_probe=1).
 * Frame-floor tuning uses the EXISTING mali_gov_frame boot arg/sysctl.
 * Does not change PLL, BUCK6 voltage or thermal caps on its own. */
static uint32_t mali_probe;
/* P12.2: an opt-in, read-only GPU governor/job observer. All counters
 * are cumulative and nonresetting; host uses deltas across its phases.
 * 0=minimal, 1=stage counters, 2=detailed userland GL cost. The mode
 * MUST NEVER modify clock, voltage, PMU, thermal limits or frame policy. */
static uint32_t p122_diag_mode;
static uint32_t p122_enabled; /* bootarg p122=1: same bounded GPU observer overhead in ALL 0/1/2 profiles */
static volatile uint64_t p122_gov_windows, p122_gov_elapsed_ns, p122_gov_busy_ns;
static volatile uint64_t p122_gov_frame_windows, p122_gov_forced;
static volatile uint64_t p122_gov_level_ns[4], p122_gov_level_other_ns;
static volatile uint64_t p122_job_count, p122_job_queued_us, p122_job_exec_us;
static volatile uint64_t p122_job_q_max_us, p122_job_e_max_us;
static volatile uint64_t p122_job_q_hist[8], p122_job_e_hist[8];

static int
p122_diag_mode_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    int value=(int)__atomic_load_n(&p122_diag_mode,__ATOMIC_RELAXED);
    int error=sysctl_io_number(req,value,sizeof(value),&value,NULL);
    if(error || req->newptr==NULL) return error;
    if(!s9_p122_mode_valid(value)) return EINVAL;
    if(value != 0 && __atomic_load_n(&p122_enabled,__ATOMIC_RELAXED)!=1) return EPERM;
    __atomic_store_n(&p122_diag_mode,(uint32_t)value,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p122_diag_mode,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,
    NULL,0,p122_diag_mode_sysctl,"I",
    "P12.2 profiler only: 0 minimal,1 stage,2 GL-call detailed; no policy writes");

static int
p122_gpu_stats_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    char buf[1536];
    int n=snprintf(buf,sizeof(buf),
        "version=3 mode=%u enabled=%u source=GPU_governor_job_cumulative "
        "windows=%llu busy_ns=%llu elapsed_ns=%llu frames=%llu forced=%llu "
        "level260_ns=%llu level455_ns=%llu level572_ns=%llu level598_ns=%llu other_ns=%llu "
        "jobs=%llu queue_us=%llu run_us=%llu queue_max_us=%llu run_max_us=%llu "
        "q_bins_le250_500_1000_2000_4000_8000_16000_gt16000=",
        __atomic_load_n(&p122_diag_mode,__ATOMIC_ACQUIRE),
        __atomic_load_n(&p122_enabled,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_windows,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_busy_ns,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_elapsed_ns,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_frame_windows,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_forced,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_level_ns[0],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_level_ns[1],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_level_ns[2],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_level_ns[3],__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_gov_level_other_ns,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_job_count,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_job_queued_us,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_job_exec_us,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_job_q_max_us,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p122_job_e_max_us,__ATOMIC_RELAXED));
    if(n<0 || n>=(int)sizeof(buf)-290) return EINVAL;
    for(unsigned i=0;i<8;i++) {
        n+=snprintf(buf+n,sizeof(buf)-(size_t)n,"%s%llu",i?",":"",
            (unsigned long long)__atomic_load_n(&p122_job_q_hist[i],__ATOMIC_RELAXED));
    }
    n+=snprintf(buf+n,sizeof(buf)-(size_t)n," e_bins=");
    for(unsigned i=0;i<8;i++) {
        n+=snprintf(buf+n,sizeof(buf)-(size_t)n,"%s%llu",i?",":"",
            (unsigned long long)__atomic_load_n(&p122_job_e_hist[i],__ATOMIC_RELAXED));
    }
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p122_gpu_stats,
    CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,
    NULL,0,p122_gpu_stats_sysctl,"A",
    "P12.2 read-only cumulative GPU DVFS, frame floor and queue/execute histogram");

static void
p122_job_latency(uint64_t queued_us,uint64_t run_us)
{
    __atomic_fetch_add(&p122_job_count,1,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p122_job_queued_us,queued_us,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p122_job_exec_us,run_us,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p122_job_q_hist[s9_p122_bucket_us(queued_us)],1,__ATOMIC_RELAXED);
    __atomic_fetch_add(&p122_job_e_hist[s9_p122_bucket_us(run_us)],1,__ATOMIC_RELAXED);
    uint64_t prev=__atomic_load_n(&p122_job_q_max_us,__ATOMIC_RELAXED);
    while(queued_us>prev && !__atomic_compare_exchange_n(&p122_job_q_max_us,&prev,queued_us,
        false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
    prev=__atomic_load_n(&p122_job_e_max_us,__ATOMIC_RELAXED);
    while(run_us>prev && !__atomic_compare_exchange_n(&p122_job_e_max_us,&prev,run_us,
        false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
}

/* P3 is read-only: PMU/CMU registers are outside the GPU power domain.
 * Optional p3rail=1 reads BUCK6 with ACPM only once per 30s; default
 * does not touch the PMIC at all. No power sequencing, clock, voltage
 * or thermal limit is modified by the probe. */
static uint32_t p3power, p3rail;
static uint64_t p3rail_since;
static uint8_t p3rail_vsel, p3rail_ctrl;
static bool p3rail_valid;
static uint64_t gov_probe_since, gov_probe_busy, gov_probe_elapsed;
static uint32_t gov_probe_windows, gov_probe_frames, gov_probe_floor_forced, gov_probe_thermal;
/*
 * mali_gov_frame=<MHz> (also kern.hakios.mali_gov_frame): the clock floor while frames are coming. A frame is one given
 * to the display (hakios_mali_frame(), present() in MiniIOMobileFramebuffer.cpp) within the last GOV_FRAME_MS. The GPU
 * then runs at least at the lowest rate that is this fast, whatever the load says, and still under the temperature cap.
 * The render thread waits for a frame's jobs. A GPU at 260 MHz that is busy a third of the time would finish a frame
 * later than one at 572 MHz, though the load alone would keep it at 260. 0: no floor.
 */
#define GOV_FRAME_MS    100
static uint32_t gov_frame_mhz = 572;
static bool gov_on;
static uint64_t gov_frame_last;
/* P12.3 trial is independent from the existing p122 diagnostic mode.
 * Deadline is absolute, max 30s; never changes configured gov_frame_mhz.
 * Frame cadence evidence is collected from actual display presents. */
static uint64_t p123_floor_until, p123_gap_ms, p123_present_count;
static uint64_t p1231_hash_until;
static uint32_t p123_static_streak;
static uint64_t p123_eligible_windows, p123_bypass_windows;
extern uint64_t hakios_exynos_tmu_age_ms(void);

/* Touch producer only revokes leases; no fake present, no MMIO or clock
 * write here. Normal governor restores its stock floor on the next window. */
void hakios_p124_gpu_touch(void);
void
hakios_p124_gpu_touch(void)
{
    if(__atomic_load_n(&p123_floor_until,__ATOMIC_RELAXED) &&
        __atomic_exchange_n(&p123_floor_until,0,__ATOMIC_ACQ_REL)){
        __atomic_store_n(&p123_static_streak,0,__ATOMIC_RELEASE);
        __atomic_fetch_add(&p123_bypass_windows,1,__ATOMIC_RELAXED);
    }
    if(__atomic_load_n(&p1231_hash_until,__ATOMIC_RELAXED))
        __atomic_store_n(&p1231_hash_until,0,__ATOMIC_RELEASE);
}
static bool
p123_floor_active(uint64_t now)
{
    uint64_t until=__atomic_load_n(&p123_floor_until,__ATOMIC_ACQUIRE);
    return s9_p123_trial_active(now,until);
}
static unsigned
p1231_floor_refusal(uint64_t now)
{
    unsigned mask=0;
    if(!__atomic_load_n(&p122_enabled,__ATOMIC_ACQUIRE))mask|=1;
    if(!mali_gov || !gov_on)mask|=2;
    if(mali_dvs)mask|=4;
    if(!s9_p1231_rates_valid(g3d_nrates,
        g3d_nrates>0?g3d_rates[0].mhz:0,
        g3d_nrates>1?g3d_rates[1].mhz:0,
        g3d_nrates>2?g3d_rates[2].mhz:0,
        g3d_nrates>3?g3d_rates[3].mhz:0))mask|=8;
    if(gov_frame_mhz!=450)mask|=16;
    if(hakios_display_requested_on()!=1)mask|=32;
    if(!hakios_p123_input_quiet(now))mask|=64;
    int32_t temp=hakios_exynos_tmu_zone_mc(2);
    int32_t big=hakios_exynos_tmu_zone_mc(0),lit=hakios_exynos_tmu_zone_mc(1);
    if(hakios_exynos_tmu_age_ms()>2000 || temp<0 || temp>=72000 ||
        big<0 || big>=76000 || lit<0 || lit>=70000)mask|=128;
    return mask;
}
static int
p123_floor_mode_sysctl(__unused struct sysctl_oid *oidp,
    __unused void *arg1,__unused int arg2,struct sysctl_req *req)
{
    int v=p123_floor_active(mach_absolute_time())?1:0;
    int error=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(error || req->newptr==NULL)return error;
    if(v!=0 && v!=1)return EINVAL;
    if(v==0){
        __atomic_store_n(&p123_floor_until,0,__ATOMIC_RELEASE);
        return 0;
    }
    uint64_t now=mach_absolute_time(),span=0;
    unsigned refusal=p1231_floor_refusal(now);
    if(refusal){
        say("p1231-floor: arm_refused mask=0x%x rates=%u floor=%u\n",
            refusal,g3d_nrates,gov_frame_mhz);
        return EPERM;
    }
    /* No extension of an already armed trial; restore0 before rearm. */
    if(p123_floor_active(now) || s9_p123_trial_active(now,__atomic_load_n(&p1231_hash_until,__ATOMIC_ACQUIRE)))return EBUSY;
    nanoseconds_to_absolutetime(30ull*NSEC_PER_SEC,&span);
    __atomic_store_n(&p123_floor_until,now+span,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p123_floor_mode,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,
    NULL,0,p123_floor_mode_sysctl,"I",
    "P12.3 30-second lower-only adaptive frame-floor experiment, default 0");
static int
p123_floor_stats_sysctl(__unused struct sysctl_oid *oidp,
    __unused void *arg1,__unused int arg2,struct sysctl_req *req)
{
    uint64_t now=mach_absolute_time();
    char buf[512];
    snprintf(buf,sizeof(buf),
        "version=1 active=%u configured_floor=%u quiet=%u display=%d "
        "streak=%u gap_ms=%llu eligible=%llu bypass=%llu presents=%llu last_present_ticks=%llu now_ticks=%llu rates=%u refusal_mask=%u",
        p123_floor_active(now)?1u:0u,gov_frame_mhz,
        hakios_p123_input_quiet(now)?1u:0u,hakios_display_requested_on(),
        __atomic_load_n(&p123_static_streak,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p123_gap_ms,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p123_eligible_windows,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p123_bypass_windows,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p123_present_count,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&gov_frame_last,__ATOMIC_RELAXED),
        (unsigned long long)now,g3d_nrates,p1231_floor_refusal(now));
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p123_floor_stats,
    CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,
    NULL,0,p123_floor_stats_sysctl,"A",
    "P12.3 adaptive frame-floor evidence and monotonic display-present stamps");
/* P12.3.1: separate checksum experiment, readback expires even with no frames.
 * P12.4: 0 legacy, 2 fast 4-lane; scalar mode1 is refused (thermal stop).
 * No clock/rail/panel changes. Fast mode expires in 30 seconds. */
static uint32_t p1231_hash_value;
static int
p1231_hash_mode_sysctl(__unused struct sysctl_oid *oidp,
    __unused void *arg1,__unused int arg2,struct sysctl_req *req)
{
    uint64_t now=mach_absolute_time();
    uint64_t until=__atomic_load_n(&p1231_hash_until,__ATOMIC_ACQUIRE);
    if(until && (!s9_p123_trial_active(now,until) || p1231_floor_refusal(now))){
        __atomic_store_n(&p1231_hash_until,0,__ATOMIC_RELEASE);
        until=0;
    }
    int v=until?(int)__atomic_load_n(&p1231_hash_value,__ATOMIC_RELAXED):0;
    int error=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(error || req->newptr==NULL)return error;
    if(v!=0 && v!=2)return EINVAL;
    if(v==0){
        __atomic_store_n(&p1231_hash_until,0,__ATOMIC_RELEASE);
        return 0;
    }
    if(p1231_floor_refusal(now) || p123_floor_active(now))return EPERM;
    if(s9_p123_trial_active(now,until))return EBUSY;
    uint64_t span=0;
    nanoseconds_to_absolutetime(30ull*NSEC_PER_SEC,&span);
    __atomic_store_n(&p1231_hash_value,(uint32_t)v,__ATOMIC_RELAXED);
    __atomic_store_n(&p1231_hash_until,now+span,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1231_hash_mode,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,
    NULL,0,p1231_hash_mode_sysctl,"I",
    "P12.4 bounded IOSurface checksum A/B, 0 legacy 2 fast");
SYSCTL_UINT(_kern_hakios, OID_AUTO, mali_gov_frame, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gov_frame_mhz, 0,
    "the GPU's clock while frames come, MHz at least (mali_gov=1; 0: none)");

void hakios_mali_frame(void);
void
hakios_mali_frame(void)
{
	uint64_t now=mach_absolute_time();
	uint64_t previous=__atomic_exchange_n(&gov_frame_last,now,__ATOMIC_ACQ_REL);
	if(__atomic_load_n(&p122_enabled,__ATOMIC_RELAXED)){
		uint64_t gap=0;
		if(previous && now>=previous)absolutetime_to_nanoseconds(now-previous,&gap);
		gap/=NSEC_PER_MSEC;
		__atomic_store_n(&p123_gap_ms,gap,__ATOMIC_RELAXED);
		uint32_t old=__atomic_load_n(&p123_static_streak,__ATOMIC_RELAXED);
		__atomic_store_n(&p123_static_streak,s9_p123_frame_streak(old,gap),__ATOMIC_RELEASE);
		__atomic_fetch_add(&p123_present_count,1,__ATOMIC_RELAXED);
	}
	hakios_exynos_bus_busy();       /* bus_max=2: the memory bus at its top while frames come (hakios.exynos_acpm.c) */
}
static unsigned gov_level, gov_cap = G3D_RATES_MOST - 1, gov_down, gov_failed;
/* gov_dvs is declared alongside power-transition ownership above. */

/* B6OUT for a level under mali_dvs: the APM's voltage + the margin, rounded up, between the floor and 950 mV */
static uint8_t
gov_vsel(unsigned level)
{
	uint32_t uv = g3d_rates[level].uv + mali_dvs_margin, vsel;

	uint32_t floor = p1277_dvs_live ? p12_dvs_floor_uv : mali_dvs_floor;
	uv = uv < floor ? floor : uv;
	vsel = uv <= 300000 ? 0 : (uv - 300000 + 6249) / 6250;
	return (uint8_t)(vsel > B6OUT_MOST ? B6OUT_MOST : vsel);
}
static uint64_t gov_since, gov_busy;
static uint32_t gov_switches, gov_ups, gov_downs, gov_capped;

/* which of the rates PLL_G3D runs at; GOV_LEVELS when none */
static unsigned
gov_level_now(void)
{
	for (unsigned i = 0; i < GOV_LEVELS; i++) {
		if (pll_is(&g3d_rates[i])) {
			return i;
		}
	}
	return GOV_LEVELS;
}

static void
gov_start(void)
{
	if (!mali_gov) {
		return;
	}
	if (!mali_pll || !mali_acpm || !acpm_ok || (gov_level = gov_level_now()) >= GOV_LEVELS) {
		say("mali: mali_gov=1: not started (mali_pll=%u, mali_acpm=%u, ACPM %s, PLL_G3D %s one of the three rates)\n",
		    mali_pll, mali_acpm, acpm_ok ? "answers" : "does not answer", gov_level < GOV_LEVELS ? "at" : "NOT at");
		return;
	}
	if (!PE_parse_boot_argn("mali_gov_frame", &gov_frame_mhz, sizeof(gov_frame_mhz)) && g3d_nrates > 3) {
		gov_frame_mhz = g3d_rates[g3d_nrates - 1].mhz;  /* mali_max: frames at the top */
	}
	gov_cap = GOV_LEVELS - 1;
	if (mali_dvs) {
		gov_dvs = true;
		for (unsigned i = 0; i < GOV_LEVELS; i++) {
			gov_dvs = gov_dvs && g3d_rates[i].uv != 0;
		}
		if (!gov_dvs) {
			say("mali: mali_dvs=1: not every level has the APM's voltage: BUCK6 stays at 950 mV\n");
		} else if (!rail_set(gov_vsel(gov_level))) {
			gov_dvs = false;
			(void)rail_set(B6OUT_950MV);
			say("mali: mali_dvs=1: BUCK6 not set for %u MHz: it stays at 950 mV, no DVS\n", g3d_rates[gov_level].mhz);
		} else {
			for (unsigned i = 0; i < GOV_LEVELS; i++) {
				say("mali: mali_dvs=1: %u MHz at B6OUT %#x = %u mV (the APM's %u uV + %u, at least %u)\n",
				    g3d_rates[i].mhz, gov_vsel(i), 300 + gov_vsel(i) * 25 / 4, g3d_rates[i].uv, mali_dvs_margin,
				    mali_dvs_floor);
			}
		}
	}
	gov_on = true;
	gov_since = mach_absolute_time();
	gov_probe_since = gov_since;
	if (mali_probe) {
		say("mali-probe: enabled (five-second summaries); framefloor=%u MHz, dvs=%u, thermal caps intact\n",
		    gov_frame_mhz, gov_dvs ? 1 : 0);
	}
	say("mali: mali_gov=1: the GPU's clock follows its load from %u MHz: %u%% of a %u ms window wanted at most; no more "
	    "than %u MHz from %d C on the G3D's sensor, %u MHz from %d C\n", g3d_rates[gov_level].mhz, GOV_TARGET, GOV_WINDOW_MS,
	    g3d_rates[1].mhz, GOV_CAP1_MC / 1000, g3d_rates[0].mhz, GOV_CAP2_MC / 1000);
}

static void
gov_set(unsigned level)
{
    bool switched;
    lck_mtx_lock(&mali_job_lock); uint64_t hold82=p1582_hold_begin(P1582_GOV);
    if (level == gov_level || level >= GOV_LEVELS || gov_level >= GOV_LEVELS ||
        !gov_on || !p1272_mmio_ok()) {
        p1582_hold_end(P1582_GOV,hold82);lck_mtx_unlock(&mali_job_lock);return;
    }
    /* Voltage first on increase, clock first on decrease. The Rev7 pilot
     * validates every supported OPP against its fixed 850mV floor. */
    if (gov_dvs && level > gov_level && gov_vsel(level) > gov_vsel(gov_level) &&
        !rail_set(gov_vsel(level))) {
        say("mali: mali_dvs: BUCK6 not raised for %u MHz: no switch\n",g3d_rates[level].mhz);
        p1582_hold_end(P1582_GOV,hold82);lck_mtx_unlock(&mali_job_lock);return;
    }
    pll_quiet=true;
    switched=pll_switch(&g3d_rates[level]);
    pll_quiet=false;
    if (switched && gov_dvs && level < gov_level && gov_vsel(level)<gov_vsel(gov_level)) {
        if (!rail_set(gov_vsel(level))) {
            gov_dvs=false;
            p1606_gpu_dvs_active=false;
            if (!rail_set(B6OUT_950MV)) {
                g3d_lab_gpu_safe=false;
                __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
                g3d_lab_trip(5);
            }
        }
    }
    if (switched) {
        gov_ups += level > gov_level;
        gov_downs += level < gov_level;
        gov_level=level;gov_switches++;gov_failed=0;
        p1582_hold_end(P1582_GOV,hold82);lck_mtx_unlock(&mali_job_lock);return;
    }
    if(p1277_dvs_live)(void)p1277_dvs_fallback_locked();
    if ((gov_level=gov_level_now())>=GOV_LEVELS || ++gov_failed>=3) {
        gov_on=false;
        if(gov_dvs) {
            gov_dvs=false;
            p1606_gpu_dvs_active=false;
            if(!p1272_power_present() || !rail_set(B6OUT_950MV)) {
                g3d_lab_gpu_safe=false;
                __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
                g3d_lab_trip(5);
            }
        }
        say("mali: mali_gov: PLL_G3D did not switch to %u MHz (%u times in a row; it runs at %u MHz): the governor stops\n",
            g3d_rates[level].mhz,gov_failed,pll_mhz());
    }
    p1582_hold_end(P1582_GOV,hold82);lck_mtx_unlock(&mali_job_lock);
}

/* `busy` more of the GPU's time at `now` (mach_absolute_time); a window that has ended decides. No locks held. */
static void
gov_window(uint64_t now, uint64_t busy)
{
	uint64_t window, elapsed, window_busy;
	unsigned want, cap;
	uint32_t load;
	int32_t mc;
	bool had_frame = false, floor_forced = false;

	if (!gov_on) {
		return;
	}
	gov_busy += busy;
	nanoseconds_to_absolutetime((uint64_t)GOV_WINDOW_MS * NSEC_PER_MSEC, &window);
	elapsed = now - gov_since;
	if (elapsed < window) {
		return;
	}
	window_busy = gov_busy;
	load = (uint32_t)(gov_busy >= elapsed ? 100 : gov_busy * 100 / elapsed);
	gov_since = now;
	gov_busy = 0;
	mc = hakios_exynos_tmu_zone_mc(2);
	cap = GOV_LEVELS - 1;
	if (mc != GOV_NOT_READ_MC) {
		if (mc >= GOV_CAP1_MC || (gov_cap <= 1 && mc >= GOV_CAP1_MC - GOV_HYST_MC)) {
			cap = 1;
		}
		if (mc >= GOV_CAP2_MC || (gov_cap == 0 && mc >= GOV_CAP2_MC - GOV_HYST_MC)) {
			cap = 0;
		}
	}
	if(hakios_p12714_enabled()){
        unsigned stale=mc<1000 || hakios_exynos_tmu_age_ms()>2000;
        unsigned thermal=p14_gpu_cap(mc,stale,gov_cap);
        if(thermal<4)cap=MIN(cap,thermal);
        /* Same TMU generation as the CPU/FPS coordinator, lower-only. */
        cap=MIN(cap,hakios_p152_gpu_cap());
        if(stale || mc>=72000)p14_gpu_floor_suppressed=1;
        else if(mc<68000)p14_gpu_floor_suppressed=0;
    }
	if (cap != gov_cap) {
		say("mali: mali_gov: the G3D at %d.%d C: %u MHz at most now\n", mc / 1000, mc % 1000 / 100, g3d_rates[cap].mhz);
		gov_capped += cap < gov_cap;
		gov_cap = cap;
	}
	for (want = 0; want + 1 < GOV_LEVELS &&
	    (uint64_t)load * g3d_rates[gov_level].mhz > (uint64_t)GOV_TARGET * g3d_rates[want].mhz; want++) {
	}
	/* Revoke a trial on real input, display loss or unavailable/hot TMU.
	 * Do not wait for another host command or silently rearm on wake. */
	if(p123_floor_active(now) && p1231_floor_refusal(now)){
		__atomic_store_n(&p123_floor_until,0,__ATOMIC_RELEASE);
		__atomic_fetch_add(&p123_bypass_windows,1,__ATOMIC_RELAXED);
	}
	/* (mali_gov_frame: frames coming, the floor) */
	if (gov_frame_mhz != 0) {
		uint64_t last = __atomic_load_n(&gov_frame_last, __ATOMIC_RELAXED), span;

		nanoseconds_to_absolutetime((uint64_t)GOV_FRAME_MS * NSEC_PER_MSEC, &span);
		if (last != 0 && now >= last && now - last < span) {
			unsigned floor = 0;

			had_frame = true;

			uint32_t effective_floor=gov_frame_mhz;
            if(p12_floor_policy && !p1277_dvs_live && gov_frame_mhz==450){
                /* Never lower the load governor's own demand. Input or fast frames restore stock. */
                uint64_t age=0;absolutetime_to_nanoseconds(now-last,&age);
                bool quiet=s9_p123_floor_eligible(1,hakios_display_requested_on(),hakios_p123_input_quiet(now),hakios_exynos_tmu_age_ms()<=2000,mc,__atomic_load_n(&p123_static_streak,__ATOMIC_ACQUIRE),__atomic_load_n(&p123_gap_ms,__ATOMIC_RELAXED),age/NSEC_PER_MSEC,load);
                /* Only a separate 338MHz pilot may relax the static cadence
                 * guard, after touch release and consecutive timely presents.
                 * The ordinary load demand, down hysteresis and thermal cap win. */
                bool anim=false;
                if(!quiet && p13_anim_policy && p12_floor_policy==338){
                    uint64_t gap=__atomic_load_n(&p123_gap_ms,__ATOMIC_RELAXED);
                    unsigned reason=(hakios_display_requested_on()!=1?1u:0u) |
                        (!hakios_p12713_anim_ready(now)?2u:0u) |
                        (hakios_exynos_tmu_age_ms()>2000 || mc<0 || mc>=70000?4u:0u) |
                        (gap<11 || gap>22 || age/NSEC_PER_MSEC>25?8u:0u) |
                        (load>12?16u:0u);
                    p13_anim_reason=reason;anim=reason==0;
                    if(anim)p13_anim_hits++;else p13_anim_bypass++;
                }
                if(quiet || anim){effective_floor=p12_floor_policy;p12_floor_hits++;}else p12_floor_bypass++;
            }
            p12_floor_effective=effective_floor;
			if(p123_floor_active(now)){
				uint64_t age=0;
				absolutetime_to_nanoseconds(now-last,&age);
				bool eligible=s9_p123_floor_eligible(1,hakios_display_requested_on(),
				    hakios_p123_input_quiet(now),hakios_exynos_tmu_age_ms()<=2000,
				    mc,__atomic_load_n(&p123_static_streak,__ATOMIC_ACQUIRE),
				    __atomic_load_n(&p123_gap_ms,__ATOMIC_RELAXED),
				    age/NSEC_PER_MSEC,load);
				if(eligible){
					/* Relax ONLY the presentation floor. Load target,
					 * voltage policy, thermal cap and down hysteresis unchanged. */
					effective_floor=0;
					__atomic_fetch_add(&p123_eligible_windows,1,__ATOMIC_RELAXED);
				}else __atomic_fetch_add(&p123_bypass_windows,1,__ATOMIC_RELAXED);
			}
			if(p14_gpu_floor_suppressed){
                effective_floor=0;p14_gpu_suppressed_windows++;
            }
            p14_gpu_last_floor=effective_floor;
            p12_floor_effective=effective_floor;
			while (floor + 1 < GOV_LEVELS && g3d_rates[floor].mhz < effective_floor) {
				floor++;
			}
			floor_forced = want < floor;
			want = want < floor ? floor : want;
		}
	}
	/* P12.2 diagnostic-only counters: sampled at existing governor cadence,
	 * no policy changes, extra clocks, or per-frame console prints. */
	if (__atomic_load_n(&p122_enabled,__ATOMIC_RELAXED) == 1) {
		uint64_t elapsed_ns=0,busy_ns=0;
		absolutetime_to_nanoseconds(elapsed,&elapsed_ns);
		absolutetime_to_nanoseconds(window_busy,&busy_ns);
		__atomic_fetch_add(&p122_gov_windows,1,__ATOMIC_RELAXED);
		__atomic_fetch_add(&p122_gov_elapsed_ns,elapsed_ns,__ATOMIC_RELAXED);
		__atomic_fetch_add(&p122_gov_busy_ns,busy_ns,__ATOMIC_RELAXED);
		if(had_frame)__atomic_fetch_add(&p122_gov_frame_windows,1,__ATOMIC_RELAXED);
		if(floor_forced)__atomic_fetch_add(&p122_gov_forced,1,__ATOMIC_RELAXED);
		unsigned bucket=gov_level<GOV_LEVELS?s9_p1231_rate_bucket(g3d_rates[gov_level].mhz):4;
		if(bucket<4)__atomic_fetch_add(&p122_gov_level_ns[bucket],elapsed_ns,__ATOMIC_RELAXED);
		else __atomic_fetch_add(&p122_gov_level_other_ns,elapsed_ns,__ATOMIC_RELAXED);
	}
	want = want > cap ? cap : want;
	if (want > gov_level || gov_level > cap) {
		gov_down = 0;
		gov_set(want);
	} else if (want < gov_level) {
		if (++gov_down >= GOV_DOWN) {
			gov_down = 0;
			gov_set(want);
		}
	} else {
		gov_down = 0;
	}
	if (mali_probe) {
		uint64_t interval, uptime_ns;

		gov_probe_windows++;
		gov_probe_elapsed += elapsed;
		gov_probe_busy += window_busy;
		gov_probe_frames += had_frame;
		gov_probe_floor_forced += floor_forced;
		gov_probe_thermal += cap < GOV_LEVELS - 1;
		nanoseconds_to_absolutetime(5ull * NSEC_PER_SEC, &interval);
		if (now - gov_probe_since >= interval && gov_probe_windows != 0) {
			absolutetime_to_nanoseconds(now, &uptime_ns);
			say("mali-probe: up=%llums windows=%u busy=%llu%% frame_windows=%u floor_forced=%u "
			    "thermal_windows=%u framefloor=%uMHz clock=%uMHz level=%u cap=%uMHz g3d=%dmc "
			    "switches=%u rises=%u falls=%u dvs=%u\n",
			    uptime_ns / NSEC_PER_MSEC, gov_probe_windows,
			    gov_probe_elapsed ? (gov_probe_busy >= gov_probe_elapsed ? 100 :
			    gov_probe_busy * 100 / gov_probe_elapsed) : 0, gov_probe_frames,
			    gov_probe_floor_forced, gov_probe_thermal, gov_frame_mhz,
			    gov_level < GOV_LEVELS ? g3d_rates[gov_level].mhz : 0,
			    gov_level, g3d_rates[gov_cap].mhz, mc,
			    gov_switches, gov_ups, gov_downs, gov_dvs ? 1 : 0);
			if (p3power && pmu != 0 && cmu_g3d != 0) {
				uint64_t frame_age_ns=0, job_age_ns=0;
				const uint64_t frame_last=__atomic_load_n(&gov_frame_last,__ATOMIC_RELAXED);
				const uint64_t job_last=__atomic_load_n(&g3d_last_busy,__ATOMIC_RELAXED);
				const uint32_t domain_status=rd(pmu,PMU_G3D_STATUS);
				const uint32_t domain_config=rd(pmu,PMU_G3D_CONFIGURATION);
				const uint32_t pll0=rd(cmu_g3d,PLL_CON0);
				const uint32_t mux=rd(cmu_g3d,MUX_G3D_USER);
				if(frame_last && now>=frame_last)absolutetime_to_nanoseconds(now-frame_last,&frame_age_ns);
				if(job_last && now>=job_last)absolutetime_to_nanoseconds(now-job_last,&job_age_ns);
				/* This extra ACPM read is separate/opt-in, never a write. */
				if(p3rail && acpm_ok) {
					uint64_t span;
					nanoseconds_to_absolutetime(30ull*NSEC_PER_SEC,&span);
					if(p3rail_since==0 || now-p3rail_since>=span) {
						uint8_t control=0,voltage=0;
						const int err1=hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC,B6CTRL,&control);
						const int err2=err1==0 ? hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC,B6OUT,&voltage) : err1;
						p3rail_since=now;
						p3rail_valid=err2==0;
						if(p3rail_valid){p3rail_ctrl=control;p3rail_vsel=voltage;}
					}
				}
				say("mali-power: up=%llums domain=%u status=%#x config=%#x awake=%u sleep=%u pll_en=%u pll_stable=%u mux=%u clock=%uMHz frame_age_ms=%llu job_age_ms=%llu frame_valid=%u job_valid=%u framefloor=%uMHz dvs=%u rail_read=%u rail_valid=%u rail_ctrl=%#x rail_mv_last=%u\n",
				    uptime_ns / NSEC_PER_MSEC,(domain_status&G3D_ON)==G3D_ON?1:0,domain_status,domain_config,
				    g3d_awake?1:0,g3d_sleep?1:0,(pll0&PLL_ENABLE)?1:0,(pll0&PLL_STABLE)?1:0,
				    (mux&MUX_SEL)?1:0,gov_level<GOV_LEVELS?g3d_rates[gov_level].mhz:0,
				    frame_age_ns/NSEC_PER_MSEC,job_age_ns/NSEC_PER_MSEC,frame_last?1:0,job_last?1:0,
				    gov_frame_mhz,gov_dvs?1:0,p3rail?1:0,p3rail_valid?1:0,p3rail_ctrl,
				    p3rail_valid?(300u+(unsigned)p3rail_vsel*25u/4u):0u);
			}
			gov_probe_since = now;
			gov_probe_windows = gov_probe_frames = gov_probe_floor_forced = gov_probe_thermal = 0;
			gov_probe_busy = gov_probe_elapsed = 0;
		}
	}
}

/* Rev7 deliberately starts at a conservative fixed 850mV floor across
 * ALL advertised governor OPPs. Reject unknown/too-high rates; do not
 * derive permission from the nominal clock alone. Called under job lock. */
static bool
p1277_dvs_table_ok(void)
{
    if (!mali_acpm || !acpm_ok || !g3d_nrates || g3d_nrates > G3D_RATES_MOST || mali_dvs_margin<25000u) return false;
    for (unsigned i=0;i<GOV_LEVELS;i++) {
        if (!g3d_rates[i].uv || (uint64_t)g3d_rates[i].uv + mali_dvs_margin > p12_dvs_floor_uv) return false;
    }
    return true;
}
static bool
p1277_dvs_fallback_locked(void)
{
    p1277_dvs_live=0; gov_dvs=false; p1277_dvs_failed=1;
    rail_changed=true; /* even a failed write may have changed hardware */
    if (acpm_ok && b6out_known && rail_set(B6OUT_950MV)) {
        rail_changed=true; p1277_dvs_last_vsel=B6OUT_950MV;
        return true;
    }
    g3d_lab_gpu_safe=false;
    __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
    g3d_lab_trip(5);
    return false;
}
/* After a runtime power-on the PLL is at mali_mhz (step 2), not at the level the governor last chose. */
static bool
gov_rebase(void)
{
    if (!gov_on) return !p1277_dvs_live || p1277_dvs_fallback_locked();
    gov_level = gov_level_now();
    gov_since = mach_absolute_time();
    gov_busy = 0;
    gov_down = 0;
    if (gov_level >= GOV_LEVELS) {
        gov_on=false;
        if(p1277_dvs_live)return p1277_dvs_fallback_locked();
        if(gov_dvs){gov_dvs=false;p1606_gpu_dvs_active=false;return rail_set(B6OUT_950MV);}
        return true;
    }
    if (p1277_dvs_live) {
        if(hakios_p12714_enabled() && (hakios_p12714_frame_budget()!=60 ||
           hakios_exynos_tmu_zone_mc(2)>=70000 || hakios_exynos_tmu_age_ms()>2000))
            return p1277_dvs_fallback_locked();
        if (!p1272_power_present()) { (void)p1277_dvs_fallback_locked(); return false; }
        if (gov_level >= GOV_LEVELS || !p1277_dvs_table_ok())return p1277_dvs_fallback_locked();
        if (!rail_set(gov_vsel(gov_level))) return p1277_dvs_fallback_locked();
        rail_changed=true;
        p1277_dvs_last_vsel=gov_vsel(gov_level);
        p1277_dvs_rebase_count++;
        say("p12713-dvs-wake: at=%llu rebase=%u mhz=%u readback_vsel=%u valid=%u target_vsel=%u\n",
            (unsigned long long)p12_rail_at,p1277_dvs_rebase_count,g3d_rates[gov_level].mhz,
            p12_rail_vsel,p12_rail_valid,p1277_dvs_last_vsel);
    } else if (gov_dvs) {
        /* Legacy / P1606 DVS too must not index an unknown OPP after power-on. */
        if (gov_level >= GOV_LEVELS || !rail_set(gov_vsel(gov_level))) {
            gov_dvs=false;
            p1606_gpu_dvs_active=false;
            if (!rail_set(B6OUT_950MV)) return false;
        }
    }
    return true;
}

/*
 * g3d_sleep=1: called by the job worker when its queue is empty, every GOV_IDLE_MS. A frame on the panel is the display
 * being on: a static screen still presents about ten a second (the fps_log's own measurement), so `g3d_sleep_ms` with
 * no frame is the display-off case. The job timestamp is the other half; both must be older than the grace. Taking
 * mali_job_lock keeps a submission or an MMU update out while the power goes. A job queued after the check is not lost:
 * the worker calls g3d_ensure_on() before it submits.
 */
static uint64_t
g3d_lab_age_ms(uint64_t now, uint64_t last)
{
	uint64_t ns;
	if (last == 0)
		return UINT64_MAX;        /* never observed: no recent activity */
	if (now < last)
		return 0;
	absolutetime_to_nanoseconds(now - last, &ns);
	return ns / NSEC_PER_MSEC;
}

/*
 * Recheck BOTH activity timestamps and the queue under mali_job_lock.
 * A new enqueue after the queue check can still wake the worker; its
 * first job will run g3d_ensure_on before touching the GPU. The 10fps
 * static panel never meets the >=1.5s long-quiet condition.
 */
static unsigned p1547_gpu_thermal_mask(void){
    int b=hakios_exynos_tmu_zone_mc(0),l=hakios_exynos_tmu_zone_mc(1),g=hakios_exynos_tmu_zone_mc(2),bat=hakios_battery_temperature();
    return (b<=0 || b>=67000?2u:0u) | (l<=0 || l>=66000?4u:0u) |
        (g<=0 || g>=68000?8u:0u) | (bat<=0 || bat>=45?16u:0u) |
        (hakios_exynos_tmu_age_ms()>2000?32u:0u);
}
static bool p1537_gpu_thermal(void){return p1547_gpu_thermal_mask()==0;}
static void
g3d_idle_gate(void)
{
	uint64_t now, frame_age, job_age;
	uint32_t gate_mode, ms, state;
	enum s9_g3d_lab_reason reason;
	bool queued;
    unsigned shadow_ticket=0;
    uint64_t shadow_quiet=0, shadow_wake=0, shadow_first=0, shadow_at=0;
    struct p1596_gpu_shadow_result shadow={0};

	if ((!g3d_sleep && g3d_lab_gate != 1) || !gov_on || !g3d_awake || g3d_lab_fault){
		__atomic_fetch_add(&p148_gpu_block[0],1,__ATOMIC_RELAXED);return;
	}
	gate_mode = g3d_lab_gate != 0 ? g3d_lab_gate : 2;
	/* Mode 2 and P9 are SCREEN-OFF policies, not generic quiet-frame gates.
	 * Display request -1/ON fails closed; mode 3 remains explicit long-quiet. */
	if (gate_mode == 2 && hakios_display_requested_on() != 0){
		__atomic_fetch_add(&p148_gpu_block[1],1,__ATOMIC_RELAXED);return;
	}
	ms = g3d_lab_gate != 0 ? g3d_lab_idle_ms : g3d_sleep_ms;
	if (gate_mode == 3 && ms < 1500)
		ms = 1500;
    if(gate_mode==3 && __atomic_load_n(&p1542_gpu_hint,__ATOMIC_ACQUIRE))ms=__atomic_load_n(&p1542_gpu_grace,__ATOMIC_ACQUIRE);
	now = mach_absolute_time();
	job_age = g3d_lab_age_ms(now, __atomic_load_n(&g3d_last_busy, __ATOMIC_RELAXED));
	frame_age = g3d_lab_age_ms(now, __atomic_load_n(&gov_frame_last, __ATOMIC_RELAXED));
	if (job_age < ms || frame_age < ms){
		if(job_age<ms)__atomic_fetch_add(&p148_gpu_block[2],1,__ATOMIC_RELAXED);
		if(frame_age<ms)__atomic_fetch_add(&p148_gpu_block[3],1,__ATOMIC_RELAXED);
		return;
	}

	lck_mtx_lock(&mali_job_lock); uint64_t hold82=p1582_hold_begin(P1582_GATE);
	/* Recheck after locking, so a concurrent display-ON request never
	 * authorizes a new OFF transition based on the earlier observation. */
	if (gate_mode == 2 && hakios_display_requested_on() != 0) {
		p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);
		return;
	}
    now = mach_absolute_time();
    if(gate_mode!=(g3d_lab_gate?g3d_lab_gate:2)){p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);return;}
    ms=g3d_lab_gate!=0?g3d_lab_idle_ms:g3d_sleep_ms;
    if(gate_mode==3 && ms<1500)ms=1500;
    if(gate_mode==3 && p1542_gpu_adaptive && p1539_gpu_lease)ms=__atomic_load_n(&p1542_gpu_grace,__ATOMIC_ACQUIRE);
    if(p1537_gpu_active && (gate_mode!=3 || now>=p1537_gpu_until || hakios_display_requested_on()!=1 || !p1537_gpu_thermal() ||
        !hakios_p123_input_quiet(now) ||
        (p1539_gpu_lease?(g3d_lab_off_count-p1537_gpu_off0!=p1539_gpu_jobs || p1539_gpu_jobs>=p1539_gpu_limit):g3d_lab_off_count!=p1537_gpu_off0) || p1277_dvs_live)){
        p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);return;
    }
	job_age = g3d_lab_age_ms(now, __atomic_load_n(&g3d_last_busy, __ATOMIC_RELAXED));
	frame_age = g3d_lab_age_ms(now, __atomic_load_n(&gov_frame_last, __ATOMIC_RELAXED));
	lck_mtx_lock(&mali_queue_lock);
	queued = mali_queue_count != 0;
	lck_mtx_unlock(&mali_queue_lock);
	state = rd(pmu, PMU_G3D_STATUS) & G3D_ON;
	reason = s9_g3d_lab_eligible(gate_mode, g3d_sleep, g3d_awake && gov_on &&
	    state == G3D_ON && g3d_lab_gpu_safe && g3d_lab_protection_ok,
	    g3d_lab_fault, g3d_lab_mv, queued, job_age, frame_age, ms);
	if (reason != S9_G3D_LAB_ALLOW) {
		unsigned bucket=reason==S9_G3D_LAB_QUEUED?4:reason==S9_G3D_LAB_VOLTAGE?5:reason==S9_G3D_LAB_JOB_RECENT?2:reason==S9_G3D_LAB_FRAME_RECENT?3:6;
		__atomic_fetch_add(&p148_gpu_block[bucket],1,__ATOMIC_RELAXED);
		g3d_lab_denied_count++;
		p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);
		return;
	}
	if (gate_mode == 3 && g3d_lab_last_wake_at != 0 &&
	    g3d_lab_age_ms(now, g3d_lab_last_wake_at) < (gate_mode==3 && p1542_gpu_adaptive && p1539_gpu_lease?ms:10000u)) {
		/* Never power-cycle the full SMC/MMU/PLL path at 10fps. */
		g3d_lab_denied_count++;
		p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);
		return;
	}
	if (gate_mode == 1) {
		uint64_t last = g3d_lab_last_shadow_at;
		if (last == 0 || g3d_lab_age_ms(now, last) >= 5000) {
			g3d_lab_last_shadow_at = now;
			g3d_lab_shadow_count++;
			say("g3d-lab: shadow eligible: no job for %llums, no frame for %llums; no power write\n",
			    job_age, frame_age);
		}
		p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);
		return;
	}
	if (!g3d_sleep) {          /* runtime sysctl may have disabled it */
		p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);
		return;
	}
	/* Rev7: every reset during the OFF path also needs the high rail.
	 * g3d_lab_mv remains the legacy manual-test sentinel, not live VSEL. */
	if (p1277_dvs_live || p1606_gpu_dvs_active) {
		if (!p1272_power_present() || !rail_set(B6OUT_950MV)) {
			if (p1277_dvs_live) (void)p1277_dvs_fallback_locked();
			else { p1606_gpu_dvs_active=false; gov_dvs=false; (void)rail_set(B6OUT_950MV); }
			p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);
			return;
		}
		rail_changed=true;
		if (p1277_dvs_live) {
			p1277_dvs_last_vsel=B6OUT_950MV;
			p1277_dvs_high_count++;
		}
	}
    if(p1542_gpu_adaptive && p1539_gpu_lease && p1539_gpu_jobs)p1542_gpu_present_finish(p1539_gpu_jobs);
	say("g3d-lab: OFF candidate mode=%u idle=%ums job_age=%llums frame_age=%llums queue=0\n",
	    gate_mode, ms, job_age, frame_age);
	mali_irq_off();            /* detach GIC before any GPU block can disappear */
	__atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
	g3d_off();
	state = rd(pmu, PMU_G3D_STATUS) & G3D_ON;
	if (state == 0) {
		g3d_awake = false;
		g3d_lab_gpu_safe = false; /* no Mali MMIO until complete power-on */
		g3d_off_at = mach_absolute_time();
		g3d_lab_off_count++;
        /* Retrospective only. Both horizons keep the actual post-wake floor. */
        if (p1596_gpu_shadow_profile && gate_mode==3 && p1537_gpu_active &&
            p1542_gpu_adaptive && p1539_gpu_lease && p1596_gpu_shadow_rows<P1596_GPU_SHADOW_CAP &&
            p1596_gpu_shadow_ticket && p1596_gpu_shadow_ticket==p1547_present_ticket(p1539_gpu_jobs)) {
            shadow_ticket=p1596_gpu_shadow_ticket;
            p1596_gpu_shadow_ticket=0;
            p1596_gpu_shadow_rows++;
            shadow_at=g3d_off_at;
            shadow_quiet=job_age<frame_age?job_age:frame_age;
            shadow_wake=g3d_lab_age_ms(now,g3d_lab_last_wake_at);
            shadow_first=g3d_lab_age_ms(now,p1596_gpu_shadow_first_job);
            shadow=p1596_gpu_shadow_eval(shadow_first,shadow_quiet,shadow_wake,ms,ms);
        }
		say("g3d-lab: G3D domain OFF; next GPU job must restore SMC/PLL/MMU first\n");
	} else if (state == G3D_ON) {
		g3d_awake = true;
		/* OFF was refused after raising the rail. Do not resume DVS
		 * until a new boot; retain the verified stock rail. */
		if (p1277_dvs_live && !p1277_dvs_fallback_locked()) {
			p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock); return;
		}
		if (p1606_gpu_dvs_active && (gov_level >= GOV_LEVELS || !rail_set(gov_vsel(gov_level)))) {
			p1606_gpu_dvs_active = false;
			gov_dvs = false;
			(void)rail_set(B6OUT_950MV);
		}
		if (!g3d_lab_gpu_safe && g3d_lab_protection_ok && p1272_power_present()) {
			/* A reset may have run before DTZPC SAVE refused.
			 * Reconstruct cores and MMU before allowing ANY job. */
			const char *which = NULL;
			if (gpu_reset() && gpu_cores_on(&which)) {
				lck_mtx_lock(&mali_lock);
				as0_update(pt_transtab, pt_transcfg());
				lck_mtx_unlock(&mali_lock);
				gpu_answered = true;
				g3d_lab_gpu_safe = true;
			} else {
				g3d_lab_trip(3);
				say("g3d-lab: reinit after refused OFF failed: GPU submissions blocked\n");
			}
		}
		say("g3d-lab: G3D OFF refused; domain ON, gpu_safe=%u fault=%u\n",
		    g3d_lab_gpu_safe?1u:0u, g3d_lab_fault);
		if (!g3d_lab_protection_ok) {
			g3d_lab_trip(3);
			g3d_lab_gpu_safe = false;
			say("g3d-lab: DTZPC restore not verified: no GPU MMIO or submit before explicit reset\n");
		}
		if(p1272_mmio_ok()){
            __atomic_store_n(&p1272_live,1,__ATOMIC_RELEASE);
            if(mali_irq)(void)mali_irq_arm();
        }
	} else {
		g3d_lab_trip(3);
		g3d_awake = false;
		g3d_lab_gpu_safe = false;    /* do not touch GPU MMIO in a partial PMU state */
		say("g3d-lab: G3D PMU partial state %#x: GPU MMIO forbidden until recovery\n", state);
	}
	p1582_hold_end(P1582_GATE,hold82);lck_mtx_unlock(&mali_job_lock);
    if (shadow_ticket)
        say("p1596-gpu-shadow: version=1 ticket=%u phase=off at=%llu shadow_ms=%u grace_ms=%u cooldown_ms=%u quiet_age=%llu wake_age=%llu first_job_age=%llu delayed_activity=%llu gain_ms=%llu reason=%s scope=retrospective_no_write\n",
            shadow_ticket,(unsigned long long)shadow_at,P1596_GPU_SHADOW_MS,ms,ms,
            (unsigned long long)(shadow_quiet==UINT64_MAX?0:shadow_quiet),
            (unsigned long long)(shadow_wake==UINT64_MAX?0:shadow_wake),
            (unsigned long long)(shadow_first==UINT64_MAX?0:shadow_first),
            (unsigned long long)shadow.delayed_activity,(unsigned long long)shadow.gain_ms,shadow.reason);
}

/*
 * kern.hakios.g3d_sleep: g3d_sleep=, changed while the system runs (the USB console's
 * "sysctl kern.hakios.g3d_sleep=1"), so one boot image can be both halves of the screen-off A/B. Turning it off while
 * the G3D is off powers the domain back on here: no job may come to do it while the screen is off. If that power-on
 * fails, the gate is left on and the next job tries again (clearing the gate with the domain off would submit to an off
 * GPU). Turning it on wakes the job worker: at 260 MHz with no jobs it sleeps without a timeout, and that thread's idle
 * tick is what runs the gate.
 */
static int
g3d_sleep_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int value = (int)g3d_sleep, error;

	error = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	if (value != 0 && value != 1) {
		return EINVAL;
	}
	if (value != 0) {
		if (!mali_gov || !gov_on) {
			say("mali: g3d_sleep=1 needs mali_gov=1 and a working governor (mali_gov=%u, gov_on=%u): not changed\n",
			    mali_gov, (uint32_t)(gov_on ? 1 : 0));
			return ENODEV;
		}
		lck_mtx_lock(&mali_job_lock);
		if (p1537_gpu_active || p1277_dvs_live || g3d_lab_mv != 950 || g3d_lab_fault || !g3d_lab_gpu_safe || !g3d_lab_protection_ok) {
			lck_mtx_unlock(&mali_job_lock);
			return EBUSY; /* existing sysctl cannot bypass Lab rail/fault guards */
		}
		g3d_lab_gate = 0; /* direct legacy sysctl overrides Lab mode */
		p9_auto_gpu = 0; /* manual control explicitly overrides P9 auto policy */
		g3d_sleep = 1;
		lck_mtx_unlock(&mali_job_lock);
		lck_mtx_lock(&mali_queue_lock);
		wakeup((caddr_t)&mali_queue_count);
		lck_mtx_unlock(&mali_queue_lock);
		say("mali: g3d_sleep=1: the gate is on after %u ms with no job and no frame (kern.hakios.g3d_sleep)\n",
		    g3d_sleep_ms);
		return 0;
	}
	lck_mtx_lock(&mali_job_lock);
	if (p1277_dvs_live){lck_mtx_unlock(&mali_job_lock);return EBUSY;}
	if(p1537_gpu_active){lck_mtx_unlock(&mali_job_lock);return EBUSY;}
	if (g3d_awake && !p1272_mmio_ok()) {
		lck_mtx_unlock(&mali_job_lock);
		return EIO; /* use g3d_lab_reset for GPU reinit before dispatch */
	}
	if (g3d_sleep && !g3d_awake && !g3d_power_on()) {
		lck_mtx_unlock(&mali_job_lock);
		say("mali: g3d_sleep=0: the G3D did not come back: the gate stays on\n");
		return EIO;
	}
	g3d_sleep = 0;
	p9_auto_gpu = 0;
	g3d_lab_gate = 0; /* direct legacy sysctl overrides Lab mode */
	lck_mtx_unlock(&mali_job_lock);
	say("mali: g3d_sleep=0: the gate is off (kern.hakios.g3d_sleep)\n");
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_sleep, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_sleep_sysctl, "I", "the G3D and BUCK6 off after g3d_sleep_ms with no job and no frame (g3d_sleep=; 0 or 1)");

/*
 * kern.hakios.g3d_sleep_ms: g3d_sleep_ms=, the grace, changed while the system runs (the USB console's
 * "sysctl kern.hakios.g3d_sleep_ms=10000"). The job worker reads it at every idle tick, so the next tick uses it.
 */
static int
g3d_sleep_ms_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int value = (int)g3d_sleep_ms, error;

	error = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	if (value < 500 || value > 60000) {
		return EINVAL;
	}
	g3d_sleep_ms = (uint32_t)value;
	say("mali: g3d_sleep_ms=%d: the gate waits that long with no job and no frame (kern.hakios.g3d_sleep_ms)\n", value);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_sleep_ms, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_sleep_ms_sysctl, "I", "the screen-off grace for g3d_sleep=, ms (500..60000)");

#include "hakios.p7_gpu_lab.h" /* P7 durable G3D PMU/PLL state ring */
#include "hakios.mali_lab.h" /* G3D independent OFF-state sampler, reused by P5 */
static int p148_gpu_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[320];uint64_t n[7];
    for(unsigned i=0;i<7;i++)n[i]=__atomic_load_n(&p148_gpu_block[i],__ATOMIC_RELAXED);
    snprintf(out,sizeof(out),"version=1 inactive=%llu display_on=%llu job_recent=%llu frame_recent=%llu queued=%llu voltage=%llu safety=%llu scope=observations",
        (unsigned long long)n[0],(unsigned long long)n[1],(unsigned long long)n[2],(unsigned long long)n[3],
        (unsigned long long)n[4],(unsigned long long)n[5],(unsigned long long)n[6]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_gpu_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p148_gpu_stats,"A","GPU idle admission observation counts; use g3d_lab_stats for power state");

/* Runtime pilot only, after the existing autonomous OFF path is ready.
 * 0 restores 950mV (or leaves a verified OFF domain asleep); 1 arms.
 * No boot-time DVS writes from p1277_gpu_dvs permission alone. */
static int
p1277_gpu_dvs_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req)
{
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    int v=(int)p1277_dvs_live;
    lck_mtx_unlock(&mali_job_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v<0 || v>1)return EINVAL;
    if(!p1277_gpu_dvs || !hakios_mali_ready())return ENODEV;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    if(!v){
        if(!p1277_dvs_live){
            if(p11_profile && __atomic_load_n(&hakios_p12711_pilot_owner,__ATOMIC_ACQUIRE)==1){
                uint8_t actual=0;
                if(!p1272_power_present() || !rail_read("Rev11 pilot restore",&actual) || actual!=B6OUT_950MV){lck_mtx_unlock(&mali_job_lock);return EBUSY;}
                hakios_p12711_pilot_release(1);
            }
            lck_mtx_unlock(&mali_job_lock);return 0;
        }
        if(!g3d_awake && pmu && (rd(pmu,PMU_G3D_STATUS)&G3D_ON)==0){
            if(p11_profile){lck_mtx_unlock(&mali_job_lock);return EBUSY;} /* wake to verify rail restoration */
            p1277_dvs_live=0;gov_dvs=false;
            lck_mtx_unlock(&mali_job_lock);return 0;
        }
        if(!p1272_power_present() || !rail_set(B6OUT_950MV)){
            (void)p1277_dvs_fallback_locked();
            lck_mtx_unlock(&mali_job_lock);return EIO;
        }
        rail_changed=true;p1277_dvs_last_vsel=B6OUT_950MV;
        if(p12_dvs_floor_uv==850000u && !p1277_dvs_failed && !g3d_lab_fault && !g3d_lab_job_faults && !g3d_lab_wake_failed &&
           !__atomic_load_n(&p11_dma_uncertain,__ATOMIC_ACQUIRE) && g3d_lab_wake_count-p12_dvs_wake0>=3u)p12_dvs_850_ok=1;
        p1277_dvs_live=0;gov_dvs=false;
        if(p11_profile)hakios_p12711_pilot_release(1);
        lck_mtx_unlock(&mali_job_lock);return 0;
    }
    if(p1277_dvs_live){lck_mtx_unlock(&mali_job_lock);return 0;}
    if(hakios_p12714_enabled() && (p12_dvs_floor_uv!=850000u ||
       hakios_p12714_frame_budget()!=60 || hakios_exynos_tmu_age_ms()>2000 ||
       hakios_exynos_tmu_zone_mc(2)<1000 || hakios_exynos_tmu_zone_mc(2)>=65000)){
        lck_mtx_unlock(&mali_job_lock);return EPERM;
    }
    if(!mali_acpm || p12_floor_policy || __atomic_load_n(&p11_dma_uncertain,__ATOMIC_ACQUIRE) ||
        (p12_dvs_floor_uv==800000u && !p12_dvs_850_ok)){lck_mtx_unlock(&mali_job_lock);return EPERM;}
    if(p1277_dvs_failed || g3d_lab_fault || gov_dvs || !gov_on || !p9_auto_gpu ||
       !g3d_sleep || g3d_lab_gate!=2 || g3d_lab_mv!=950 ||
       !p1272_mmio_ok() || hakios_display_requested_on()!=1 || !b6out_known ||
       !p1277_dvs_table_ok() || gov_level_now()>=GOV_LEVELS){
        lck_mtx_unlock(&mali_job_lock);return EPERM;
    }
    uint8_t actual=0;
    if(!rail_read("Rev7 pilot before",&actual) || actual!=B6OUT_950MV){
        lck_mtx_unlock(&mali_job_lock);return EIO;
    }
    gov_level=gov_level_now();
    if(gov_level>=GOV_LEVELS){lck_mtx_unlock(&mali_job_lock);return EIO;}
    if(p11_profile && !hakios_p12711_pilot_claim(1)){lck_mtx_unlock(&mali_job_lock);return EBUSY;}
    p12_dvs_wake0=g3d_lab_wake_count;
    p1277_dvs_live=1;gov_dvs=true;rail_changed=true;
    if(!rail_set(gov_vsel(gov_level))){
        (void)p1277_dvs_fallback_locked();lck_mtx_unlock(&mali_job_lock);return EIO;
    }
    rail_changed=true;p1277_dvs_last_vsel=gov_vsel(gov_level);
    lck_mtx_unlock(&mali_job_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_gpu_dvs,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_gpu_dvs_sysctl,"I","Rev7 guarded 850mV active rail pilot, existing OFF retained");
static int p1277_gpu_dvs_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    char buf[200];snprintf(buf,sizeof(buf),"version=1 permission=%u active=%u failed=%u high=%u rebase=%u last_configured_vsel=%u fault=%u",
        p1277_gpu_dvs,p1277_dvs_live,p1277_dvs_failed,p1277_dvs_high_count,p1277_dvs_rebase_count,p1277_dvs_last_vsel,g3d_lab_fault);
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_gpu_dvs_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_gpu_dvs_stats_sysctl,"A","Rev7 GPU DVS transition witness, cached VSEL not live rail");
#include "hakios.p5_lab.h"   /* P5 per-client/PMU read-only probes; mode0 off */

/*
 * kern.hakios.mali_irq: mali_irq=, changed while the system runs (the USB console's
 * "sysctl kern.hakios.mali_irq=1"). Enabling takes mali_job_lock, so no job is in flight when the GIC line is attached;
 * disabling detaches it and leaves the poll. A G3D that is off attaches on its next power-on: the handler must not read
 * the block while the domain is off.
 */
static int
mali_irq_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int value = (int)mali_irq, error;

	error = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}
	if (value != 0 && value != 1) {
		return EINVAL;
	}
	if (reached < STEPS) {
		return ENODEV;
	}
    lck_mtx_lock(&mali_job_lock);
    /* Manual zero independently retires the automatic policy for this boot. */
    if(p1279_irq_auto && value==0){p1279_irq_auto=0;p1279_irq_state=0;}
    if(p1279_irq_auto && value==1 && p1279_irq_state==3){lck_mtx_unlock(&mali_job_lock);return EPERM;}
	if (value == 0) {
		if (mali_irq) {
			mali_irq = 0;
			mali_irq_missing = 0;
			mali_irq_off();
			say("mali: job irq=0: polling (kern.hakios.mali_irq)\n");
		}
	} else {
		mali_irq = 1;
		mali_irq_missing = 0;
		mali_irq_fallbacks = 0;
		if (g3d_awake || !g3d_sleep) {
			if (!mali_irq_arm()) {
				if(!p1279_irq_auto)p1278_irq_arm_fail++;
                mali_irq=0;mali_irq_off();
				lck_mtx_unlock(&mali_job_lock);
				return ENODEV;
			}
		} else {
			say("mali: job irq=1: the G3D is off; SPI %u is attached by the next job\n", MALI_JOB_SPI);
		}
	}
	lck_mtx_unlock(&mali_job_lock);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, mali_irq, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    mali_irq_sysctl, "I", "the JOB interrupt (SPI 282) instead of polling for a job's done bit (mali_irq=; 0 or 1)");

/* Rev9 hash request independent of diagnostic mode and G2. No clock writes. */
static int p1279_hash_mode_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p1279_hash_mode,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=2)return EINVAL;
    uint32_t grant=0;
    if(v && (!p122_enabled || !PE_parse_boot_argn("p1279",&grant,sizeof(grant)) || grant!=1))return EPERM;
    __atomic_store_n(&p1279_hash_mode,(uint32_t)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1279_hash_mode,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1279_hash_mode_sysctl,"I","Rev9 independent hash4 mode 0 legacy 2 fast, context-local verified fallback");
static int p12712_gpu_floor_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;int v=(int)p12_floor_policy;lck_mtx_unlock(&mali_job_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v!=0 && v!=338 && v!=260)return EINVAL;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    if(p1277_dvs_live || (v && (!p11_profile || !gov_on || gov_frame_mhz!=450 || g3d_lab_fault || p123_floor_active(mach_absolute_time())))){lck_mtx_unlock(&mali_job_lock);return EBUSY;}
    p12_floor_policy=(uint32_t)v;if(v!=338)p13_anim_policy=0;lck_mtx_unlock(&mali_job_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_gpu_floor,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_gpu_floor_sysctl,"I","Rev12 quiet presentation floor pilot 0 stock 338 or260 MHz; DVS excluded");
static int p12713_gpu_anim_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;int v=(int)p13_anim_policy;lck_mtx_unlock(&mali_job_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    if(v && (p12_floor_policy!=338 || p1277_dvs_live || g3d_lab_fault)){lck_mtx_unlock(&mali_job_lock);return EPERM;}
    p13_anim_policy=(uint32_t)v;lck_mtx_unlock(&mali_job_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12713_gpu_anim,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12713_gpu_anim_sysctl,"I","Rev13 optional settled light-animation floor at 338MHz only");
static int p12713_gpu_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    char out[200];snprintf(out,sizeof(out),"version=1 anim=%u hits=%llu bypass=%llu reason=%u dvs_rebases=%u",
        p13_anim_policy,(unsigned long long)p13_anim_hits,(unsigned long long)p13_anim_bypass,p13_anim_reason,p1277_dvs_rebase_count);
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12713_gpu_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12713_gpu_stats_sysctl,"A","Rev13 light animation reasons and DVS rebase count");
static int p12712_dvs_floor_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;int v=(int)(p12_dvs_floor_uv/1000u);lck_mtx_unlock(&mali_job_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v!=850 && v!=800)return EINVAL;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    if(hakios_p12714_enabled() && v!=850){lck_mtx_unlock(&mali_job_lock);return EPERM;}
    if(p1277_dvs_live || !p11_profile || g3d_lab_fault || p1277_dvs_failed || (v==800 && !p12_dvs_850_ok)){lck_mtx_unlock(&mali_job_lock);return EPERM;}
    p12_dvs_floor_uv=(uint32_t)v*1000u;lck_mtx_unlock(&mali_job_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_dvs_floor,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_dvs_floor_sysctl,"I","850 or 800 after verified 850 wake cycles, requires DVS disabled");
static int p12712_gpu_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    char out[384];snprintf(out,sizeof(out),"version=1 floor=%u effective_last=%u hits=%llu bypass=%llu dvs=%u target_mv=%u qualified850=%u wake_delta=%u rail_valid=%u readback_vsel=%u readback_at=%llu wake_fail=%u job_fault=%u fault=%u",p12_floor_policy,p12_floor_effective,(unsigned long long)p12_floor_hits,(unsigned long long)p12_floor_bypass,p1277_dvs_live,p12_dvs_floor_uv/1000u,p12_dvs_850_ok,g3d_lab_wake_count-p12_dvs_wake0,p12_rail_valid && g3d_awake && p1272_power_present(),p12_rail_vsel,(unsigned long long)p12_rail_at,g3d_lab_wake_failed,g3d_lab_job_faults,g3d_lab_fault);
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_gpu_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_gpu_stats_sysctl,"A","Rev12 configured rail readback witness, not physical measurement");
static int p12711_revision_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=11;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12711_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12711_revision_sysctl,"I","Rev11 revision");
static int p12712_revision_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=12;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_revision_sysctl,"I","Rev12 revision");
static int p12713_revision_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=13;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12713_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12713_revision_sysctl,"I","Rev13 revision");
static int p12714_revision_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=14;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12714_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12714_revision_sysctl,"I","Rev14 revision");
static int p12714_gpu_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[256];snprintf(out,sizeof(out),"version=1 suppress=%u effective_floor=%u suppressed_windows=%llu cap_mhz=%u fps=%u",
        p14_gpu_floor_suppressed,p14_gpu_last_floor,(unsigned long long)p14_gpu_suppressed_windows,
        gov_cap<GOV_LEVELS?g3d_rates[gov_cap].mhz:0,hakios_p12714_frame_budget());
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12714_gpu_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12714_gpu_stats,"A","Rev14 GPU thermal policy witness");
extern void HakiosMaliP1522Wake(char *out,size_t size);
static int p1522_gpu_wake_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[800];HakiosMaliP1522Wake(out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1522_gpu_wake_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1522_gpu_wake_stats,"A","Wake window queued chains owner:submitterPID:fragment:other");
/* Exact comparison only, bounded diagnostic. No unchecked mode2 authority. */
extern void hakios_p1545_surface_page(unsigned page,char *out,size_t size);
static int p1545_provenance(__unused struct sysctl_oid *o,__unused void *a,int b,struct sysctl_req *req){
    if(req->newptr || b<0 || b>15)return EINVAL;
    char out[640];hakios_p1545_surface_page((unsigned)b,out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P1545_PROV(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1545_provenance##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p1545_provenance,"A","Bounded wrapped surface lifecycle")
P1545_PROV(0);P1545_PROV(1);P1545_PROV(2);P1545_PROV(3);P1545_PROV(4);P1545_PROV(5);P1545_PROV(6);P1545_PROV(7);
P1545_PROV(8);P1545_PROV(9);P1545_PROV(10);P1545_PROV(11);P1545_PROV(12);P1545_PROV(13);P1545_PROV(14);P1545_PROV(15);
extern void hakios_p1554_extent_page(unsigned page,char *out,size_t size);
static int p1554_extent(__unused struct sysctl_oid *o,__unused void *a,int b,struct sysctl_req *req){
    if(req->newptr || b<0 || b>7)return EINVAL;
    char out[640];hakios_p1554_extent_page((unsigned)b,out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P1554_EXT(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1554_extent##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p1554_extent,"A","Retained wrapped surface page extent")
P1554_EXT(0);P1554_EXT(1);P1554_EXT(2);P1554_EXT(3);P1554_EXT(4);P1554_EXT(5);P1554_EXT(6);P1554_EXT(7);
extern bool hakios_p1554_caller_publish(const void *buf,size_t size);
extern void hakios_p1554_caller_page(unsigned page,char *out,size_t size);
static int p1554_producer_publish(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!req->newptr || req->newlen!=184 || !hakios_p1554_requested())return EPERM;
    uint8_t msg[184];int e=SYSCTL_IN(req,msg,sizeof(msg));if(e)return e;
    return hakios_p1554_caller_publish(msg,sizeof(msg))?0:EPERM;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1554_producer_publish,CTLTYPE_OPAQUE|CTLFLAG_WR|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1554_producer_publish,"S,p1554_caller_msg","Own-task bounded producer metadata only");
static int p1554_caller(__unused struct sysctl_oid *o,__unused void *a,int b,struct sysctl_req *req){
    if(req->newptr || b<0 || b>31)return EINVAL;
    char out[512];hakios_p1554_caller_page((unsigned)b,out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P1554_CALLER(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1554_caller##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p1554_caller,"A","Bounded producer caller metadata")
P1554_CALLER(0);P1554_CALLER(1);P1554_CALLER(2);P1554_CALLER(3);P1554_CALLER(4);P1554_CALLER(5);P1554_CALLER(6);P1554_CALLER(7);
P1554_CALLER(8);P1554_CALLER(9);P1554_CALLER(10);P1554_CALLER(11);P1554_CALLER(12);P1554_CALLER(13);P1554_CALLER(14);P1554_CALLER(15);
P1554_CALLER(16);P1554_CALLER(17);P1554_CALLER(18);P1554_CALLER(19);P1554_CALLER(20);P1554_CALLER(21);P1554_CALLER(22);P1554_CALLER(23);
P1554_CALLER(24);P1554_CALLER(25);P1554_CALLER(26);P1554_CALLER(27);P1554_CALLER(28);P1554_CALLER(29);P1554_CALLER(30);P1554_CALLER(31);
extern void hakios_p1555_vm_page(unsigned page,char *out,size_t size);
static int p1555_vm(__unused struct sysctl_oid *o,__unused void *a,int b,struct sysctl_req *req){
    if(req->newptr || b<0 || b>15)return EINVAL;
    char out[1024];hakios_p1555_vm_page((unsigned)b,out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P1555_VM(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1555_vm##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p1555_vm,"A","Producer own-task VM region metadata")
P1555_VM(0);P1555_VM(1);P1555_VM(2);P1555_VM(3);P1555_VM(4);P1555_VM(5);P1555_VM(6);P1555_VM(7);
P1555_VM(8);P1555_VM(9);P1555_VM(10);P1555_VM(11);P1555_VM(12);P1555_VM(13);P1555_VM(14);P1555_VM(15);
extern void hakios_p1557_leaf_page(unsigned page,char *out,size_t size);
static int p1557_leaf(__unused struct sysctl_oid *o,__unused void *a,int b,struct sysctl_req *req){
    if(req->newptr || b<0 || b>=32)return EINVAL;
    char out[1280];hakios_p1557_leaf_page((unsigned)b,out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P1557_LEAF(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1557_leaf##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p1557_leaf,"A","Per-leaf VM metadata not ownership")
P1557_LEAF(0);P1557_LEAF(1);P1557_LEAF(2);P1557_LEAF(3);P1557_LEAF(4);P1557_LEAF(5);P1557_LEAF(6);P1557_LEAF(7);
P1557_LEAF(8);P1557_LEAF(9);P1557_LEAF(10);P1557_LEAF(11);P1557_LEAF(12);P1557_LEAF(13);P1557_LEAF(14);P1557_LEAF(15);
P1557_LEAF(16);P1557_LEAF(17);P1557_LEAF(18);P1557_LEAF(19);P1557_LEAF(20);P1557_LEAF(21);P1557_LEAF(22);P1557_LEAF(23);
P1557_LEAF(24);P1557_LEAF(25);P1557_LEAF(26);P1557_LEAF(27);P1557_LEAF(28);P1557_LEAF(29);P1557_LEAF(30);P1557_LEAF(31);
static uint64_t p1544_hash_until;
static bool p1544_hash_live(void){
    uint64_t until=__atomic_load_n(&p1544_hash_until,__ATOMIC_ACQUIRE);
    return until && mach_absolute_time()<until;
}
static int p1544_hash_lease(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=p1544_hash_live()?1:0,e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v==0){__atomic_store_n(&p1544_hash_until,0,__ATOMIC_RELEASE);return 0;}
    unsigned gfx=0;
    if(v!=1)return EINVAL;
    if(!p11_profile || !PE_parse_boot_argn("w43",&gfx,sizeof(gfx)) || gfx!=1 ||
        __atomic_load_n(&p11_hash_policy,__ATOMIC_ACQUIRE)!=0 || p1544_hash_live())return EPERM;
    uint64_t span=0;nanoseconds_to_absolutetime(40ull*NSEC_PER_SEC,&span);
    uint64_t expected=__atomic_load_n(&p1544_hash_until,__ATOMIC_ACQUIRE),now=mach_absolute_time();
    if(expected>now || !__atomic_compare_exchange_n(&p1544_hash_until,&expected,now+span,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1544_hash_lease,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1544_hash_lease,"I","40s exact byte comparison only; 0 closes");
static int p12711_hash_policy_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=p1544_hash_live()?1:(int)__atomic_load_n(&p11_hash_policy,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v<0 || v>2)return EINVAL;
    if(p1544_hash_live())return EBUSY;
    if(v && !p11_profile)return EPERM;
    __atomic_store_n(&p11_hash_policy,(uint32_t)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12711_hash_policy,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12711_hash_policy_sysctl,"I","0 legacy hash4, 1 diagnostic snapshot, 2 direct adaptive hash4");
/* One read-only syscall for the two existing policy values. They have
 * independent writers; this pair makes no stronger atomicity claim than
 * the original two reads, and grants no new mode. */
static int p1552_gl_policy(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!hakios_p1552_enabled())return ENOTSUP;
    uint32_t out[3]={1,hakios_p1552_gl_stride(),p1544_hash_live()?1u:__atomic_load_n(&p11_hash_policy,__ATOMIC_ACQUIRE)};
    return SYSCTL_OUT(req,out,sizeof(out));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1552_gl_policy,CTLTYPE_OPAQUE|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1552_gl_policy,"S,p1552_gl_policy","Paired existing GL policy reads");
static int p12711_ro_import_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0;int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    /* Existing wrapped descriptors do not prove exclusive backing/immutable
     * ownership. No new GPU mapping is admitted in this candidate. */
    return v==0?0:(v==1?ENOTSUP:EINVAL);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12711_ro_import,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12711_ro_import_sysctl,"I","Wrapped RO import closed until backing capability proved");
static int p12711_pilot_owner_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&hakios_p12711_pilot_owner,__ATOMIC_ACQUIRE);return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12711_pilot_owner,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12711_pilot_owner_sysctl,"I","0 none 1 DVS 2 panel");
static int p12712_backing_sysctl(__unused struct sysctl_oid *o,__unused void *a,int page,struct sysctl_req *req){
    char out[768];HakiosMaliP12712Backing((unsigned)page,out,sizeof(out));return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P12_BACKING_PAGE(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_backing##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p12712_backing_sysctl,"A","Rev12 bounded backing witness; no ownership seal")
P12_BACKING_PAGE(0);P12_BACKING_PAGE(1);P12_BACKING_PAGE(2);P12_BACKING_PAGE(3);
#undef P12_BACKING_PAGE
static int p12711_ro_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[480],stats[400];
    HakiosMaliP12711Stats(stats,sizeof(stats));
    snprintf(out,sizeof(out),"%s dma_uncertain=%u",stats,__atomic_load_n(&p11_dma_uncertain,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12711_ro_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12711_ro_stats_sysctl,"A","Wrapped backing and deferred reclaim evidence");
static int p1279_irq_state_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(reached<STEPS || !lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    int v=(int)p1279_irq_state;lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1279_irq_state,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1279_irq_state_sysctl,"I","0 manual/off 1 probation 2 observed 3 retired");
/* Read monotonic evidence, independent of the existing 5s log resets. */
static int p1278_irq_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(reached<STEPS || !lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    char out[280];
    snprintf(out,sizeof(out),"version=1 enabled=%u attached=%u waits=%llu late=%llu spins=%llu naps=%llu fallback=%llu arm_fail=%llu fault=%u",
        mali_irq,mali_irq_attached?1u:0u,(unsigned long long)mali_irq_waits,(unsigned long long)mali_irq_late,
        (unsigned long long)p1278_spins_total,(unsigned long long)p1278_naps_total,
        (unsigned long long)p1278_irq_fallback_total,(unsigned long long)p1278_irq_arm_fail,g3d_lab_fault);
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1278_irq_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1278_irq_stats_sysctl,"A","Rev8 monotonic GPU IRQ/poll witness; not performance or power certification");
int hakios_mali_second(uint64_t *busy_ns, uint32_t *jobs, uint64_t *queued_ns, uint32_t *mhz, uint32_t *switches,
    int32_t *g3d_mc);

int
hakios_mali_second(uint64_t *busy_ns, uint32_t *jobs, uint64_t *queued_ns, uint32_t *mhz, uint32_t *switches,
    int32_t *g3d_mc)
{
	uint64_t busy, queued;

	if (reached < STEPS) {
		return 0;
	}
	lck_mtx_lock(&mali_queue_lock);
	busy = sec_busy;
	queued = sec_queued;
	*jobs = sec_jobs;
	sec_busy = sec_queued = 0;
	sec_jobs = 0;
	lck_mtx_unlock(&mali_queue_lock);
	absolutetime_to_nanoseconds(busy, busy_ns);
	absolutetime_to_nanoseconds(queued, queued_ns);
	*mhz = pll_mhz();
	*switches = gov_on ? gov_switches : 0;
	*g3d_mc = hakios_exynos_tmu_zone_mc(2);
	return gov_on ? 2 : 1;
}

static void
mali_worker(__unused void *parameter, __unused wait_result_t result)
{
	for (;;) {
		uint64_t chain, seq;
		bool fragment;

		lck_mtx_lock(&mali_queue_lock);
		while (mali_queue_count == 0) {
			uint64_t deadline;

			if (g3d_sleep && !g3d_awake) {
				lck_mtx_sleep(&mali_queue_lock, LCK_SLEEP_DEFAULT, (event_t)&mali_queue_count, THREAD_UNINT);
				continue;               /* (the G3D is off: only a job wakes this thread) */
			}
			if (!gov_on || (gov_level == 0 && !g3d_sleep && g3d_lab_gate != 1)) {
				lck_mtx_sleep(&mali_queue_lock, LCK_SLEEP_DEFAULT, (event_t)&mali_queue_count, THREAD_UNINT);
				continue;
			}
			clock_interval_to_deadline(GOV_IDLE_MS, NSEC_PER_MSEC, &deadline);
			if (lck_mtx_sleep_deadline(&mali_queue_lock, LCK_SLEEP_DEFAULT, (event_t)&mali_queue_count, THREAD_UNINT,
			    deadline) == THREAD_TIMED_OUT && mali_queue_count == 0) {
				lck_mtx_unlock(&mali_queue_lock);
				g3d_idle_gate();
				if (g3d_awake) {
					gov_window(mach_absolute_time(), 0);    /* (idle: the clock may come down) */
				}
				lck_mtx_lock(&mali_queue_lock);
			}
		}
		chain = mali_queue[mali_queue_head].chain;
		seq = mali_queue[mali_queue_head].seq;
		uint64_t queued = mali_queue[mali_queue_head].queued, job_began = mach_absolute_time();
		uint32_t owner = mali_queue[mali_queue_head].owner;
		uint32_t p5_job_status = 0;
		uint32_t panel_gen=mali_queue[mali_queue_head].panel_generation;
#if P1273_GPU_TRACE
		struct p1273_gpu_row tr={0};
		tr.generation=mali_queue[mali_queue_head].trace_generation;
		tr.tid=mali_queue[mali_queue_head].trace_tid;
		tr.task=mali_queue[mali_queue_head].trace_task;
		tr.pid=mali_queue[mali_queue_head].trace_pid;
		struct p1273_wake_info wake={0};
#endif
		bool dropped = owner_drops(owner, seq);

		fragment = mali_queue[mali_queue_head].fragment;
		if (dropped) {
			mali_dropped++;
		}
		lck_mtx_unlock(&mali_queue_lock);
        unsigned p1543_gen=hakios_p1543_wake_active();uint64_t p1543_service=0;

		if (!dropped) {
			/* how busy the GPU is: every five seconds, its share of the time and by which slot */
			static uint64_t busy[2], since, jobs[2];
			uint64_t began = mach_absolute_time(), now, ns;

#if P1273_GPU_TRACE
			uint32_t status = mali_submit_observed(chain,fragment,tr.generation?&wake:NULL,owner,queued);
#else
			uint32_t status = mali_submit_observed(chain,fragment,NULL,owner,queued);
#endif
			p5_job_status = status;

			if (status != 0) {
				gMaliFailed++;
				g3d_lab_restore_after_job_error(); /* optional voltage test: fail closed */
			}
			if (status == MALI_HUNG) {
				lck_mtx_lock(&mali_queue_lock);
				owner_hung(owner);
				lck_mtx_unlock(&mali_queue_lock);
			}
			now = mach_absolute_time();
            if(p1543_gen && p1543_gen==hakios_p1543_wake_active())p1543_service=now-began;
			if (mali_trace) {
				uint64_t q, b, e;

				absolutetime_to_nanoseconds(queued, &q);
				absolutetime_to_nanoseconds(began, &b);
				absolutetime_to_nanoseconds(now, &e);
				printf("tl: j %llu %c q %llu b %llu e %llu\n", seq, fragment ? 'f' : 'v', q / 1000, b / 1000, e / 1000);
			}
			absolutetime_to_nanoseconds(now - began, &ns);
			busy[fragment] += ns;
			jobs[fragment]++;
			if (since == 0) {
				since = now;
			} else {
				absolutetime_to_nanoseconds(now - since, &ns);
				if (ns >= 5ull * NSEC_PER_SEC) {
					int32_t mc = hakios_exynos_tmu_zone_mc(2);

					/* with the clock now, the governor's switches since boot and the G3D's temperature */
					printf("mali: GPU busy %llu%% of %llu s: vertex and tiler %llu jobs %llu ms (%llu us each), "
					    "fragment %llu jobs %llu ms (%llu us each); %u MHz now, %u switches (%u up, %u capped), "
					    "G3D %d.%d C\n", (busy[0] + busy[1]) * 100 / ns,
					    ns / NSEC_PER_SEC, jobs[0], busy[0] / 1000000, jobs[0] ? busy[0] / 1000 / jobs[0] : 0,
					    jobs[1], busy[1] / 1000000, jobs[1] ? busy[1] / 1000 / jobs[1] : 0, pll_mhz(),
					    gov_switches, gov_ups, gov_capped, mc == GOV_NOT_READ_MC ? 0 : mc / 1000,
					    mc == GOV_NOT_READ_MC ? 0 : mc % 1000 / 100);
					/*
					 * say, not printf: this line is the one read from the USB console after a run; the
					 * kernel's printf does not reach it. Every 5 s of GPU work, at most.
					 */
					say("mali: job waits: %llu by irq, %llu by poll (%u in a row without one), "
					    "%llu empty irqs, %llu fallbacks; %llu poll spins, %llu sleeps in 5 s\n",
					    mali_irq_waits, mali_irq_late, mali_irq_missing, mali_irq_empty, mali_irq_fallbacks,
					    mali_spin_rounds, mali_naps);
					busy[0] = busy[1] = jobs[0] = jobs[1] = 0;
					mali_spin_rounds = 0;
					mali_naps = 0;
					since = now;
				}
			}
		}

		uint64_t ended = mach_absolute_time();
		if(!dropped && __atomic_load_n(&p122_enabled,__ATOMIC_RELAXED)==1 &&
		    job_began>=queued && ended>=job_began) {
			uint64_t q_ns=0,e_ns=0;
			absolutetime_to_nanoseconds(job_began-queued,&q_ns);
			absolutetime_to_nanoseconds(ended-job_began,&e_ns);
			p122_job_latency(q_ns/1000,e_ns/1000);
		}

		lck_mtx_lock(&mali_queue_lock);
        if(!dropped && p1543_service)p1543_exec_note(p1543_gen,owner,p1543_service,p5_job_status);
#if P1273_GPU_TRACE
		if(tr.generation && __atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE)==2 &&
		   ended<=__atomic_load_n(&hakios_p1273_trace_until,__ATOMIC_ACQUIRE)){
			tr.seq=++p1273_gpu_n;tr.job=seq;tr.owner=owner;tr.fragment=fragment;tr.dropped=dropped;
			tr.status=p5_job_status;tr.queued=queued;tr.began=job_began;tr.ended=ended;
			tr.wake_begin=wake.begin;tr.wake_end=wake.end;tr.wake_attempt=wake.attempted;tr.wake_ok=wake.success;
			p1273_gpu_rows[(tr.seq-1)%P1273_GPU_ROWS]=tr;
			if(wake.attempted && wake.success && !p1273_gpu_first_wake.seq)p1273_gpu_first_wake=tr;
		}
#endif
		mali_queue_head = (mali_queue_head + 1) % MALI_QUEUE;
		mali_queue_count--;
		if(!dropped && fragment && !p5_job_status && panel_gen && panel_gen==hakios_p127545_panel_generation())
			__atomic_store_n(&p127545_fragment_gen,panel_gen,__ATOMIC_RELEASE);
		mali_done_seq = seq;
		sec_jobs++;
		sec_busy += ended - job_began;
		sec_queued += job_began - queued;
		p5_queue_completed_locked(owner,fragment,dropped,p5_job_status,
		    job_began>=queued?job_began-queued:0,
		    ended>=job_began?ended-job_began:0,ended);
		lck_mtx_unlock(&mali_queue_lock);
		wakeup((caddr_t)&mali_done_seq);
		wakeup((caddr_t)&mali_queue_head);       /* (room in the queue) */
		HakiosMaliReap(); /* after releasing queue and job locks */
		gov_window(ended, ended - job_began);
	}
}

/*
 * A job chain of client `owner` into the queue: its number, or 0 when the queue is full (hakios_mali_room()). It never
 * sleeps: HakiosMali calls it under the lock every client's requests take, and a submission that slept there for room
 * held every other client up, the window server's waits and buffers among them (docs/metal.md, phase 7).
 */
uint64_t
hakios_mali_enqueue_for(uint64_t chain, bool fragment, uint32_t owner)
{
	uint64_t seq;

	lck_mtx_lock(&mali_queue_lock);
	if (!mali_worker_started) {
		thread_t thread;

		if (kernel_thread_start(mali_worker, NULL, &thread) == KERN_SUCCESS) {
			thread_set_thread_name(thread, "the Mali's jobs");
			thread_deallocate(thread);
			mali_worker_started = true;
		}
	}
	if (mali_queue_count == MALI_QUEUE) {
		lck_mtx_unlock(&mali_queue_lock);
		return 0;
	}
	seq = ++mali_queued_seq;
	unsigned at = (mali_queue_head + mali_queue_count) % MALI_QUEUE;

	mali_queue[at].chain = chain;
	mali_queue[at].fragment = fragment;
	mali_queue[at].owner = owner;
	mali_queue[at].seq = seq;
	mali_queue[at].queued = mach_absolute_time();
	mali_queue[at].panel_generation=hakios_p127545_panel_generation();
#if P1273_GPU_TRACE
	mali_queue[at].trace_generation=0;
	mali_queue[at].trace_tid=0;mali_queue[at].trace_task=0;mali_queue[at].trace_pid=0;
	if(__atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE)==2 &&
	   mali_queue[at].queued<__atomic_load_n(&hakios_p1273_trace_until,__ATOMIC_ACQUIRE)){
		mali_queue[at].trace_generation=__atomic_load_n(&hakios_p1273_trace_generation,__ATOMIC_ACQUIRE);
		hakios_p1273_identity(&mali_queue[at].trace_tid,&mali_queue[at].trace_task,&mali_queue[at].trace_pid);
		p1273_gpu_submitted++;
	}
#endif
	mali_queue_count++;
	p5_queue_added_locked(owner,mali_queue_count); /* only counters; already queue-locked */
	lck_mtx_unlock(&mali_queue_lock);
	wakeup((caddr_t)&mali_queue_count);
	return seq;
}

/* Wait, holding no lock of the caller's, until the queue has room for a job. */
void
hakios_mali_room(void)
{
	lck_mtx_lock(&mali_queue_lock);
	while (mali_queue_count == MALI_QUEUE) {
		lck_mtx_sleep(&mali_queue_lock, LCK_SLEEP_DEFAULT, (event_t)&mali_queue_head, THREAD_UNINT);
	}
	lck_mtx_unlock(&mali_queue_lock);
}

/* A job chain into the queue, waiting for room: its number (no client's). */
uint64_t
hakios_mali_enqueue(uint64_t chain, bool fragment)
{
	uint64_t seq;

	while ((seq = hakios_mali_enqueue_for(chain, fragment, 0)) == 0) {
		hakios_mali_room();
	}
	return seq;
}

/* Wait until job `seq` is done: true when it is; with timeout 0 only a look. */
bool hakios_p1567_wait(uint64_t seq,uint64_t timeout_ns,unsigned *outcome);
bool
hakios_p1567_wait(uint64_t seq, uint64_t timeout_ns,unsigned *outcome)
{
	uint64_t deadline;
	bool done;

	if (timeout_ns > 10ull * NSEC_PER_SEC) {
		timeout_ns = 10ull * NSEC_PER_SEC;     /* (an "infinite" one, INT64_MAX, would wrap) */
	}
	nanoseconds_to_absolutetime(timeout_ns, &deadline);
	deadline += mach_absolute_time();
    uint64_t begin69=outcome && __atomic_load_n(&p1568_wait_on,__ATOMIC_RELAXED)?mach_absolute_time():0;
	lck_mtx_lock(&mali_queue_lock);
    bool immediate=mali_done_seq>=seq,slept=false;
	while (mali_done_seq < seq && timeout_ns != 0 && mach_absolute_time() < deadline) {
        slept=true;
		lck_mtx_sleep_deadline(&mali_queue_lock, LCK_SLEEP_DEFAULT, (event_t)&mali_done_seq, THREAD_UNINT, deadline);
	}
	done = mali_done_seq >= seq;
    if(outcome)*outcome=(immediate?1u:0u)|(slept?2u:0u)|(done?4u:0u)|(__atomic_load_n(&p11_dma_uncertain,__ATOMIC_ACQUIRE)?8u:0u);
	lck_mtx_unlock(&mali_queue_lock);
    if(begin69){
        __atomic_fetch_add(&p1569_bo[done?4:timeout_ns?2:1],1u,__ATOMIC_RELAXED);
        if(*outcome&8u)__atomic_fetch_add(&p1569_bo[3],1u,__ATOMIC_RELAXED);
        __atomic_fetch_add(&p1569_bo[5],mach_absolute_time()-begin69,__ATOMIC_RELAXED);
        __atomic_fetch_add(&p1569_bo[6],1u,__ATOMIC_RELAXED);
    }
    if(__atomic_load_n(&p1566_wait_on,__ATOMIC_RELAXED)){
        __atomic_fetch_add(&p1566_wait_all,1,__ATOMIC_RELAXED);
        if(immediate)__atomic_fetch_add(&p1566_wait_immediate,1,__ATOMIC_RELAXED);
        if(slept)__atomic_fetch_add(&p1566_wait_slept,1,__ATOMIC_RELAXED);
        if(!done)__atomic_fetch_add(&p1566_wait_failed,1,__ATOMIC_RELAXED);
    }
	return done;
}

bool
hakios_mali_wait(uint64_t seq,uint64_t timeout_ns){return hakios_p1567_wait(seq,timeout_ns,NULL);}

/* Called with gMaliLock held. A nonempty queue guarantees the worker
 * has a future completion/reap after this observation. It cannot reap
 * our new deferred entry before the caller releases gMaliLock. */
bool
hakios_p1583_reap_due(void)
{
    lck_mtx_lock(&mali_queue_lock);
    bool due=mali_queue_count!=0;
    lck_mtx_unlock(&mali_queue_lock);
    return due;
}
bool
hakios_mali_reclaim_safe(uint64_t seq)
{
    return !__atomic_load_n(&p11_dma_uncertain,__ATOMIC_ACQUIRE) &&
        (!seq || hakios_mali_wait(seq,0));
}

/* P1606 Step 1: conservative active GPU DVS (700 mV floor + 37.5 mV APM margin)
 * that coexists with P1597/P12 g3d_sleep (always raises BUCK6 to 950 mV before
 * power-off reset and during power-on, then rebases to gov_vsel() on wake). */
static void
p1606_gpu_dvs_start(void)
{
	if (!p1596_gpu_shadow_profile || mali_dvs)
		return;
	lck_mtx_lock(&mali_job_lock);
	bool ok = !p1277_dvs_live && !gov_dvs && gov_on && mali_acpm && acpm_ok &&
	    b6out_known && g3d_awake && g3d_lab_gpu_safe && g3d_lab_mv == 950 &&
	    !g3d_lab_fault && gov_level < GOV_LEVELS;
	for (unsigned i = 0; ok && i < GOV_LEVELS; i++) {
		if (!p1606_gpu_dvs_uv_valid(g3d_rates[i].uv))
			ok = false;
	}
	if (ok) {
		uint32_t old_margin = mali_dvs_margin, old_floor = mali_dvs_floor;
		mali_dvs_margin = P1606_GPU_DVS_MARGIN_UV;
		mali_dvs_floor = P1606_GPU_DVS_FLOOR_UV;
		uint8_t vsel = gov_vsel(gov_level);
		if (vsel >= P1606_GPU_DVS_MIN_VSEL && vsel <= B6OUT_MOST && rail_set(vsel)) {
			gov_dvs = true;
			p1606_gpu_dvs_active = true;
			rail_changed = true;
			say("p1606-gpu-dvs: enabled=1 floor_mv=%u margin_uv=%u cur_mhz=%u cur_mv=%u\n",
			    P1606_GPU_DVS_FLOOR_UV / 1000u, P1606_GPU_DVS_MARGIN_UV,
			    g3d_rates[gov_level].mhz, 300u + (uint32_t)vsel * 25u / 4u);
			for (unsigned i = 0; i < GOV_LEVELS; i++) {
				uint8_t lv = gov_vsel(i);
				say("p1606-gpu-dvs: opp %u MHz -> B6OUT %#x (%u mV, apm %u uV)\n",
				    g3d_rates[i].mhz, lv, 300u + (uint32_t)lv * 25u / 4u, g3d_rates[i].uv);
			}
		} else {
			mali_dvs_margin = old_margin;
			mali_dvs_floor = old_floor;
			(void)rail_set(B6OUT_950MV);
			say("p1606-gpu-dvs: enabled=0 reason=rail_set_failed fallback_mv=950\n");
		}
	}
	lck_mtx_unlock(&mali_job_lock);
}

/* Runs the steps, then reports once a minute what the GPU has done. */
static void
mali_thread(__unused void *parameter, __unused wait_result_t result)
{
	say("mali: the Galaxy S9's Mali-G72: steps 1 to %u of %u (mali=%u)\n", last_step, STEPS, last_step);
	for (step = 1; step <= last_step; step++) {
		say("mali: step %u: %s\n", step, steps[step - 1].name);
		if (!steps[step - 1].make()) {
			say("mali: step %u: FAILED; the steps after it are not made\n", step);
			break;
		}
		__atomic_store_n(&reached,step,__ATOMIC_RELEASE);
		say("mali: step %u: done\n", step);
	}
	if (job_page != 0) {
		/* After step 9, programs may already be using the GPU, so the tables change under the locks. */
		lck_mtx_lock(&mali_job_lock);
		lck_mtx_lock(&mali_lock);
		if (pt_top != NULL) {
			unmap_pages(FIRST_JOB_GPU, PAGE_SIZE);  /* removed before the page is freed, so the GPU has nothing to point at */
			if(p1272_power_present() && g3d_lab_protection_ok)as0_update(pt_transtab, pt_transcfg());
		}
		lck_mtx_unlock(&mali_lock);
		lck_mtx_unlock(&mali_job_lock);
		kmem_free(kernel_map, job_page, PAGE_SIZE);
		job_page = 0;
	}
	if (reached < STEPS) {
		if (powered_here) {
			g3d_off();
		} else if (reached >= 2) {
			say("mali: the G3D domain was on when found: left on%s\n", rail_changed ? ", and BUCK6 at 950 mV under it" : "");
		} else if (rail_changed && (rd(pmu, PMU_G3D_STATUS) & G3D_ON) == 0) {
			say("mali: BUCK6 back as it was found: B6OUT %#x\n", b6out_found);
			if (rail_set(b6out_found)) {
				rail_changed = false;
			}
		} else if (rail_changed) {
			/* The boot left the domain on and step 2 stopped at the clock. BUCK6 stays at 950 mV under the running GPU. */
			say("mali: the G3D domain is on: BUCK6 left at 950 mV under it\n");
		}
		say("mali: came up to step %u of %u: not there for programs\n", reached, STEPS);
		return;
	}
	say("mali: came up to step %u of %u: the GPU is there for programs (HakiosMali)\n", reached, STEPS);
	gov_start();
	/* One-time, fail-closed activation of the already validated P9 GPU gate;
	 * worker still waits >=10s after the LAST job and frame AND display OFF. */
	if (p12_gpu_boot_auto) p12_gpu_boot_enable();
	p1606_gpu_dvs_start();
	for (;;) {
		delay(60 * 1000 * 1000);
		printf("mali: step %u of %u; user space says %u%s; %u clients, %u buffers, %u job chains (%u failed), "
		    "%u pictures shown; %llu MB of the GPU's 4 GB of addresses in use\n", reached, STEPS, user_said,
		    user_said == 1 ? " -- a program ran a job on the GPU" : "", gMaliClients, gMaliBuffers, gMaliSubmits,
		    gMaliFailed, gMaliShown, mali_va.taken * MALI_VA_GRANULE >> 20);
		if (mali_dropped != 0 || mali_refused != 0) {
			printf("mali: %u job chains of clients whose jobs hung not run, %u submissions refused\n", mali_dropped,
			    mali_refused);
		}
		lck_mtx_lock(&kept_lock);
		for (uint32_t i = kept_next > KEPT_LINES ? kept_next - KEPT_LINES : 0; i < kept_next; i++) {
			printf("kept: %s\n", kept_lines[i % KEPT_LINES]);
		}
		lck_mtx_unlock(&kept_lock);
		if (gl_said != 0) {
			printf("mali: gl_test drew on %s; %u%% of the picture inside the triangle (26%% by geometry); "
			    "the middle pixel red %u green %u blue %u alpha %u\n", gl_said / 1000 == 1 ? "THE MALI" : "the processor",
			    gl_said % 1000, gl_middle & 0xff, (gl_middle >> 8) & 0xff, (gl_middle >> 16) & 0xff, gl_middle >> 24);
		}
		if (last_failure.count != 0) {
			printf("mali: the last of %u unfinished: slot %u, chain at %#llx, interrupts %#x, slot status %#x, "
			    "MMU interrupts %#x, fault status %#x at address %#x\n", last_failure.count, last_failure.slot,
			    last_failure.chain, last_failure.raw, last_failure.status, last_failure.mmu, last_failure.fault,
			    last_failure.fault_address);
			printf("mali: the GPU's tables at %#llx (ours at %#llx); for the fault's address: %#llx, %#llx, %#llx\n",
			    last_failure.transtab, pt_transtab, last_failure.walk[0], last_failure.walk[1], last_failure.walk[2]);
			for (uint32_t i = 0; i < gMaliBuffers && i < 32; i++) {
				printf("mali:   buffer %u at %#llx..%#llx (asked %#x, flags %#x)%s\n", i, gMaliMade[i].address,
				    gMaliMade[i].address + gMaliMade[i].size, gMaliMade[i].asked, gMaliMade[i].flags,
				    last_failure.fault_address >= gMaliMade[i].address &&
				    last_failure.fault_address < gMaliMade[i].address + gMaliMade[i].size ? "  <- the fault" : "");
			}
		}
	}
}

/* Called from hakios_input_init() (drivers/input/hakios.input.c) at boot. The steps run in a thread. */
void
hakios_mali_init(void)
{
	thread_t thread;

    unsigned shadow_profile=0;
    (void)PE_parse_boot_argn("c68",&shadow_profile,sizeof(shadow_profile));
    p1596_gpu_shadow_profile=shadow_profile==1;
	(void)PE_parse_boot_argn("mali_fastmap", &mali_fastmap, sizeof(mali_fastmap));
	(void)PE_parse_boot_argn("mali_trace", &mali_trace, sizeof(mali_trace));
	(void)PE_parse_boot_argn("mali_pll", &mali_pll, sizeof(mali_pll));
	(void)PE_parse_boot_argn("mali_mhz", &mali_mhz, sizeof(mali_mhz));
	(void)PE_parse_boot_argn("mali_acpm", &mali_acpm, sizeof(mali_acpm));
	(void)PE_parse_boot_argn("mali_gov", &mali_gov, sizeof(mali_gov));
    __atomic_store_n(&p1566_wait_on,hakios_p1566_requested()!=0,__ATOMIC_RELAXED);
    uint64_t profile75=mach_absolute_time();
    __atomic_store_n(&p1568_wait_on,hakios_p1568_requested()!=0,__ATOMIC_RELAXED);
    absolutetime_to_nanoseconds(mach_absolute_time()-profile75,&p1575_profile_ns);
    __atomic_store_n(&p1575_profile_ready,1u,__ATOMIC_RELEASE);
	(void)PE_parse_boot_argn("p122", &p122_enabled, sizeof(p122_enabled));
	if(p122_enabled!=1)p122_enabled=0;
	/* p12_gpu_boot_auto=1: Arm the existing guarded P9 automatic G3D screen-OFF gate after GPU initialization. */
	/* p1272_probe=1: enable one host-requested OFF capability and wake qualification. */
	(void)PE_parse_boot_argn("p1272_probe", &p1272_probe_enabled, sizeof(p1272_probe_enabled));
	p1272_probe_enabled=p1272_probe_enabled==1;
	(void)PE_parse_boot_argn("p12_gpu_boot_auto", &p12_gpu_boot_auto, sizeof(p12_gpu_boot_auto));
	p12_gpu_boot_auto = p12_gpu_boot_auto == 1 ? 1u : 0u;
	(void)PE_parse_boot_argn("mali_probe", &mali_probe, sizeof(mali_probe));
	mali_probe = mali_probe != 0;
	(void)PE_parse_boot_argn("p3power", &p3power, sizeof(p3power));
	p3power = p3power != 0;
	(void)PE_parse_boot_argn("p3rail", &p3rail, sizeof(p3rail));
	p3rail = p3rail != 0;
	if (p3power && !mali_probe) {
		say("mali-power: p3power=1 also needs mali_probe=1 for existing 5s schedule; inactive\n");
		p3power=0;
	}
	if(p3power) say("mali-power: P3 read-only PMU/CMU probe on existing 5s governor; rail_read=%u (0=no ACPM transactions), thermal caps unchanged\n",p3rail);
	(void)PE_parse_boot_argn("g3d_sleep", &g3d_sleep, sizeof(g3d_sleep));
	(void)PE_parse_boot_argn("g3d_sleep_ms", &g3d_sleep_ms, sizeof(g3d_sleep_ms));
	g3d_sleep_ms = g3d_sleep_ms < 500 ? 500 : g3d_sleep_ms > 60000 ? 60000 : g3d_sleep_ms;
	(void)PE_parse_boot_argn("mali_max", &mali_max, sizeof(mali_max));
	(void)PE_parse_boot_argn("mali_dvs", &mali_dvs, sizeof(mali_dvs));
	uint32_t rev7_profile=0;
	(void)PE_parse_boot_argn("p1277",&rev7_profile,sizeof(rev7_profile));
	(void)PE_parse_boot_argn("p1277_gpu_dvs", &p1277_gpu_dvs, sizeof(p1277_gpu_dvs));
	/* Permission only: user must explicitly enable the runtime pilot. */
	p1277_gpu_dvs = (p1277_gpu_dvs == 1 || rev7_profile == 1) && !mali_dvs && mali_acpm;
	(void)PE_parse_boot_argn("mali_dvs_margin", &mali_dvs_margin, sizeof(mali_dvs_margin));
	(void)PE_parse_boot_argn("mali_dvs_floor", &mali_dvs_floor, sizeof(mali_dvs_floor));
	(void)PE_parse_boot_argn("mali_nap_us", &mali_nap_us, sizeof(mali_nap_us));
	mali_nap_us = mali_nap_us < 10 ? 10 : mali_nap_us > 1000 ? 1000 : mali_nap_us;
	uint32_t rev7_active=0;
	if(PE_parse_boot_argn("p1277_active",&rev7_active,sizeof(rev7_active)) && rev7_active==1)mali_irq=1;
	(void)PE_parse_boot_argn("mali_irq", &mali_irq, sizeof(mali_irq));
    mali_irq = mali_irq != 0;
    uint32_t rev9=0,rev8=0,rev7=0;
    if(p122_enabled && PE_parse_boot_argn("p1279",&rev9,sizeof(rev9)) && rev9==1 &&
        PE_parse_boot_argn("p1278",&rev8,sizeof(rev8)) && (rev8==1 || rev8==2) &&
        PE_parse_boot_argn("p1277",&rev7,sizeof(rev7)) && rev7==1){
        p1279_hash_mode=2;
        p11_profile=true;p11_hash_policy=0;
        p1279_irq_auto=1;p1279_irq_state=1;mali_irq=1;
        p1279_wait0=mali_irq_waits;p1279_late0=mali_irq_late;
    }
	if (!PE_parse_boot_argn("mali", &last_step, sizeof(last_step)) || last_step == 0) {
		return;
	}
	if (pe_arm_get_soc_base_phys() != STARLTE_SOC_BASE) {
		say("mali: mali= is for the Galaxy S9 (the loader's platform starlte, registers from %#lx), and this is not it "
		    "(%#lx): nothing touched\n", STARLTE_SOC_BASE, (unsigned long)pe_arm_get_soc_base_phys());
		return;
	}
	if (last_step > STEPS) {
		last_step = STEPS;
	}
	if (g3d_sleep && (!mali_gov || last_step < STEPS)) {
		say("mali: g3d_sleep=1 needs mali_gov=1 and mali=%u; not gated (mali_gov=%u, mali=%u)\n", STEPS, mali_gov,
		    last_step);
		g3d_sleep = 0;
	}
	if (g3d_sleep) {
		say("mali: g3d_sleep=1: the G3D and BUCK6 go off after %u ms with no job and no frame; the first job brings "
		    "them back\n", g3d_sleep_ms);
	}
	if (kernel_thread_start(mali_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

bool hakios_p1594_gpu_is_off(void);
bool hakios_p1594_gpu_is_off(void)
{
	return (g3d_sleep != 0 || g3d_lab_gate == 1) &&
	    !__atomic_load_n(&g3d_awake, __ATOMIC_ACQUIRE) &&
	    g3d_lab_fault == 0;
}
