/*
 * The SoC's temperature, whichever phone (hakios.thermal_provider.h): the one owner of kern.hakios.thermal_* and
 * hakios_thermal_max_mc(). A phone's temperature driver registers its variables (hakios_thermal_register()); the names
 * read them each time they are asked for. Until one registers, and in a kernel with no such driver, they read as the
 * POCO's driver left them before its first read: -273000, "", "", 0.
 *
 * Why it is here. The POCO's hakios.thermal.c (THERMAL) and the S9's hakios.exynos_tmu.c (EXYNOS_TMU) each defined these
 * names and the function themselves, so a kernel could not have both drivers in; the panel's brightness was untangled
 * the same way (drivers/display/panel/hakios.backlight.cpp, hakios_panel_register()). Nothing is said in the log here, so that a
 * phone's log is what it was.
 */
#include <stdint.h>
#include <stdbool.h>
#include <libkern/libkern.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/proc.h>

#include "hakios.thermal_provider.h"
#include "hakios.p12714_policy.h"
#include "hakios.p152_policy.h"
#include "hakios.p1546_policy.h"
#include "hakios.p1563_window.h"
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <kern/hakios_p125.h>

SYSCTL_DECL(_kern_hakios);

static const struct hakios_thermal_provider *provider;

/* once, at a driver's start (STARTUP, one thread): the first keeps the names */
int
hakios_thermal_register(const struct hakios_thermal_provider *p)
{
	if (p == NULL || p->name == NULL || p->max_mc == NULL || p->hottest == NULL || p->sensors == NULL || p->reads == NULL) {
		return EINVAL;
	}
	if (provider != NULL) {
		return EBUSY;
	}
	provider = p;
	return 0;
}

const char *
hakios_thermal_provider_name(void)
{
	return provider != NULL ? provider->name : NULL;
}

int
hakios_thermal_max_mc(void)
{
	return provider != NULL ? *provider->max_mc : HAKIOS_THERMAL_NOT_READ_MC;
}

/* arg2: which name. Read only: the same int or string the driver's own SYSCTL_INT/SYSCTL_STRING gave. */
enum { MAX_MC, HOTTEST, SENSORS, READS };

static int
thermal_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
	switch (arg2) {
	case MAX_MC:
		return sysctl_handle_int(oidp, NULL, hakios_thermal_max_mc(), req);
	case READS:
		return sysctl_handle_int(oidp, NULL, provider != NULL ? *provider->reads : 0, req);
	case HOTTEST:
		return sysctl_handle_string(oidp, __DECONST(char *, provider != NULL ? provider->hottest : ""), 0, req);
	case SENSORS:
		return sysctl_handle_string(oidp, __DECONST(char *, provider != NULL ? provider->sensors : ""), 0, req);
	}
	return EINVAL;
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, thermal_max_mc, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, MAX_MC, thermal_sysctl, "I",
    "the hottest valid temperature sensor of the SoC, in millidegrees (-273000: none read)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, thermal_hottest, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, HOTTEST, thermal_sysctl, "A",
    "the name of that sensor");
SYSCTL_PROC(_kern_hakios, OID_AUTO, thermal_sensors, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, SENSORS, thermal_sysctl, "A",
    "every sensor and its temperature in degrees: \"cpu-0-0=41.2 gpuss-0=38.0 ...\"");
SYSCTL_PROC(_kern_hakios, OID_AUTO, thermal_reads, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, READS, thermal_sysctl, "I",
    "how many times the sensors were read");

/* Only TMU worker updates heat. Other callers consume atomic publications. */
static struct p14_heat p14_heat;
static struct p152_heat p152_heat={.gpu=4};
static uint64_t p152_word; /* ms[63:16], valid[15], gpu[14:12], state[10:8], fps[7:0] */
static uint64_t p152_samples;
static int p152_slopes[3];
static unsigned p152_rise_mask;
/* One TMU writer, fixed boot buckets, retained first post-park-wake
 * temperature series. Atomic fields are observational, not admission. */
static struct {unsigned n,valid,peak_big,peak_lit,peak_gpu;} p1521_boot[6];
static uint64_t p1521_wake_at;
static unsigned p1521_wake_gen,p1521_wake_n,p1521_wake_last_off;
static uint64_t p1521_wake_rows[16];
static unsigned p1522_gpu_window;
unsigned hakios_p1522_gpu_window(void);
unsigned hakios_p1522_gpu_window(void){return __atomic_load_n(&p1522_gpu_window,__ATOMIC_ACQUIRE);}
extern bool hakios_p148_guarded_off(void);
extern int hakios_display_requested_on(void);
/* Explicit diagnostic only. Ordinary requested OFF is not a panel-park
 * witness. The TMU writer owns the edge and retained generation. */
static unsigned p1543_wake_state,p1543_wake_park,p1543_wake_gen,p1545_static_window;
static uint64_t p1543_wake_deadline,p1543_wake_start,p1543_wake_until;
unsigned hakios_p1543_wake_active(void);
unsigned hakios_p1543_wake_active(void){
    if(__atomic_load_n(&p1543_wake_state,__ATOMIC_ACQUIRE)!=3 ||
       mach_absolute_time()>=__atomic_load_n(&p1543_wake_until,__ATOMIC_ACQUIRE))return 0;
    return __atomic_load_n(&p1543_wake_gen,__ATOMIC_ACQUIRE);
}
bool hakios_p1543_live_name(uint32_t pid,uint64_t identity,char *out,unsigned size);
bool hakios_p1543_live_name(uint32_t pid,uint64_t identity,char *out,unsigned size){
    if(!pid || !identity || size<2)return false;
    proc_t p=proc_find((int)pid);if(!p)return false;
    task_t t=proc_task(p);bool ok=false;
    if(t && hakios_p125_task_id(t)==identity){
        const char *s=proc_best_name(p);unsigned n=0;
        if(s)for(;n+1<size && s[n];n++){
            unsigned char c=(unsigned char)s[n];out[n]=(c>32 && c<127 && c!=':' && c!=',' && c!='=')?(char)c:'_';
        }
        out[n]=0;ok=n && proc_task(p)==t && hakios_p125_task_id(t)==identity;
    }
    proc_rele(p);return ok;
}
static int p1543_wake_arm(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    unsigned state=__atomic_load_n(&p1543_wake_state,__ATOMIC_ACQUIRE);
    int v=state>=1 && state<=3?1:0;
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v!=1 && v!=2)return EINVAL;
    unsigned gfx=0;if(!PE_parse_boot_argn("w43",&gfx,sizeof(gfx)) || gfx!=1)return EPERM;
    if((state!=0 && state!=4 && state!=5) || hakios_display_requested_on()!=1)return EBUSY;
    unsigned expected=state;
    if(!__atomic_compare_exchange_n(&p1543_wake_state,&expected,6,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
    uint64_t span=0;nanoseconds_to_absolutetime(45ull*NSEC_PER_SEC,&span);
    __atomic_store_n(&p1543_wake_deadline,mach_absolute_time()+span,__ATOMIC_RELEASE);
    __atomic_store_n(&p1543_wake_gen,0,__ATOMIC_RELAXED);
    __atomic_store_n(&p1543_wake_park,0,__ATOMIC_RELAXED);
    __atomic_store_n(&p1543_wake_start,0,__ATOMIC_RELAXED);
    __atomic_store_n(&p1543_wake_until,0,__ATOMIC_RELAXED);
    __atomic_store_n(&p1545_static_window,(unsigned)(v==2),__ATOMIC_RELAXED);
    __atomic_store_n(&p1543_wake_state,1,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1543_wake_arm,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1543_wake_arm,"I","One 45s observational requested OFF/ON wake window; no panel writes");
static int p1543_wake_window(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned state=__atomic_load_n(&p1543_wake_state,__ATOMIC_ACQUIRE);
    char out[256];snprintf(out,sizeof(out),"version=1 state=%u gen=%u park=%u start=%llu until=%llu scope=requested_on_sample static=%u",
        state,__atomic_load_n(&p1543_wake_gen,__ATOMIC_ACQUIRE),__atomic_load_n(&p1543_wake_park,__ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&p1543_wake_start,__ATOMIC_ACQUIRE),(unsigned long long)__atomic_load_n(&p1543_wake_until,__ATOMIC_ACQUIRE),__atomic_load_n(&p1545_static_window,__ATOMIC_RELAXED));
    if(state!=__atomic_load_n(&p1543_wake_state,__ATOMIC_ACQUIRE))return EBUSY;
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1543_wake_window,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1543_wake_window,"A","Retained requested-ON observation; park separately witnessed");
static int p1543_wake_config(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned gfx=0,freeze=0,cache=0;
    (void)PE_parse_boot_argn("w43",&gfx,sizeof(gfx));
    (void)PE_parse_boot_argn("wallpaper_freeze",&freeze,sizeof(freeze));
    (void)PE_parse_boot_argn("wallpaper_cache",&cache,sizeof(cache));
    char out[160];snprintf(out,sizeof(out),"version=1 gfx=%u freeze=%u cache=%u scope=boot_request_not_applied",gfx,freeze,cache);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1543_wake_config,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1543_wake_config,"A","Diagnostic boot configuration, not wallpaper application proof");
static unsigned p1533_boot_disabled;
static void p1521_trace_heat(uint64_t ms,int big,int lit,int gpu,unsigned valid,unsigned state){
    /* First TMU to absolute boot 180s; six non-overlapping bins. */
    if(!__atomic_load_n(&hakios_p1532_boot_start,__ATOMIC_ACQUIRE)){
        uint64_t start=mach_absolute_time(),span=0;unsigned trace=1;
        (void)PE_parse_boot_argn("b33",&trace,sizeof(trace));
        p1533_boot_disabled=trace==0;
        nanoseconds_to_absolutetime(30ull*NSEC_PER_SEC,&span);
        __atomic_store_n(&hakios_p1533_boot_span,span,__ATOMIC_RELEASE);
        __atomic_store_n(&hakios_p1532_boot_start,start,__ATOMIC_RELEASE);
        __atomic_store_n(&hakios_p1532_boot_until,6*span,__ATOMIC_RELEASE);
        __atomic_store_n(&hakios_p1532_boot_active,!p1533_boot_disabled && start<6*span,__ATOMIC_RELEASE);
    }else if(mach_absolute_time()>=__atomic_load_n(&hakios_p1532_boot_until,__ATOMIC_ACQUIRE)){
        __atomic_store_n(&hakios_p1532_boot_active,0,__ATOMIC_RELEASE);
    }
    if(ms<180000){
        unsigned i=(unsigned)(ms/30000);
        /* Record independently valid zone peaks even before battery ADC
         * becomes usable; full-sample validity is a separate count. */
        if(big>=1000 && big<150000 && big>(int)__atomic_load_n(&p1521_boot[i].peak_big,__ATOMIC_RELAXED))__atomic_store_n(&p1521_boot[i].peak_big,(unsigned)big,__ATOMIC_RELAXED);
        if(lit>=1000 && lit<150000 && lit>(int)__atomic_load_n(&p1521_boot[i].peak_lit,__ATOMIC_RELAXED))__atomic_store_n(&p1521_boot[i].peak_lit,(unsigned)lit,__ATOMIC_RELAXED);
        if(gpu>=1000 && gpu<150000 && gpu>(int)__atomic_load_n(&p1521_boot[i].peak_gpu,__ATOMIC_RELAXED))__atomic_store_n(&p1521_boot[i].peak_gpu,(unsigned)gpu,__ATOMIC_RELAXED);
        if(valid)__atomic_fetch_add(&p1521_boot[i].valid,1,__ATOMIC_RELAXED);
        __atomic_fetch_add(&p1521_boot[i].n,1,__ATOMIC_RELEASE);
    }
    unsigned short_state=__atomic_load_n(&p1543_wake_state,__ATOMIC_ACQUIRE);
    uint64_t short_now=mach_absolute_time();
    bool park=hakios_p148_guarded_off();
    int requested=hakios_display_requested_on();
    if(short_state>=1 && short_state<=3 && short_now>=__atomic_load_n(&p1543_wake_deadline,__ATOMIC_ACQUIRE)){
        __atomic_store_n(&p1543_wake_state,5,__ATOMIC_RELEASE);
        if(short_state==2)p1521_wake_last_off=0;
        short_state=5;
    }
    if(short_state==1 && requested==0){
        short_state=__atomic_load_n(&p1545_static_window,__ATOMIC_RELAXED)?5:2;
        __atomic_store_n(&p1543_wake_state,short_state,__ATOMIC_RELEASE);
    }
    if(short_state==2 && park)__atomic_store_n(&p1543_wake_park,1,__ATOMIC_RELEASE);
    if(short_state==3){
        uint64_t end=__atomic_load_n(&p1543_wake_until,__ATOMIC_ACQUIRE);
        if(requested!=1){__atomic_store_n(&p1543_wake_state,5,__ATOMIC_RELEASE);short_state=5;__atomic_store_n(&p1522_gpu_window,0,__ATOMIC_RELEASE);__atomic_store_n(&hakios_p1523_cpu_gen,0,__ATOMIC_RELEASE);}
        else if(short_now>=end){__atomic_store_n(&p1543_wake_state,4,__ATOMIC_RELEASE);short_state=4;}
    }
    if(park || (short_state==2 && requested==0)){p1521_wake_last_off=1;__atomic_store_n(&p1522_gpu_window,0,__ATOMIC_RELEASE);__atomic_store_n(&hakios_p1523_cpu_gen,0,__ATOMIC_RELEASE);return;}
    if(hakios_display_requested_on()!=1){__atomic_store_n(&p1522_gpu_window,0,__ATOMIC_RELEASE);__atomic_store_n(&hakios_p1523_cpu_gen,0,__ATOMIC_RELEASE);return;}
    bool static_start=short_state==1 && __atomic_load_n(&p1545_static_window,__ATOMIC_RELAXED) && requested==1;
    if(p1521_wake_last_off || static_start){
        p1521_wake_last_off=0;
        __atomic_store_n(&p1521_wake_n,0,__ATOMIC_RELEASE);
        __atomic_fetch_add(&p1521_wake_gen,1,__ATOMIC_ACQ_REL);
        __atomic_store_n(&p1521_wake_at,ms,__ATOMIC_RELEASE);
        /* Publish one fixed 16s completed-recount window. No scheduling
         * policy, no OFF lease and no USB-driven tracing. */
        uint64_t start=mach_absolute_time(),span=0;
        nanoseconds_to_absolutetime(16ull*NSEC_PER_SEC,&span);
        __atomic_store_n(&hakios_p1523_cpu_gen,0,__ATOMIC_RELEASE);
        __atomic_store_n(&hakios_p1523_cpu_start,start,__ATOMIC_RELEASE);
        __atomic_store_n(&hakios_p1523_cpu_until,start+span,__ATOMIC_RELEASE);
        __atomic_store_n(&hakios_p1523_cpu_gen,__atomic_load_n(&p1521_wake_gen,__ATOMIC_RELAXED),__ATOMIC_RELEASE);
        if(short_state==2 || static_start){
            __atomic_store_n(&p1543_wake_gen,__atomic_load_n(&p1521_wake_gen,__ATOMIC_RELAXED),__ATOMIC_RELAXED);
            __atomic_store_n(&p1543_wake_start,start,__ATOMIC_RELAXED);
            __atomic_store_n(&p1543_wake_until,start+span,__ATOMIC_RELAXED);
            __atomic_store_n(&p1543_wake_state,3,__ATOMIC_RELEASE);
        }
    }
    uint64_t at=__atomic_load_n(&p1521_wake_at,__ATOMIC_RELAXED);
    if(at && ms>=at && ms-at>=18000)__atomic_store_n(&hakios_p1523_cpu_gen,0,__ATOMIC_RELEASE);
    unsigned n=__atomic_load_n(&p1521_wake_n,__ATOMIC_RELAXED);
    __atomic_store_n(&p1522_gpu_window,at && ms>=at && ms-at<16000?
        __atomic_load_n(&p1521_wake_gen,__ATOMIC_RELAXED):0,__ATOMIC_RELEASE);
    if(at && ms>=at && ms-at<16000 && n<16){
        /* Quantize to whole degrees; 255 denotes invalid. Upper 16 bits
         * store elapsed ms, not inferred time of actual panel wake. */
        unsigned b=big>=1000&&big<150000?(unsigned)big/1000:255;
        unsigned l=lit>=1000&&lit<150000?(unsigned)lit/1000:255;
        unsigned g=gpu>=1000&&gpu<150000?(unsigned)gpu/1000:255;
        uint64_t row=((ms-at)<<32)|((uint64_t)state<<24)|((uint64_t)b<<16)|((uint64_t)l<<8)|g;
        __atomic_store_n(&p1521_wake_rows[n],row,__ATOMIC_RELAXED);
        __atomic_store_n(&p1521_wake_n,n+1,__ATOMIC_RELEASE);
    }
}
static uint64_t p152_ms(void){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/NSEC_PER_MSEC;}
static uint64_t p152_read(void){
    uint64_t w=__atomic_load_n(&p152_word,__ATOMIC_ACQUIRE),at=w>>16,now=p152_ms();
    if(!at || now<at || now-at>2000){
        unsigned state=((w>>8)&7u)==P152_CRITICAL?P152_CRITICAL:P152_BLIND;
        return (uint64_t)(state<<8)|20u;
    }
    return w;
}
unsigned hakios_p152_state(void){return (unsigned)((p152_read()>>8)&7u);}
static unsigned p1563_window_enabled,p1563_window_prev,p1565_window_enabled,p1570_window_enabled,p1570_window_prev,p1577_window_prev;
unsigned hakios_p152_cpu_cap(unsigned big){
    unsigned existing=p152_cpu_limit(hakios_p152_state(),big);
    if(!__atomic_load_n(&p1563_window_enabled,__ATOMIC_ACQUIRE))return existing;
    uint64_t ms=p152_ms();
    existing=p1572_late_cap(existing,big,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ms);
    existing=p1577_reactivation_cap(existing,big,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ms);
    existing=p1587_poster_cap(existing,big,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ms);
    return p1565_dual_window(p1563_big_window(p1571_early_cap(existing,big,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ms),big,1,ms),big,__atomic_load_n(&p1565_window_enabled,__ATOMIC_ACQUIRE),ms);
}
unsigned hakios_p152_gpu_cap(void){return (unsigned)((p152_read()>>12)&7u);}
unsigned hakios_p152_ready(void){
    uint64_t w=p152_read();return (w&(1u<<15)) && ((w>>8)&7u)==P152_NORMAL;
}
static unsigned p14_enabled,p14_fps,p14_stop,p14_requested,p14_effective,p14_measured,p14_unsatisfied;
static uint64_t p14_at,p14_transitions,p14_refused;
static uint64_t p14_batt_at;
static uint64_t p14_batt_word;
static unsigned p152_batt_pub;
static unsigned p14_stop_reason,p14_soc_strikes,p14_batt_strikes;
static unsigned p14_physical_mhz;
static int p141_slope,p141_hottest,p141_battery;
static unsigned p141_metal_pacing;
static unsigned p1546_enabled,p1546_ready,p1547_enabled;
unsigned hakios_p1547_enabled(void){return __atomic_load_n(&p1547_enabled,__ATOMIC_ACQUIRE);}
static unsigned p1522_gl_stride=1;
unsigned hakios_p1546_enabled(void){return __atomic_load_n(&p1546_enabled,__ATOMIC_ACQUIRE);}
unsigned hakios_p1546_ready(void){return __atomic_load_n(&p1546_ready,__ATOMIC_ACQUIRE);}
void hakios_p1546_mark_ready(void){
    if(hakios_p1546_enabled() && !__atomic_exchange_n(&p1546_ready,1,__ATOMIC_ACQ_REL))
        printf("p1546-policy: startup_ramp_done first_present quiet=1\n");
}
/* The charger worker can run before the first TMU publication. Parse the
 * same paired boot contract rather than depending on thermal enable order. */
static bool p1568_flag(void){unsigned v=0;return PE_parse_boot_argn("c68",&v,sizeof(v)) && v==1;}
static bool p1567_flag(void){unsigned v=0;return (PE_parse_boot_argn("c67",&v,sizeof(v)) && v==1) || p1568_flag();}
static bool p1566_flag(void){unsigned v=0;return (PE_parse_boot_argn("c66",&v,sizeof(v)) && v==1) || p1567_flag();}
static bool p1565_flag(void){unsigned v=0;return (PE_parse_boot_argn("c65",&v,sizeof(v)) && v==1) || p1566_flag();}
static bool p1564_flag(void){unsigned v=0;return (PE_parse_boot_argn("c64",&v,sizeof(v)) && v==1) || p1565_flag();}
static bool p1563_flag(void){unsigned v=0;return (PE_parse_boot_argn("c63",&v,sizeof(v)) && v==1) || p1564_flag();}
static bool p1562_flag(void){unsigned v=0;return (PE_parse_boot_argn("c62",&v,sizeof(v)) && v==1) || p1563_flag();}
static bool p1561_flag(void){unsigned v=0;return (PE_parse_boot_argn("c61",&v,sizeof(v)) && v==1) || p1562_flag();}
static bool p1560_flag(void){unsigned v=0;return (PE_parse_boot_argn("c60",&v,sizeof(v)) && v==1) || p1561_flag();}
static bool p1559_flag(void){unsigned v=0;return (PE_parse_boot_argn("c59",&v,sizeof(v)) && v==1) || p1560_flag();}
static bool p1558_flag(void){unsigned v=0;return (PE_parse_boot_argn("c58",&v,sizeof(v)) && v==1) || p1559_flag();}
static bool p1557_flag(void){unsigned v=0;return (PE_parse_boot_argn("c57",&v,sizeof(v)) && v==1) || p1558_flag();}
static bool p1556_flag(void){unsigned v=0;return (PE_parse_boot_argn("c56",&v,sizeof(v)) && v==1) || p1557_flag();}
unsigned hakios_p1548_requested(void){
    unsigned c=0,d=0,e=0,f=0,g=0,h=0,j=0,k=0,other=0,p=0,r=0,b=0,v=0;
    bool old=PE_parse_boot_argn("c48",&c,sizeof(c)),now=PE_parse_boot_argn("c49",&d,sizeof(d));
    bool integrated=PE_parse_boot_argn("c50",&e,sizeof(e));
    bool source=PE_parse_boot_argn("c51",&f,sizeof(f));
    bool complete=PE_parse_boot_argn("c52",&g,sizeof(g));
    bool producer=PE_parse_boot_argn("c53",&h,sizeof(h));
    bool demand=PE_parse_boot_argn("c54",&j,sizeof(j));
    bool efficient=PE_parse_boot_argn("c55",&k,sizeof(k));
    unsigned life=0;bool life_present=PE_parse_boot_argn("c56",&life,sizeof(life));
    unsigned verified=0;bool verified_present=PE_parse_boot_argn("c57",&verified,sizeof(verified));
    unsigned efficient58=0;bool present58=PE_parse_boot_argn("c58",&efficient58,sizeof(efficient58));
    unsigned efficient59=0;bool present59=PE_parse_boot_argn("c59",&efficient59,sizeof(efficient59));
    unsigned efficient60=0;bool present60=PE_parse_boot_argn("c60",&efficient60,sizeof(efficient60));
    unsigned efficient61=0;bool present61=PE_parse_boot_argn("c61",&efficient61,sizeof(efficient61));
    unsigned efficient62=0;bool present62=PE_parse_boot_argn("c62",&efficient62,sizeof(efficient62));
    unsigned efficient63=0;bool present63=PE_parse_boot_argn("c63",&efficient63,sizeof(efficient63));
    unsigned efficient64=0;bool present64=PE_parse_boot_argn("c64",&efficient64,sizeof(efficient64));
    unsigned efficient65=0;bool present65=PE_parse_boot_argn("c65",&efficient65,sizeof(efficient65));
    unsigned efficient66=0;bool present66=PE_parse_boot_argn("c66",&efficient66,sizeof(efficient66));
    unsigned efficient67=0;bool present67=PE_parse_boot_argn("c67",&efficient67,sizeof(efficient67));
    unsigned efficient68=0;bool present68=PE_parse_boot_argn("c68",&efficient68,sizeof(efficient68));
    if(present68){if(present67 || efficient68!=1)return 0;present67=true;efficient67=1;}
    if(present67){if(present66 || efficient67!=1)return 0;present66=true;efficient66=1;}
    if(present66){if(present65 || efficient66!=1)return 0;present65=true;efficient65=1;}
    if(present65){if(present64 || efficient65!=1)return 0;present64=true;efficient64=1;}
    if(present64){if(present63 || efficient64!=1)return 0;present63=true;efficient63=1;}
    if(present63){if(present62 || efficient63!=1)return 0;present62=true;efficient62=1;}
    if(present62){if(present61 || efficient62!=1)return 0;present61=true;efficient61=1;}
    if(present61){if(present60 || efficient61!=1)return 0;present60=true;efficient60=1;}
    if(present60){if(present59 || efficient60!=1)return 0;present59=true;efficient59=1;}
    if(present59){if(present58 || efficient59!=1)return 0;present58=true;efficient58=1;}
    if(present58){if(verified_present || efficient58!=1)return 0;verified_present=true;verified=1;}
    if(verified_present){if(life_present || verified!=1)return 0;life_present=true;life=1;}
    if(life_present){if(efficient || life!=1)return 0;efficient=true;k=1;}
    return ((!efficient && ((!demand && ((!producer && ((!complete && (( !source && (((old!=now) && !integrated && ((old && c==1) || (now && d==1))) ||
        (!old && !now && integrated && e==1))) || (!old && !now && !integrated && source && f==1))) ||
        (!old && !now && !integrated && !source && complete && g==1))) ||
        (!old && !now && !integrated && !source && !complete && producer && h==1))) ||
        (!old && !now && !integrated && !source && !complete && !producer && demand && j==1))) ||
        (!old && !now && !integrated && !source && !complete && !producer && !demand && efficient && k==1)) &&
       !PE_parse_boot_argn("c46",&other,sizeof(other)) &&
       !PE_parse_boot_argn("c47",&other,sizeof(other)) &&
       !PE_parse_boot_argn("w43",&other,sizeof(other)) &&
       !PE_parse_boot_argn("i37",&other,sizeof(other)) &&
       !PE_parse_boot_argn("max77705_wdt",&other,sizeof(other)) &&
       PE_parse_boot_argn("p1279",&p,sizeof(p)) && p==1 &&
       PE_parse_boot_argn("p1278",&r,sizeof(r)) && r==2 &&
       PE_parse_boot_argn("p1277",&v,sizeof(v)) && v==1 &&
       PE_parse_boot_argn("p122",&b,sizeof(b)) && b==1;
}
unsigned hakios_p1549_requested(void){
    unsigned c=0,d=0,e=0,f=0,g=0,j=0,k=0;
    return hakios_p1548_requested() && ((PE_parse_boot_argn("c49",&c,sizeof(c)) && c==1) ||
        (PE_parse_boot_argn("c50",&d,sizeof(d)) && d==1) || (PE_parse_boot_argn("c51",&e,sizeof(e)) && e==1) || (PE_parse_boot_argn("c52",&f,sizeof(f)) && f==1) || (PE_parse_boot_argn("c53",&g,sizeof(g)) && g==1) || (PE_parse_boot_argn("c54",&j,sizeof(j)) && j==1) || ((PE_parse_boot_argn("c55",&k,sizeof(k)) && k==1) || p1556_flag()));
}
static unsigned p1550_enabled,p1552_enabled;
unsigned hakios_p1552_enabled(void){return __atomic_load_n(&p1552_enabled,__ATOMIC_ACQUIRE);}
unsigned hakios_p1550_enabled(void){return __atomic_load_n(&p1550_enabled,__ATOMIC_ACQUIRE);}
unsigned hakios_p1550_requested(void){
    unsigned c=0,d=0,e=0,f=0,j=0,k=0;return hakios_p1549_requested() && ((PE_parse_boot_argn("c50",&c,sizeof(c)) && c==1) || (PE_parse_boot_argn("c51",&d,sizeof(d)) && d==1) || (PE_parse_boot_argn("c52",&e,sizeof(e)) && e==1) || (PE_parse_boot_argn("c53",&f,sizeof(f)) && f==1) || (PE_parse_boot_argn("c54",&j,sizeof(j)) && j==1) || ((PE_parse_boot_argn("c55",&k,sizeof(k)) && k==1) || p1556_flag()));
}
unsigned hakios_p1551_requested(void){
    unsigned c=0,d=0,e=0,j=0,k=0;return hakios_p1550_requested() && ((PE_parse_boot_argn("c51",&c,sizeof(c)) && c==1) || (PE_parse_boot_argn("c52",&d,sizeof(d)) && d==1) || (PE_parse_boot_argn("c53",&e,sizeof(e)) && e==1) || (PE_parse_boot_argn("c54",&j,sizeof(j)) && j==1) || ((PE_parse_boot_argn("c55",&k,sizeof(k)) && k==1) || p1556_flag()));
}
unsigned hakios_p1552_requested(void){
    unsigned c=0,d=0,j=0,k=0;return hakios_p1551_requested() && ((PE_parse_boot_argn("c52",&c,sizeof(c)) && c==1) || (PE_parse_boot_argn("c53",&d,sizeof(d)) && d==1) || (PE_parse_boot_argn("c54",&j,sizeof(j)) && j==1) || ((PE_parse_boot_argn("c55",&k,sizeof(k)) && k==1) || p1556_flag()));
}
unsigned hakios_p1553_requested(void){
    unsigned c=0,j=0,k=0;return hakios_p1552_requested() && ((PE_parse_boot_argn("c53",&c,sizeof(c)) && c==1) || (PE_parse_boot_argn("c54",&j,sizeof(j)) && j==1) || ((PE_parse_boot_argn("c55",&k,sizeof(k)) && k==1) || p1556_flag()));
}
unsigned hakios_p1554_requested(void){
    unsigned c=0,k=0;return hakios_p1553_requested() && ((PE_parse_boot_argn("c54",&c,sizeof(c)) && c==1) || ((PE_parse_boot_argn("c55",&k,sizeof(k)) && k==1) || p1556_flag()));
}
unsigned hakios_p1555_requested(void){
    unsigned c=0;return hakios_p1554_requested() && ((PE_parse_boot_argn("c55",&c,sizeof(c)) && c==1) || p1556_flag());
}
unsigned hakios_p1556_requested(void){return hakios_p1555_requested() && p1556_flag();}
unsigned hakios_p1557_requested(void){return hakios_p1556_requested() && p1557_flag();}
unsigned hakios_p1558_requested(void){return hakios_p1557_requested() && p1558_flag();}
unsigned hakios_p1559_requested(void){return hakios_p1558_requested() && p1559_flag();}
unsigned hakios_p1560_requested(void){return hakios_p1559_requested() && p1560_flag();}
unsigned hakios_p1561_requested(void){return hakios_p1560_requested() && p1561_flag();}
unsigned hakios_p1562_requested(void){return hakios_p1561_requested() && p1562_flag();}
unsigned hakios_p1563_requested(void){return hakios_p1562_requested() && p1563_flag();}
unsigned hakios_p1564_requested(void){return hakios_p1563_requested() && p1564_flag();}
unsigned hakios_p1565_requested(void){return hakios_p1564_requested() && p1565_flag();}
unsigned hakios_p1566_requested(void){return hakios_p1565_requested() && p1566_flag();}
unsigned hakios_p1567_requested(void){return hakios_p1566_requested() && p1567_flag();}
unsigned hakios_p1568_requested(void){return hakios_p1567_requested() && p1568_flag();}
/* Called only for an unrecovered ARM64 user abort, before exception_triage.
 * Keep BSD proc.h and process APIs in this BSD translation unit: including
 * proc.h in sleh.c collides with OSFMK libsa daddr_t/dev_t and clock_t. */
void hakios_p1562_poster_fault(unsigned long long pc, unsigned long long far, unsigned long long lr, unsigned long long sp, unsigned long long fp, unsigned esr, long long code){
    static unsigned p1562_fault_rows;
    if(!hakios_p1562_requested() || __atomic_load_n(&p1562_fault_rows,__ATOMIC_RELAXED)>=16u)return;
    char name[64]={0};
    proc_selfname(name,(int)sizeof(name));
    if(strcmp(name,"PridePosterExtension") && strcmp(name,"PridePosterExte"))return;
    int pid=proc_selfpid();
    if(pid<=0 || __atomic_fetch_add(&p1562_fault_rows,1u,__ATOMIC_RELAXED)>=16u)return;
    printf("p1562-poster-fault: pid=%d pc=%llx far=%llx lr=%llx sp=%llx fp=%llx esr=%x code=%lld scope=user_abort_before_exception\n",
        pid,pc,far,lr,sp,fp,esr,code);
}
void hakios_p12714_enable(void){
    unsigned cool=0,active=0,profile=0,diag=0,repair=0,irq=0,rev7=0,base=0,next=0;
    bool old=PE_parse_boot_argn("c46",&cool,sizeof(cool));
    bool efficiency=PE_parse_boot_argn("c47",&active,sizeof(active));
    bool next_present=PE_parse_boot_argn("c48",&next,sizeof(next));
    unsigned managed=0;
    next_present=PE_parse_boot_argn("c49",&managed,sizeof(managed)) || next_present;
    unsigned integrated=0;
    next_present=PE_parse_boot_argn("c50",&integrated,sizeof(integrated)) || next_present;
    unsigned source=0;next_present=PE_parse_boot_argn("c51",&source,sizeof(source)) || next_present;
    unsigned complete=0;next_present=PE_parse_boot_argn("c52",&complete,sizeof(complete)) || next_present;
    unsigned producer=0;next_present=PE_parse_boot_argn("c53",&producer,sizeof(producer)) || next_present;
    unsigned demand=0;next_present=PE_parse_boot_argn("c54",&demand,sizeof(demand)) || next_present;
    unsigned efficient=0;next_present=PE_parse_boot_argn("c55",&efficient,sizeof(efficient)) || next_present;
    unsigned life=0;next_present=PE_parse_boot_argn("c56",&life,sizeof(life)) || next_present;
    unsigned verified=0;next_present=PE_parse_boot_argn("c57",&verified,sizeof(verified)) || next_present;
    unsigned efficient58=0;next_present=PE_parse_boot_argn("c58",&efficient58,sizeof(efficient58)) || next_present;
    unsigned efficient59=0;next_present=PE_parse_boot_argn("c59",&efficient59,sizeof(efficient59)) || next_present;
    unsigned efficient60=0;next_present=PE_parse_boot_argn("c60",&efficient60,sizeof(efficient60)) || next_present;
    unsigned efficient61=0;next_present=PE_parse_boot_argn("c61",&efficient61,sizeof(efficient61)) || next_present;
    unsigned efficient62=0;next_present=PE_parse_boot_argn("c62",&efficient62,sizeof(efficient62)) || next_present;
    unsigned efficient63=0;next_present=PE_parse_boot_argn("c63",&efficient63,sizeof(efficient63)) || next_present;
    unsigned efficient64=0;next_present=PE_parse_boot_argn("c64",&efficient64,sizeof(efficient64)) || next_present;
    unsigned efficient65=0;next_present=PE_parse_boot_argn("c65",&efficient65,sizeof(efficient65)) || next_present;
    unsigned efficient66=0;next_present=PE_parse_boot_argn("c66",&efficient66,sizeof(efficient66)) || next_present;
    unsigned efficient67=0;next_present=PE_parse_boot_argn("c67",&efficient67,sizeof(efficient67)) || next_present;
    unsigned efficient68=0;next_present=PE_parse_boot_argn("c68",&efficient68,sizeof(efficient68)) || next_present;
    bool next_ok=next_present && hakios_p1548_requested();
    if(((!next_present && (old!=efficiency) && ((old && cool==1) || (efficiency && active==1))) || next_ok) &&
       PE_parse_boot_argn("p1279",&profile,sizeof(profile)) && profile==1 &&
       PE_parse_boot_argn("p1278",&repair,sizeof(repair)) && repair==2 &&
       PE_parse_boot_argn("p1277",&rev7,sizeof(rev7)) && rev7==1 &&
       PE_parse_boot_argn("p122",&base,sizeof(base)) && base==1 &&
       !(PE_parse_boot_argn("i37",&irq,sizeof(irq)) && irq!=0) &&
       !(PE_parse_boot_argn("w43",&diag,sizeof(diag)) && diag!=0)){
        __atomic_store_n(&p1522_gl_stride,16,__ATOMIC_RELEASE);
        __atomic_store_n(&p1546_enabled,1,__ATOMIC_RELEASE);
        if(efficiency || next_ok)__atomic_store_n(&p1547_enabled,1,__ATOMIC_RELEASE);
        if(hakios_p1550_requested())__atomic_store_n(&p1550_enabled,1,__ATOMIC_RELEASE);
        if(hakios_p1552_requested())__atomic_store_n(&p1552_enabled,1,__ATOMIC_RELEASE);
        if(hakios_p1563_requested())__atomic_store_n(&p1563_window_enabled,1,__ATOMIC_RELEASE);
        if(hakios_p1565_requested())__atomic_store_n(&p1565_window_enabled,1,__ATOMIC_RELEASE);
        if(hakios_p1568_requested())__atomic_store_n(&p1570_window_enabled,1,__ATOMIC_RELEASE);
    }
    __atomic_store_n(&p14_enabled,1,__ATOMIC_RELEASE);
}
unsigned hakios_p12714_enabled(void){return __atomic_load_n(&p14_enabled,__ATOMIC_ACQUIRE);}
unsigned hakios_p12714_stop_claim(void){return __atomic_exchange_n(&p14_stop,1,__ATOMIC_ACQ_REL)==0;}
unsigned hakios_p1271463_thermal_stopped(void){return __atomic_load_n(&p14_stop,__ATOMIC_ACQUIRE) || __atomic_load_n(&p14_stop_reason,__ATOMIC_ACQUIRE);}
void hakios_p12714_denied_set(void){__atomic_fetch_add(&p14_refused,1,__ATOMIC_RELAXED);}
void hakios_p12714_measure(unsigned mhz){__atomic_store_n(&p14_physical_mhz,mhz,__ATOMIC_RELAXED);}
/* One MAX77705 writer. Packed sequence+temperature; invalid ADC must
 * never be mistaken for the driver's 25C display fallback. */
void hakios_p12714_battery_sample(int hundredths,unsigned valid){
    uint64_t prev=__atomic_load_n(&p14_batt_word,__ATOMIC_RELAXED);
    uint64_t seq=(uint32_t)(prev>>32)+1u;
    __atomic_add_fetch(&p152_batt_pub,1,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p14_batt_at,mach_absolute_time(),__ATOMIC_SEQ_CST);
    __atomic_store_n(&p14_batt_word,(seq<<32)|(uint32_t)(valid?hundredths:-27300),__ATOMIC_SEQ_CST);
    __atomic_add_fetch(&p152_batt_pub,1,__ATOMIC_SEQ_CST);
}
void hakios_p12714_ceiling(unsigned requested,unsigned attainable,unsigned measured){
    __atomic_store_n(&p14_requested,requested,__ATOMIC_RELAXED);
    __atomic_store_n(&p14_effective,attainable,__ATOMIC_RELAXED);
    __atomic_store_n(&p14_measured,measured,__ATOMIC_RELAXED);
    __atomic_store_n(&p14_unsatisfied,requested<attainable,__ATOMIC_RELEASE);
}
unsigned hakios_p12714_frame_budget(void){
    if(!hakios_p12714_enabled())return 0;
    uint64_t at=__atomic_load_n(&p14_at,__ATOMIC_ACQUIRE),now=mach_absolute_time(),ns=0;
    if(at && now>=at)absolutetime_to_nanoseconds(now-at,&ns);
    if(!at || now<at || ns>3000000000ull)return 20;
    return (unsigned)(p152_read()&255u);
}
unsigned hakios_p1546_notify_budget(void){
    return p1546_notify_budget(hakios_p12714_frame_budget(),hakios_p1546_enabled());
}
static int p1546_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=(int)hakios_p1546_enabled();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1546_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1546_profile,"I","Thermal First profile active");
static int p1546_fps(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=(int)hakios_p1546_notify_budget();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1546_fps,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1546_fps,"I","Notification cap separate from thermal budget");
static int p1546_policy_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[256];unsigned en=hakios_p1546_enabled(),ready=hakios_p1546_ready();
    snprintf(out,sizeof(out),"version=1 enabled=%u ready=%u thermal_fps=%u notify_fps=%u little_limit=%u big_limit=%u scope=lower_only_policy_not_physical_rate",
        en,ready,hakios_p12714_frame_budget(),hakios_p1546_notify_budget(),en&&ready?1248000:0,en&&ready?1261000:0);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1546_policy_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1546_policy_stats,"A","Thermal First boot policy");
unsigned hakios_p12714_sample(int big,int lit,int gpu,int hottest){
    if(!hakios_p12714_enabled())return 0;
    uint64_t now=mach_absolute_time(),ns=0;absolutetime_to_nanoseconds(now,&ns);
    unsigned pub=__atomic_load_n(&p152_batt_pub,__ATOMIC_SEQ_CST);
    uint64_t sample=__atomic_load_n(&p14_batt_word,__ATOMIC_SEQ_CST),at=__atomic_load_n(&p14_batt_at,__ATOMIC_SEQ_CST),age=0;
    if((pub&1u) || pub!=__atomic_load_n(&p152_batt_pub,__ATOMIC_SEQ_CST))at=0;
    if(at && now>=at)absolutetime_to_nanoseconds(now-at,&age);
    int battery=(!at || now<at || age>15000000000ull)?-27300:(int32_t)sample;
    unsigned before=p14_heat.fps;
    unsigned fps=p152_step(&p152_heat,&p14_heat,big,lit,gpu,hottest,battery,(unsigned)(sample>>32),
        __atomic_load_n(&p14_unsatisfied,__ATOMIC_ACQUIRE),ns/1000000);
    for(unsigned i=0;i<3;i++)__atomic_store_n(&p152_slopes[i],p152_heat.slope[i],__ATOMIC_RELAXED);
    __atomic_store_n(&p152_rise_mask,p152_heat.rise_mask,__ATOMIC_RELAXED);
    uint64_t w=((ns/1000000)<<16)|((uint64_t)p152_heat.valid<<15)|
        ((uint64_t)p152_heat.gpu<<12)|((uint64_t)p152_heat.state<<8)|fps;
    __atomic_store_n(&p152_word,w,__ATOMIC_RELEASE);
    unsigned early70=p1571_early_cap(0,1,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ns/1000000);
    if(early70!=p1570_window_prev){p1570_window_prev=early70;printf("p1571-early-cap: uptime_ms=%llu cap_khz=%u scope=lower_only_big_cold_start\n",(unsigned long long)(ns/1000000),early70);}
    unsigned late77=p1577_reactivation_cap(0,1,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ns/1000000);
    if(late77!=p1577_window_prev){p1577_window_prev=late77;printf("p1577-cap: uptime_ms=%llu big_khz=%u scope=lower_only_reactivation_window\n",(unsigned long long)(ns/1000000),late77);}
    unsigned window=p1563_big_window(0,1,__atomic_load_n(&p1563_window_enabled,__ATOMIC_ACQUIRE),ns/1000000);
    if(window!=p1563_window_prev){p1563_window_prev=window;printf("p1563-big-window: uptime_ms=%llu cap_khz=%u scope=lower_only_global_big_experiment\n",(unsigned long long)(ns/1000000),window);}
    __atomic_fetch_add(&p152_samples,1,__ATOMIC_RELAXED);
    p1521_trace_heat(ns/1000000,big,lit,gpu,p152_heat.valid,p152_heat.state);
    if(before!=fps){
        __atomic_fetch_add(&p14_transitions,1,__ATOMIC_RELAXED);
        printf("p12714-thermal: fps=%u previous=%u big=%d little=%d gpu=%d hottest=%d battery_hundredths=%d unsatisfied=%u\n",
            fps,before,big,lit,gpu,hottest,battery,__atomic_load_n(&p14_unsatisfied,__ATOMIC_ACQUIRE));
    }
    __atomic_store_n(&p141_slope,p14_heat.slope_mc_s,__ATOMIC_RELAXED);
    __atomic_store_n(&p141_hottest,hottest,__ATOMIC_RELAXED);
    __atomic_store_n(&p141_battery,battery,__ATOMIC_RELAXED);
    __atomic_store_n(&p14_stop_reason,p14_heat.stop_reason,__ATOMIC_RELEASE);
    __atomic_store_n(&p14_soc_strikes,p14_heat.soc_strikes,__ATOMIC_RELAXED);
    __atomic_store_n(&p14_batt_strikes,p14_heat.batt_strikes,__ATOMIC_RELAXED);
    __atomic_store_n(&p14_fps,fps,__ATOMIC_RELEASE);
    __atomic_store_n(&p14_at,now,__ATOMIC_RELEASE);
    return p14_heat.stop_reason;
}
unsigned hakios_p1552_gl_stride(void){return __atomic_load_n(&p1522_gl_stride,__ATOMIC_ACQUIRE);}
static int p1522_gl_timing_stride(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p1522_gl_stride,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=1 && v!=16 && v!=256)return EINVAL;
    __atomic_store_n(&p1522_gl_stride,(unsigned)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1522_gl_timing_stride,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1522_gl_timing_stride,"I","EAGL diagnostic-only hash timing sample stride");
/* Each CPU is a bounded table, not a full scheduler trace. Snapshot only
 * stable rows; report unrepresented ticks and partial capture separately. */
static int p1523_cpu_wake_sysctl(__unused struct sysctl_oid *o,__unused void *a,int cpu,struct sysctl_req *req){
    if(cpu<0 || cpu>=144)return EINVAL;
    bool bin_view=cpu>=48,boot=cpu>=24;unsigned bin=0;
    if(bin_view){bin=(unsigned)(cpu-48)/16;cpu=(cpu-48)%16+8;}
    else if(boot)cpu-=24;
    bool name_view=cpu>=16,task_view=cpu>=8;cpu&=7;
    struct p1523_cpu_bank *b=bin_view?&hakios_p1533_boot_banks[bin][cpu]:boot?&hakios_p1532_boot_banks[cpu]:&hakios_p1523_cpu_banks[cpu];
    unsigned gen=bin_view?bin+1:boot?1u:__atomic_load_n(&p1521_wake_gen,__ATOMIC_ACQUIRE);
    struct p1523_cpu_row top[4]={{0}},tasks[6]={{0}};
    uint64_t total=0,dropped=0,retained=0;
    unsigned seq=__atomic_load_n(&b->seq,__ATOMIC_SEQ_CST);
    bool valid=gen && !(seq&1u) && __atomic_load_n(&b->gen,__ATOMIC_RELAXED)==gen;
    if(valid){
        total=__atomic_load_n(&b->total,__ATOMIC_RELAXED);
        dropped=__atomic_load_n(&b->dropped,__ATOMIC_RELAXED);
        for(unsigned i=0;i<P1523_CPU_SLOTS;i++){
            struct p1523_cpu_row *r=&b->rows[i],v;
            v.tid=__atomic_load_n(&r->tid,__ATOMIC_RELAXED);
            v.task=__atomic_load_n(&r->task,__ATOMIC_RELAXED);
            v.pid=__atomic_load_n(&r->pid,__ATOMIC_RELAXED);
            v.ticks=__atomic_load_n(&r->ticks,__ATOMIC_RELAXED);
            if(!v.tid || !v.ticks)continue;
            /* Aggregate task identities on readout, not in scheduler hook.
             * Top rows are from retained intervals only. No name lookup here. */
            bool first=task_view;
            for(unsigned j=0;first && j<i;j++)if(__atomic_load_n(&b->rows[j].tid,__ATOMIC_RELAXED) &&
                __atomic_load_n(&b->rows[j].task,__ATOMIC_RELAXED)==v.task){first=false;break;}
            if(first){
                struct p1523_cpu_row t=v;
                for(unsigned j=i+1;j<P1523_CPU_SLOTS;j++)if(__atomic_load_n(&b->rows[j].tid,__ATOMIC_RELAXED) &&
                    __atomic_load_n(&b->rows[j].task,__ATOMIC_RELAXED)==v.task)
                    t.ticks+=__atomic_load_n(&b->rows[j].ticks,__ATOMIC_RELAXED);
                for(unsigned j=0;j<6;j++)if(t.ticks>tasks[j].ticks){
                    struct p1523_cpu_row swap=tasks[j];tasks[j]=t;t=swap;
                }
            }
            for(unsigned j=0;j<4;j++)if(v.ticks>top[j].ticks){
                struct p1523_cpu_row swap=top[j];top[j]=v;v=swap;
            }
        }
        valid=seq==__atomic_load_n(&b->seq,__ATOMIC_SEQ_CST) &&
              (boot || gen==__atomic_load_n(&p1521_wake_gen,__ATOMIC_ACQUIRE));
    }
    char out[512];
    if(!valid){snprintf(out,sizeof(out),"version=1 cpu=%d gen=%u valid=0 rows=-",cpu,gen);return SYSCTL_OUT(req,out,strlen(out)+1);}
    if(name_view){
        /* Name lookup is never in the recount/scheduler hot path. Only
         * the identical still-live task is named; unknown stays unknown. */
        size_t at=(size_t)snprintf(out,sizeof(out),"version=1 cpu=%d gen=%u valid=1 scope=live_identity_match rows=",cpu,gen);
        for(unsigned i=0;i<6 && tasks[i].ticks;i++){
            char name[25]="?";unsigned pid=tasks[i].pid;
            proc_t p=pid?proc_find((int)pid):NULL;
            if(p){
                task_t t=proc_task(p);
                if(t && hakios_p125_task_id(t)==tasks[i].task){
                    const char *s=proc_best_name(p);unsigned n=0;
                    if(s)for(;n+1<sizeof(name) && s[n];n++){
                        unsigned char c=(unsigned char)s[n];
                        name[n]=(c>32 && c<127 && c!=':' && c!=',' && c!='=')?(char)c:'_';
                    }
                    if(!n || proc_task(p)!=t || hakios_p125_task_id(t)!=tasks[i].task){name[0]='?';n=1;}
                    name[n]=0;
                }
                proc_rele(p);
            }
            if(at>=sizeof(out))return EOVERFLOW;
            at+=(size_t)snprintf(out+at,sizeof(out)-at,"%s%u:%llu:%s",i?",":"",pid,(unsigned long long)tasks[i].task,name);
        }
        if(!tasks[0].ticks)at+=(size_t)snprintf(out+at,sizeof(out)-at,"-");
        if(at>=sizeof(out))return EOVERFLOW;
        if(seq!=__atomic_load_n(&b->seq,__ATOMIC_SEQ_CST) || (!boot && gen!=__atomic_load_n(&p1521_wake_gen,__ATOMIC_ACQUIRE)))return EBUSY; /* unstable readout: explicit later retry */
        return SYSCTL_OUT(req,out,strlen(out)+1);
    }
    if(task_view){for(unsigned i=0;i<6;i++)retained+=tasks[i].ticks;}
    else for(unsigned i=0;i<4;i++)retained+=top[i].ticks;
    if(dropped>total || retained>total-dropped)return EBUSY; /* unstable readout: explicit later retry */
    uint64_t until=bin_view?(bin+1)*__atomic_load_n(&hakios_p1533_boot_span,__ATOMIC_ACQUIRE):boot?__atomic_load_n(&hakios_p1532_boot_until,__ATOMIC_ACQUIRE):__atomic_load_n(&hakios_p1523_cpu_until,__ATOMIC_ACQUIRE);
    size_t at=(size_t)snprintf(out,sizeof(out),"version=1 cpu=%d gen=%u valid=1 deadline_reached=%u total_ticks=%llu dropped_ticks=%llu omitted_ticks=%llu rows=",
        cpu,gen,(unsigned)(until && mach_absolute_time()>=until),(unsigned long long)total,(unsigned long long)dropped,(unsigned long long)(total-dropped-retained));
    if(task_view){
        for(unsigned i=0;i<6 && tasks[i].ticks;i++){
            if(at>=sizeof(out))return EOVERFLOW;
            at+=(size_t)snprintf(out+at,sizeof(out)-at,"%s%u:%llu:%llu",i?",":"",
                tasks[i].pid,(unsigned long long)tasks[i].task,(unsigned long long)tasks[i].ticks);
        }
        if(!tasks[0].ticks)at+=(size_t)snprintf(out+at,sizeof(out)-at,"-");
    }else{
        for(unsigned i=0;i<4 && top[i].tid;i++){
            if(at>=sizeof(out))return EOVERFLOW;
            at+=(size_t)snprintf(out+at,sizeof(out)-at,"%s%u:%llu:%llu:%llu",i?",":"",
                top[i].pid,(unsigned long long)top[i].tid,(unsigned long long)top[i].task,(unsigned long long)top[i].ticks);
        }
        if(!top[0].tid)at+=(size_t)snprintf(out+at,sizeof(out)-at,"-");
    }
    if(at>=sizeof(out))return EOVERFLOW;
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P23_CPU_NODE(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1523_cpu_wake##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,n,p1523_cpu_wake_sysctl,"A","Completed wake CPU top four pid:tid:task:ticks")
P23_CPU_NODE(0);P23_CPU_NODE(1);P23_CPU_NODE(2);P23_CPU_NODE(3);
P23_CPU_NODE(4);P23_CPU_NODE(5);P23_CPU_NODE(6);P23_CPU_NODE(7);
#undef P23_CPU_NODE
#define P25_TASK_NODE(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1525_cpu_task##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,(n)+8,p1523_cpu_wake_sysctl,"A","Completed wake CPU top six pid:task:ticks (retained rows)")
P25_TASK_NODE(0);P25_TASK_NODE(1);P25_TASK_NODE(2);P25_TASK_NODE(3);
P25_TASK_NODE(4);P25_TASK_NODE(5);P25_TASK_NODE(6);P25_TASK_NODE(7);
#undef P25_TASK_NODE
#define P29_WAKE_NAME(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1529_wake_name##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,(n)+16,p1523_cpu_wake_sysctl,"A","Wake top task names, live identity match only")
P29_WAKE_NAME(0);P29_WAKE_NAME(1);P29_WAKE_NAME(2);P29_WAKE_NAME(3);
P29_WAKE_NAME(4);P29_WAKE_NAME(5);P29_WAKE_NAME(6);P29_WAKE_NAME(7);
#undef P29_WAKE_NAME
#define P32_BOOT(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1532_boot_task##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,(n)+32,p1523_cpu_wake_sysctl,"A","Boot 90s retained completed task runtime"); SYSCTL_PROC(_kern_hakios,OID_AUTO,p1532_boot_name##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,(n)+40,p1523_cpu_wake_sysctl,"A","Boot task live identity only")
P32_BOOT(0);P32_BOOT(1);P32_BOOT(2);P32_BOOT(3);P32_BOOT(4);P32_BOOT(5);P32_BOOT(6);P32_BOOT(7);
#undef P32_BOOT
/* Fixed, named nodes avoid a write selector and preserve independent banks. */
#define P33_BOOT(b,c) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1533_boot_task##b##_##c,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,48+(b)*16+(c),p1523_cpu_wake_sysctl,"A","Absolute boot bin retained task lower bounds"); SYSCTL_PROC(_kern_hakios,OID_AUTO,p1533_boot_name##b##_##c,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,56+(b)*16+(c),p1523_cpu_wake_sysctl,"A","Live identity for same boot bin")
#define P33_BIN(b) P33_BOOT(b,0);P33_BOOT(b,1);P33_BOOT(b,2);P33_BOOT(b,3);P33_BOOT(b,4);P33_BOOT(b,5);P33_BOOT(b,6);P33_BOOT(b,7);
P33_BIN(0) P33_BIN(1) P33_BIN(2) P33_BIN(3) P33_BIN(4) P33_BIN(5)
#undef P33_BIN
#undef P33_BOOT
static int p1533_boot_info(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    uint64_t lost=0;for(unsigned i=0;i<8;i++)lost+=__atomic_load_n(&hakios_p1533_boot_conflict_ticks[i],__ATOMIC_RELAXED);
    char out[320];snprintf(out,sizeof(out),"version=1 disabled=%u active=%u start=%llu until=%llu span=%llu bins=6 conflict_ticks=%llu scope=absolute_boot_completed_task_lower_bound_evicted_ticks",
        p1533_boot_disabled,__atomic_load_n(&hakios_p1532_boot_active,__ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&hakios_p1532_boot_start,__ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&hakios_p1532_boot_until,__ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&hakios_p1533_boot_span,__ATOMIC_ACQUIRE),(unsigned long long)lost);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1533_boot_info,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1533_boot_info,"A","Trace coverage and explicit off control");
static int p1533_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1533;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1533_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1533_revision,"I","Rev15.2.13 guarded awake floor and boot bins");
static int p1534_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1534;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1534_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1534_revision,"I","Rev15.2.14 focused floor and APFS qualification");
static int p1535_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1535;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1535_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1535_revision,"I","Rev15.2.15 GNSS idle cache and read-only low-rate overlap evidence");
static int p1536_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1536;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1536_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1536_revision,"I","Rev15.2.16 fixed scratch write and guarded longer floor");
static int p1537_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1537;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1537_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1537_revision,"I","Rev15.2.17 independent bounded idle candidates");
static int p15371_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=15371;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p15371_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p15371_revision,"I","Rev15.2.17.1 scoped workload and independent roots");
static int p1538_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1538;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1538_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1538_revision,"I","Rev15.2.18 bounded unattended idle candidates");
static int p1539_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1539;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1539_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1539_revision,"I","Rev15.2.19 extended guarded awake GPU lease");
static int p1540_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1540;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1540_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1540_revision,"I","Rev15.2.20 isolated DISP hold phase evidence");
static int p1541_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1541;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1541_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1541_revision,"I","Rev15.2.21 guarded autonomous awake floor and stock DISP isolation");
static int p1542_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1542;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1542_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1542_revision,"I","Rev15.2.22 bounded runtime GPU and floor retry with stock-only DISP");
static int p1547_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=(int)hakios_p1547_enabled();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1547_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1547_profile,"I","Active efficiency profile");
static int p1555_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=1555;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1555_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1555_revision,"I","Rev15.2.35 source efficiency");
static int p1555_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=hakios_p1552_enabled() && hakios_p1555_requested();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1555_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1555_profile,"I","Source efficiency profile");
static int p1556_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1556;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1556_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1556_revision,"I","Rev15.2.36 charging lifecycle");
static int p1556_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1556_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1556_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1556_profile,"I","Charging lifecycle profile");
static int p1557_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1557;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1557_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1557_revision,"I","Rev15.2.37 CCIC evidence");
static int p1557_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1557_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1557_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1557_profile,"I","CCIC evidence profile");
static int p1558_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1558;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1558_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1558_revision,"I","Rev15.2.38 GNSS and CC audit");
static int p1558_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1558_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1558_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1558_profile,"I","GNSS and CC audit profile");
static int p1559_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1559;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1559_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1559_revision,"I","Rev15.2.39 GNSS preflight");
static int p1559_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1559_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1559_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1559_profile,"I","GNSS preflight profile");
static int p1560_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1560;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1560_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1560_revision,"I","Rev15.2.40 poster and GNSS");
static int p1560_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1560_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1560_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1560_profile,"I","Poster and GNSS profile");
static int p1561_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1561;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1561_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1561_revision,"I","Rev15.2.41 CC transaction");
static int p1561_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1561_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1561_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1561_profile,"I","CC transaction profile");
static int p1562_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1562;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1562_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1562_revision,"I","Rev15.2.42 poster cache");
static int p1562_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1562_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1562_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1562_profile,"I","Poster cache profile");
static int p1563_window(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t ms=p152_ms();unsigned enabled=__atomic_load_n(&p1563_window_enabled,__ATOMIC_ACQUIRE);
    char out[192];snprintf(out,sizeof(out),"version=1 enabled=%u uptime_ms=%llu cap_khz=%u effective_thermal_cap=%u scope=lower_only_global_big_experiment",enabled,(unsigned long long)ms,p1563_big_window(0,1,enabled,ms),hakios_p152_cpu_cap(1));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1563_window,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1563_window,"A","Boot bounded BIG cap experiment");
static int p1563_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1563;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1563_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1563_revision,"I","Rev15.2.43 poster window");
static int p1563_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1563_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1563_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1563_profile,"I","Poster window profile");
static int p1564_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1564;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1564_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1564_revision,"I","Rev15.2.44 upload init");
static int p1564_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1564_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1564_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1564_profile,"I","Upload init profile");
static int p1565_window(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t ms=p152_ms();unsigned en=__atomic_load_n(&p1565_window_enabled,__ATOMIC_ACQUIRE);
    char out[192];snprintf(out,sizeof(out),"version=1 enabled=%u uptime_ms=%llu big_cap=%u little_cap=%u big_effective=%u little_effective=%u scope=lower_only_dual_window",en,(unsigned long long)ms,p1577_reactivation_cap(p1572_late_cap(p1565_dual_window(0,1,en,ms),1,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ms),1,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ms),p1572_late_cap(p1565_dual_window(0,0,en,ms),0,__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE),ms),hakios_p152_cpu_cap(1),hakios_p152_cpu_cap(0));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1565_window,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1565_window,"A","Bounded dual CPU cap");
static int p1565_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1565;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1565_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1565_revision,"I","Rev15.2.45 poster mirror");
static int p1565_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1565_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1565_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1565_profile,"I","Poster mirror profile");
static int p1568_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1568;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1568_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1568_revision,"I","Rev15.2.48 charger protect");
static int p1568_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1568_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1568_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1568_profile,"I","Charger protect profile");
static int p1569_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1569;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1569_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1569_revision,"I","P1569 paired cold-open containment");
static int p1570_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1570;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1570_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1570_revision,"I","P1570 paired buck containment and early heat");
static int p1571_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1571;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1571_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1571_revision,"I","P1571 paired adaptive cold-open and backend evidence");
static int p1577_cap(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t ms=p152_ms();unsigned en=__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE);
    char out[256];snprintf(out,sizeof(out),"version=1 enabled=%u uptime_ms=%llu active=%u big_cap=%u big_effective=%u little_effective=%u scope=lower_only_existing_opp",en,(unsigned long long)ms,(unsigned)(p1577_reactivation_cap(0,1,en,ms)!=0),p1577_reactivation_cap(0,1,en,ms),hakios_p152_cpu_cap(1),hakios_p152_cpu_cap(0));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1577_cap,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1577_cap,"A","P1577 bounded BIG ceiling");
static int p1585_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1585;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1585_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1585_revision,"I","P1585 boot XPC CPU evidence and cache timing");
static int p1586_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1586;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1586_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1586_revision,"I","P1586 IRQ wait and job audit");
static int p1587_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1587;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1587_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1587_revision,"I","P1587 poster containment");
static int p1588_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1588;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1588_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1588_revision,"I","P1588 direct CPU profiler");
static int p1589_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1589;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1589_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1589_revision,"I","P1589 attribution");
static int p1590_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1590;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1590_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1590_revision,"I","P1590 locationd work");
static int p1591_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1591;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1591_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1591_revision,"I","P1591 MAX77705 VSAFE0V fix and safe 900mA input lease");
static int p1592_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1592;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1592_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1592_revision,"I","P1592 idle thermal floor, BIG soft-park and charger hysteresis");
static int p1593_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1593;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1593_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1593_revision,"I","P1593 idle hardware power gate and daemon storm clamp");
static int p1594_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1594;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1594_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1594_revision,"I","P1594 static-screen ACPM bus DVFS, MFC PD gate and storm containment");
static int p1595_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1595;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1595_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1595_revision,"I","P1595 non-interactive storm lock, MFC idle gate fix and conservative static-screen MIF DVFS");
static int p1596_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1596;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1596_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1596_revision,"I","P1596 static-screen MIF 676 MHz DVFS, high residency, 598 MHz storm cap and MFC idle QCH gate");
static int p1587_cap(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    unsigned en=__atomic_load_n(&p1570_window_enabled,__ATOMIC_ACQUIRE);
    uint64_t ms=p152_ms();
    unsigned cap=p1587_poster_cap(0,1,en,ms);
    char out[256];snprintf(out,sizeof(out),"version=1 enabled=%u uptime_ms=%llu active=%u big_cap=%u big_effective=%u little_effective=%u scope=lower_only_poster_trial_not_physical_rate",en,(unsigned long long)ms,(unsigned)(cap!=0),cap,hakios_p152_cpu_cap(1),hakios_p152_cpu_cap(0));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1587_cap,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1587_cap,"A","P1587 bounded BIG ceiling");
static int p1584_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1584;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1584_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1584_revision,"I","P1584 named entry and medium reclaim");
static int p1583_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1583;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1583_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1583_revision,"I","P1583 descriptor and deferred reclaim");
static int p1582_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1582;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1582_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1582_revision,"I","P1582 backing allocation and job lock holder evidence");
static int p1581_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1581;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1581_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1581_revision,"I","P1581 scoped meta priming cache and unmap evidence");
static int p1580_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1580;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1580_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1580_revision,"I","P1580 primary recording and meta evidence");
static int p1579_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1579;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1579_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1579_revision,"I","P1579 prime cache and bounded full hash candidate");
static int p1578_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1578;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1578_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1578_revision,"I","P1578 queue room deferral and nested runtime evidence");
static int p1577_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1577;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1577_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1577_revision,"I","P1577 reactivation containment");
static int p1576_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1576;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1576_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1576_revision,"I","P1576 earlier extension admission and map spans");
static int p1575_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1575;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1575_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1575_revision,"I","P1575 immutable BO profile cache");
static int p1574_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1574;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1574_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1574_revision,"I","P1574 verified capabilities and private unmap spans");
static int p1573_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1573;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1573_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1573_revision,"I","P1573 verified VideoToolbox lazy alignment");
static int p1572_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1572;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1572_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1572_revision,"I","P1572 private BO batching and late cap alignment");
static int p1567_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1567;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1567_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1567_revision,"I","Rev15.2.47 accounting rebase");
static int p1567_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1567_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1567_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1567_profile,"I","Accounting rebase profile");
static int p1566_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=1566;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1566_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1566_revision,"I","Rev15.2.46 background QoS");
static int p1566_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){if(req->newptr)return EPERM;int v=hakios_p1552_enabled() && hakios_p1566_requested();return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1566_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1566_profile,"I","Background QoS profile");
static int p1554_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=1554;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1554_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1554_revision,"I","Rev15.2.34 demand efficiency");
static int p1554_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=hakios_p1552_enabled() && hakios_p1554_requested();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1554_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1554_profile,"I","Demand efficiency profile");
static int p1553_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=1553;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1553_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1553_revision,"I","Rev15.2.33 producer and input");
static int p1553_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=hakios_p1552_enabled() && hakios_p1553_requested();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1553_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1553_profile,"I","Producer and input profile");
static int p1552_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=1552;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1552_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1552_revision,"I","Rev15.2.32 integrated source and efficiency");
static int p1552_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=hakios_p1552_enabled();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1552_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1552_profile,"I","Integrated source and efficiency boot profile");
static int p1551_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=1551;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1551_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1551_revision,"I","Rev15.2.31 source input lease");
static int p1550_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=1550;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1550_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1550_revision,"I","Rev15.2.30 integrated efficiency");
static int p1550_profile(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=hakios_p1550_enabled();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1550_profile,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1550_profile,"I","Integrated efficiency profile");
static int p1549_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    int v=1549;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1549_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1549_revision,"I","Rev15.2.29 bounded charger management");
static int p1548_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;int v=1548;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1548_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1548_revision,"I","Rev15.2.28 Charger Lifecycle");
static int p1547_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1547;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1547_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1547_revision,"I","Rev15.2.27 Active Efficiency");
static int p1546_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1546;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1546_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1546_revision,"I","Rev15.2.26 Thermal First");
static int p1545_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1545;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1545_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1545_revision,"I","Rev15.2.25 producer lifecycle and idle observation");
static int p1544_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1544;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1544_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1544_revision,"I","Rev15.2.24 retained wake and exact freshness");
static int p1543_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1543;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1543_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1543_revision,"I","Rev15.2.23 independent wake graphics and stock isolation");
static uint64_t p15371_poster_until;
static int p15371_poster_ctl SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    uint64_t now=mach_absolute_time(),until=__atomic_load_n(&p15371_poster_until,__ATOMIC_ACQUIRE);
    int v=until>now?1:0;
    int e=sysctl_handle_int(oidp,&v,0,req);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=120 && v!=300)return EINVAL;
    if(!v){__atomic_store_n(&p15371_poster_until,0,__ATOMIC_RELEASE);return 0;}
    if(!hakios_p12714_enabled())return ENOTSUP;
    if(until>now)return EBUSY;
    uint64_t span=0;nanoseconds_to_absolutetime((uint64_t)v*NSEC_PER_SEC,&span);
    if(!__atomic_compare_exchange_n(&p15371_poster_until,&until,now+span,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p15371_poster,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p15371_poster_ctl,"I","Scoped poster render-pipeline reuse lease, 120/300s; zero cancels");
static int p1532_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1532;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1532_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1532_revision,"I","Rev15.2.12 scan history and boot witnesses");
static int p1527_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1527;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1527_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1527_revision,"I","Rev15.2.7 fresh lease identity and bounded native-write recovery");
static int p1531_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1531;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1531_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1531_revision,"I","Rev15.2.11 cool awake workloads");
static int p1530_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1530;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1530_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1530_revision,"I","Rev15.2.10 bounded flush hints");
static int p1529_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1529;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1529_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1529_revision,"I","Rev15.2.9 coordinated idle qualification");
static int p1528_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1528;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1528_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1528_revision,"I","Rev15.2.8 bounded performance and wake evidence");
static int p1526_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1526;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1526_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1526_revision,"I","Rev15.2.6 retained control endpoints and bounded cooldown retry");
static int p1525_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1525;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1525_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1525_revision,"I","Rev15.2.5 bounded cooldown and workload qualification");
static int p1524_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1524;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1524_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1524_revision,"I","Rev15.2.4 independent unattended candidate");
static int p1523_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1523;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1523_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1523_revision,"I","Rev15.2.3 integrated candidate identity");
static int p1522_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1522;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1522_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1522_revision,"I","Rev15.2.2 isolated holds and qualification identity");
static int p1521_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=1521;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1521_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1521_revision,"I","Rev15.2.1 diagnostic and deferred pilot identity");
static int p1521_boot_heat(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[512];size_t off=0;
    off+=(size_t)snprintf(out+off,sizeof(out)-off,"version=1 window_ms=30000 scope=absolute_boot_time rows=");
    for(unsigned i=0;i<6;i++){
        off+=(size_t)snprintf(out+off,sizeof(out)-off,"%s%u:%u:%u:%u:%u",i?",":"",
            __atomic_load_n(&p1521_boot[i].n,__ATOMIC_ACQUIRE),__atomic_load_n(&p1521_boot[i].valid,__ATOMIC_RELAXED),
            __atomic_load_n(&p1521_boot[i].peak_big,__ATOMIC_RELAXED),__atomic_load_n(&p1521_boot[i].peak_lit,__ATOMIC_RELAXED),
            __atomic_load_n(&p1521_boot[i].peak_gpu,__ATOMIC_RELAXED));
    }
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1521_boot_heat,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1521_boot_heat,"A","First 180s temperature buckets n:valid:peakBIG:peakLITTLE:peakGPU");
static int p1521_wake_heat(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[600];size_t off=0;
    unsigned gen=__atomic_load_n(&p1521_wake_gen,__ATOMIC_ACQUIRE),n=__atomic_load_n(&p1521_wake_n,__ATOMIC_ACQUIRE);
    off+=(size_t)snprintf(out+off,sizeof(out)-off,"version=1 gen=%u at_ms=%llu n=%u scope=first_on_sample rows=",gen,
        (unsigned long long)__atomic_load_n(&p1521_wake_at,__ATOMIC_ACQUIRE),n);
    for(unsigned i=0;i<n && i<16;i++){
        uint64_t v=__atomic_load_n(&p1521_wake_rows[i],__ATOMIC_RELAXED);
        off+=(size_t)snprintf(out+off,sizeof(out)-off,"%s%u:%u:%u:%u:%u",i?",":"",(unsigned)(v>>32),
            (unsigned)((v>>24)&255),(unsigned)((v>>16)&255),(unsigned)((v>>8)&255),(unsigned)(v&255));
    }
    if(gen!=__atomic_load_n(&p1521_wake_gen,__ATOMIC_ACQUIRE))return EBUSY;
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1521_wake_heat,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1521_wake_heat,"A","Retained wake samples elapsed_ms:state:BIG:LITTLE:GPU whole C, 255 invalid");
static int p152_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=152;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p152_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p152_revision,"I","Rev15.2 coordinated thermal and platform qualification");
static int p152_thermal_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    uint64_t w=p152_read();
    unsigned state=(unsigned)((w>>8)&7u);
    char out[384];snprintf(out,sizeof(out),"version=1 samples=%llu sample_ms=%llu state=%u valid=%u fps=%u big_cap=%u little_cap=%u gpu_cap=%u slope_big=%d slope_little=%d slope_gpu=%d rise_mask=%u stop_reason=%u",
        (unsigned long long)__atomic_load_n(&p152_samples,__ATOMIC_RELAXED),(unsigned long long)(w>>16),state,(unsigned)((w>>15)&1u),(unsigned)(w&255u),
        p152_cpu_limit(state,1),p152_cpu_limit(state,0),(unsigned)((w>>12)&7u),
        __atomic_load_n(&p152_slopes[0],__ATOMIC_RELAXED),__atomic_load_n(&p152_slopes[1],__ATOMIC_RELAXED),__atomic_load_n(&p152_slopes[2],__ATOMIC_RELAXED),
        __atomic_load_n(&p152_rise_mask,__ATOMIC_RELAXED),__atomic_load_n(&p14_stop_reason,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p152_thermal_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p152_thermal_stats,"A","Coordinated cap publication; slope telemetry sampled separately");
static int p12714_thermal_stats (__unused struct sysctl_oid *oidp,__unused void *arg1,__unused int arg2,struct sysctl_req *req) {
    char out[384];
    snprintf(out,sizeof(out),"version=2 enabled=%u fps=%u requested=%u attainable=%u cached=%u measured_mhz=%u unsatisfied=%u transitions=%llu denied_set=%llu stop=%u stop_reason=%u soc_strikes=%u battery_strikes=%u",
        hakios_p12714_enabled(),hakios_p12714_frame_budget(),__atomic_load_n(&p14_requested,__ATOMIC_RELAXED),
        __atomic_load_n(&p14_effective,__ATOMIC_RELAXED),__atomic_load_n(&p14_measured,__ATOMIC_RELAXED),
        __atomic_load_n(&p14_physical_mhz,__ATOMIC_RELAXED),__atomic_load_n(&p14_unsatisfied,__ATOMIC_ACQUIRE),
        (unsigned long long)__atomic_load_n(&p14_transitions,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p14_refused,__ATOMIC_RELAXED),
        __atomic_load_n(&p14_stop,__ATOMIC_ACQUIRE),__atomic_load_n(&p14_stop_reason,__ATOMIC_ACQUIRE),
        __atomic_load_n(&p14_soc_strikes,__ATOMIC_RELAXED),__atomic_load_n(&p14_batt_strikes,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12714_thermal_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12714_thermal_stats,"A","Rev14 thermal budget and attainable ceiling");
static int p12714_fps (__unused struct sysctl_oid *oidp,__unused void *arg1,__unused int arg2,struct sysctl_req *req) {
    int v=(int)hakios_p12714_frame_budget();return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12714_fps,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12714_fps,"I","Rev14 producer FPS ceiling");

static uint64_t p14_vsync_sent,p14_vsync_dropped,p14_vsync_limited;
static uint64_t p152_vsync_off_sent,p152_vsync_off_dropped,p152_vsync_off_limited;
extern bool hakios_p148_guarded_off(void);
void hakios_p12714_vsync_witness(unsigned limited,unsigned delivered){
    if(!hakios_p12714_enabled())return;
    if(hakios_p148_guarded_off()){
        __atomic_fetch_add(delivered?&p152_vsync_off_sent:&p152_vsync_off_dropped,1,__ATOMIC_RELAXED);
        if(limited)__atomic_fetch_add(&p152_vsync_off_limited,1,__ATOMIC_RELAXED);
    }
    __atomic_fetch_add(delivered?&p14_vsync_sent:&p14_vsync_dropped,1,__ATOMIC_RELAXED);
    if(limited)__atomic_fetch_add(&p14_vsync_limited,1,__ATOMIC_RELAXED);
}
static int p152_vsync_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[190];snprintf(out,sizeof(out),"version=1 sent=%llu dropped=%llu limited=%llu scope=guarded_off_notifications pacing_changed=0",
        (unsigned long long)__atomic_load_n(&p152_vsync_off_sent,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&p152_vsync_off_dropped,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p152_vsync_off_limited,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p152_vsync_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p152_vsync_stats,"A","Residual software vsync notifications during guarded OFF");
static int p12714_pacing_stats (__unused struct sysctl_oid *oidp,__unused void *arg1,__unused int arg2,struct sysctl_req *req) {
    char out[220];
    snprintf(out,sizeof(out),"version=1 fps=%u notify_fps=%u sent=%llu dropped=%llu limited=%llu scope=notifications_only",
        hakios_p12714_frame_budget(),hakios_p1546_notify_budget(),(unsigned long long)__atomic_load_n(&p14_vsync_sent,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p14_vsync_dropped,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p14_vsync_limited,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12714_pacing_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12714_pacing_stats,"A","Rev14 notification cadence witness");

/* Keep Rev14 sysctls for compatibility; require the new identity for pairing. */
static int p127141_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=141;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127141_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127141_revision,"I","Rev14.1 identity");
static int p127141_policy_stats (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[256];snprintf(out,sizeof(out),"version=1 fps=%u hottest=%d battery_hundredths=%d slope_mc_s=%d stop_reason=%u metal_pacing=%u",
        hakios_p12714_frame_budget(),__atomic_load_n(&p141_hottest,__ATOMIC_RELAXED),
        __atomic_load_n(&p141_battery,__ATOMIC_RELAXED),__atomic_load_n(&p141_slope,__ATOMIC_RELAXED),
        __atomic_load_n(&p14_stop_reason,__ATOMIC_ACQUIRE),__atomic_load_n(&p141_metal_pacing,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127141_policy_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127141_policy_stats,"A","Rev14.1 early thermal policy");
static int p127141_metal_pacing_ctl SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    int v=(int)__atomic_load_n(&p141_metal_pacing,__ATOMIC_ACQUIRE);
    int e=sysctl_handle_int(oidp,&v,0,req);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(v && !hakios_p12714_enabled())return ENOTSUP;
    __atomic_store_n(&p141_metal_pacing,(unsigned)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127141_metal_pacing,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127141_metal_pacing_ctl,"I","Opt-in bounded Metal drawable admission");

static int p127142_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=142;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127142_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127142_revision,"I","Rev14.2 identity");
static int p127143_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=143;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127143_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127143_revision,"I","Rev14.3 identity");
static int p127144_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=144;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127144_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127144_revision,"I","Rev14.4 identity");
static int p127145_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=145;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127145_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127145_revision,"I","Rev14.5 identity");
static int p127146_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=146;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127146_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127146_revision,"I","Rev14.6 identity");
static int p1271461_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1461;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271461_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271461_revision,"I","Rev14.6.1 identity");
static int p1271462_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1462;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271462_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271462_revision,"I","Rev14.6.2 identity");
static int p1271463_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1463;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271463_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271463_revision,"I","Rev14.6.3 direct display repair identity");
static int p1271464_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1464;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271464_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271464_revision,"I","Rev14.6.4 automatic DDIC recovery identity");
static int p1271465_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1465;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271465_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271465_revision,"I","Rev14.6.5 safe awake-abort and profile12-default identity");
static int p1271466_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1466;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271466_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271466_revision,"I","Rev14.6.6 boot RX tail, qualified FFC and no-BTA resync identity");
static int p1271467_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1467;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271467_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271467_revision,"I","Rev14.6.7 explicit Deep arm and pre-mask shadow-drain resync identity");
static int p1271468_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1468;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271468_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271468_revision,"I","Rev14.6.8 stock-faithful selectable DDIC wake identity");
static int p1271469_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=1469;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1271469_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1271469_revision,"I","Rev14.6.9 captured full live PANEL_SET_BL restore identity");
static int p127147_revision (__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=147;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127147_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127147_revision,"I","Rev14.7 guarded shallow and board qualification identity");
static int p127148_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=148;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127148_revision,"I","Rev14.8 staged platform idle qualification identity");
static int p127149_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=149;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127149_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127149_revision,"I","Rev14.9 conditional bus plan and presenter idle evidence");
static int p150_revision(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=150;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p150_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p150_revision,"I","Rev15 guarded idle and ACPM queue evidence");
