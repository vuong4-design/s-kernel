/* P1277 auto-idle: independent, explicit boot opt-in. No interactive
 * qualification bits are fabricated or persisted. Existing P127 policy
 * lease drives exactly the same floor/ABOX/BASE consumers as Rev6.
 * All PMIC transactions run on the existing governor worker, not IRQs.
 * The auto mutex serializes its state; the shared gate spin lock serializes
 * lease publication against legacy gate owners. Never hold the spin lock
 * over PMIC I/O or frequency measurement. */
#ifndef HAKIOS_P1277_IDLE_H
#define HAKIOS_P1277_IDLE_H
static LCK_GRP_DECLARE(p1277_auto_group,"p1277-auto");
static LCK_MTX_DECLARE(p1277_auto_lock,&p1277_auto_group);
enum { P77_WAIT=0, P77_TRIAL=1, P77_RESTORE=2, P77_READY=3,
       P77_ACTIVE=4, P77_FAULT=5 };
static unsigned p1277_auto_state,p1277_auto_stage,p1277_auto_samples;
static unsigned p1277_auto_retries,p1277_auto_fault,p1277_auto_abox_ok;
static unsigned p1277_auto_last_uv,p1277_auto_last_mhz,p1277_auto_last_reason;
static uint64_t p1277_auto_quiet,p1277_auto_started,p1277_auto_sample_at;
static uint64_t p1277_auto_restore_until,p1277_auto_fault_mark;
static uint64_t p1277_auto_stop0,p1277_auto_resume0,p1277_auto_wait0;
static bool p1277_auto_table_ok,p1277_auto_stage_pass,p1277_auto_was_active;
static bool p1279_auto_pending;
static unsigned p12710_backoff_s,p12710_transient_aborts,p12710_last_subreason,p12710_active_samples;
static uint64_t p12_idle_last,p12_off_ticks,p12_active_ticks,p12_eligible_ticks,p12_eligible_active_ticks;
static uint64_t p13_floor_ticks,p13_suspend_ticks;
static uint32_t p12_abort_cpu,p12_abort_ufs,p12_abort_input,p12_abort_thermal;
static uint64_t p14_guard_claim,p14_guard_ready,p14_guard_at,p14_guard_sums;
static uint64_t p12710_backoff_until;
static uint64_t p149_backoff_ticks,p149_thermal_ticks,p149_ufs_ticks,p149_cpu_ticks,p149_quiet_ticks,p149_admission_ticks;
static uint32_t p149_retry_opt,p149_retry_budget,p149_retry_count;
static uint64_t p149_retry_quiet;
/* Only an exactly restored stage-5 UFS-only transient can shorten backoff.
 * No hold/bypass, no change to I/O path, no thermal threshold changes. */
static uint32_t p150_fast_opt,p150_fast_budget,p150_fast_count;
static uint64_t p150_fast_quiet,p150_fast_io_gen,p150_fast_last;
/* Set only while awake without Auto ownership. Stock stays 1500ms. */
static unsigned p1523_ufs_quiet_ms=1500;
/* Explicit same-boot qualified cooldown: 1 BASE+LITTLE598, 2 BASE+ABOX.
 * Bounded 60s wall window; one CPU-only or native-write retry after exact restore. */
static unsigned p1525_cooldown,p1525_budget,p1525_starts,p1525_restores,p1525_samples;
static unsigned p1525_last_mode,p1525_last_reason;
static unsigned p1526_cool_retry_used,p1526_cool_retries,p1526_cool_sub,p1526_cool_warm;
static uint64_t p1526_cool_deadline,p1526_cool_guard_lease,p1526_cool_guard_at,p1526_cool_guard_sums;
/* Expiry is part of the lease identity: shorten retry by one quantum. */
static uint64_t p1527_cool_last_token,p1527_cool_stop_before,p1527_cool_stop_at,p1527_cool_io_gen;
static unsigned p1527_cool_native,p1527_cool_native_retries,p1527_cool_gen_resets,p1527_cool_fresh_stops;
static uint64_t p1527_cool_seq_before,p1527_cool_seq;
/* Planned flush trial: revoke only a clean stage5 ordinary lease, never
 * suppress a guard or delay the actual sync. All counters under auto lock. */
static unsigned p1529_var_opt,p1529_var_budget,p1529_var_hints,p1529_var_stops,p1529_var_restores;
static uint64_t p1529_var_token,p1529_var_seq,p1529_var_at;
/* P1530: bounded attempts per owner; last tick and counters under auto lock. */
static uint64_t p1530_var_last_hint;
static unsigned p1530_var_attempt_budget,p1530_var_refused,p1530_var_rate,p1530_var_exhausted;
static unsigned p1530_var_entries,p1530_var_lock_busy; /* atomic entry witnesses */
/* One boot-local, fixed-command userland workload ticket. Never a shell. */
static unsigned p1530_work_gen,p1530_work_cmd,p1530_work_state;
static uint64_t p1530_work_until;
/* State 5 is terminal pre-claim cancellation, never child completion. */
static unsigned p1531_work_reason,p1531_work_heat;
static uint64_t p1531_work_queued,p1531_work_claimed,p1531_work_terminal;
static uint64_t p1527_retry_expiry(uint64_t deadline){
    return deadline>(uint64_t)P127_MASK+1u?deadline-((uint64_t)P127_MASK+1u):0;
}
static bool p1527_fresh_stop(uint64_t at,uint64_t before,uint64_t started){
    return at>before && at>=started;
}
extern unsigned hakios_p152_state(void);
extern unsigned hakios_p1271463_thermal_stopped(void);
extern bool hakios_p148_guarded_off(void);
static bool p1525_warm_limits(unsigned state,int b,int l,int g,int bat){
    return (state==0u || state==2u) && b>0 && b<76000 &&
        l>0 && l<70000 && g>0 && g<72000 && bat>0 && bat<45;
}
static bool p1525_cool_mode(unsigned mode){
    unsigned opt=__atomic_load_n(&p1525_cooldown,__ATOMIC_ACQUIRE);
    return p1277_auto_stage>=5 && ((opt==1 && mode==65u) ||
        (opt==2 && mode==5u && p1277_auto_abox_ok));
}
/* First blocking fast admission conditions, sampled only in native-write
 * stage5 backoff. Cumulative counters, not scheduler time. */
static unsigned p1522_retry_mask,p1522_retry_guard,p1522_retry_checks,p1522_retry_resets;
static unsigned p1522_retry_hist[12];
static uint64_t p1522_retry_longest,p1522_retry_deadline,p1522_retry_gen;
static unsigned p152_cpu_opt,p152_cpu_budget,p152_cpu_count;
static uint64_t p152_cpu_quiet;
static uint64_t p150_hot_ticks,p150_stale_ticks,p150_invalid_ticks,p150_zone_ticks[4];
/* Split BASE+LITTLE598 from ABOX. Same qualified OPP and all original
 * thermal/IO guards. No warm-voltage experiment is authorized. */
static unsigned p143_cpu_only;
static uint64_t p143_heat_claim,p143_heat_ready,p143_heat_at,p143_heat_bl,p143_heat_gbat;
static uint32_t p143_heat_age,p143_heat_mask;
static unsigned p143_thermal_mask(int b,int l,int g,int bat){
    return (b>=67000?1u:0u)|(l>=66000?2u:0u)|(g>=68000?4u:0u)|(bat>=45?8u:0u);
}
static void p143_heat_note(uint64_t lease,uint64_t now,int b,int l,int g,int bat,unsigned age,unsigned mask){
    uint64_t seen=__atomic_load_n(&p143_heat_claim,__ATOMIC_RELAXED);
    if(seen==lease || !__atomic_compare_exchange_n(&p143_heat_claim,&seen,lease,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))return;
    __atomic_store_n(&p143_heat_at,now,__ATOMIC_RELAXED);
    __atomic_store_n(&p143_heat_bl,((uint64_t)(uint32_t)b<<32)|(uint32_t)l,__ATOMIC_RELAXED);
    __atomic_store_n(&p143_heat_gbat,((uint64_t)(uint32_t)g<<32)|(uint32_t)bat,__ATOMIC_RELAXED);
    __atomic_store_n(&p143_heat_age,age,__ATOMIC_RELAXED);
    __atomic_store_n(&p143_heat_mask,mask,__ATOMIC_RELAXED);
    __atomic_store_n(&p143_heat_ready,lease,__ATOMIC_RELEASE);
}
static void p143_heat_report(uint64_t lease){
    if(__atomic_load_n(&p143_heat_ready,__ATOMIC_ACQUIRE)!=lease){
        say("p127143-thermal-abort: lease=%llu valid=0\n",(unsigned long long)lease);return;
    }
    uint64_t bl=__atomic_load_n(&p143_heat_bl,__ATOMIC_RELAXED),gb=__atomic_load_n(&p143_heat_gbat,__ATOMIC_RELAXED);
    say("p127143-thermal-abort: lease=%llu valid=1 at_ticks=%llu big=%d little=%d gpu=%d battery_c=%d age_ms=%u mask=%x mode=%u\n",
        (unsigned long long)lease,(unsigned long long)__atomic_load_n(&p143_heat_at,__ATOMIC_RELAXED),
        (int32_t)(bl>>32),(int32_t)bl,(int32_t)(gb>>32),(int32_t)gb,
        __atomic_load_n(&p143_heat_age,__ATOMIC_RELAXED),__atomic_load_n(&p143_heat_mask,__ATOMIC_RELAXED),(unsigned)(lease&P127_MASK));
}
static int p127142_burst_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&hakios_p127142_burst_enabled,__ATOMIC_ACQUIRE);int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;if(v!=0 && v!=1)return EINVAL;if(v && !p1279_profile)return EPERM;
    __atomic_store_n(&hakios_p127142_burst_enabled,(unsigned)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127142_burst,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127142_burst_ctl,"I","Bounded completed recount witness during Composite69");
/* Retain bounded PID/task identities for post-wake name resolution.
 * The governor only copies integers; proc lookup is outside its mutex. */
struct p149_owner_key {uint64_t task;uint32_t pid;};
static struct p149_owner_key p149_owners[32];
static uint32_t p149_owner_next;
/* hakios_p149_owner_name is supplied by the BSD driver or portable test adapter. */
static void p149_owner_note(uint32_t pid,uint64_t task){
    if(!pid || !task)return;
    for(unsigned i=0;i<32;i++)if(p149_owners[i].pid==pid && p149_owners[i].task==task)return;
    p149_owners[p149_owner_next++%32]=(struct p149_owner_key){task,pid};
}
static int p149_owner_names(__unused struct sysctl_oid *o,__unused void *a,int b,struct sysctl_req *req){
    if(hakios_display_requested_on()!=1)return EBUSY;
    struct p149_owner_key keys[32];
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    memcpy(keys,p149_owners,sizeof(keys));
    unsigned gen=p149_owner_next;
    lck_mtx_unlock(&p1277_auto_lock);
    if(b<0 || b>8)return EINVAL;
    unsigned first=b?(unsigned)(b-1)*4u:0u,last=b?first+4u:32u;
    char out[2048];size_t cap=b?480u:sizeof(out);
    int used=b?snprintf(out,cap,"version=1 scope=live_identity_match page=%u gen=%u rows=",(unsigned)(b-1),gen):
        snprintf(out,cap,"version=1 scope=live_identity_match rows=");
    bool any=false;
    for(unsigned i=first;i<last;i++){
        if(!keys[i].pid)continue;
        char name[32]={0};
        bool ok=hakios_p149_owner_name(keys[i].pid,keys[i].task,name,sizeof(name));
        int n=snprintf(out+used,cap-(size_t)used,"%s%u:%llu:%s",any?",":"",keys[i].pid,(unsigned long long)keys[i].task,ok?name:"?");
        if(n<0 || (size_t)n>=cap-(size_t)used)return EOVERFLOW;
        used+=n;any=true;
    }
    if(!any){out[used++]='-';out[used]=0;}
    return SYSCTL_OUT(req,out,(size_t)used+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127149_owner_names,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p149_owner_names,"A","Bounded post-wake PID/task checked names; no lookup in recount");
#define P27_OWNER_PAGE(n) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1527_owner_page##n,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,(n)+1,p149_owner_names,"A","Four live PID/task identities, bounded USB response")
P27_OWNER_PAGE(0);P27_OWNER_PAGE(1);P27_OWNER_PAGE(2);P27_OWNER_PAGE(3);
P27_OWNER_PAGE(4);P27_OWNER_PAGE(5);P27_OWNER_PAGE(6);P27_OWNER_PAGE(7);
#undef P27_OWNER_PAGE
static void p142_burst_report(uint64_t lease,uint64_t at){
    uint64_t span=p1274_ticks_ms(100),lo=at>span?at-span:0;
    for(unsigned cpu=0;cpu<8;cpu++){
        struct {uint64_t tid,task,ticks;uint32_t pid,kind;} owners[32]={0};
        unsigned n=0,valid=0,unstable=0;uint64_t total=0,unknown=0,earliest=at;
        uint64_t head=__atomic_load_n(&hakios_p127142_head[cpu],__ATOMIC_ACQUIRE);
        for(unsigned i=0;i<P142_RING && i<head;i++){
            uint64_t index=head-1-i;struct p142_run *r=&hakios_p127142_runs[cpu][index%P142_RING];
            uint64_t seq=__atomic_load_n(&r->seq,__ATOMIC_SEQ_CST);
            if((seq>>16)!=index+1 || (seq&1u)){unstable++;continue;}
            uint64_t l=__atomic_load_n(&r->lease,__ATOMIC_SEQ_CST),end=__atomic_load_n(&r->end,__ATOMIC_SEQ_CST);
            uint64_t ticks=__atomic_load_n(&r->ticks,__ATOMIC_SEQ_CST),tid=__atomic_load_n(&r->tid,__ATOMIC_SEQ_CST),task=__atomic_load_n(&r->task,__ATOMIC_SEQ_CST);
            uint32_t pid=__atomic_load_n(&r->pid,__ATOMIC_SEQ_CST),kind=__atomic_load_n(&r->kind,__ATOMIC_SEQ_CST);
            if(seq!=__atomic_load_n(&r->seq,__ATOMIC_SEQ_CST)){unstable++;continue;}
            if(l!=lease || !ticks || ticks>end || end<=lo || end>at)continue;
            uint64_t begin=end-ticks;if(begin<lo)begin=lo;
            if(begin<earliest)earliest=begin;
            ticks=end-begin;total+=ticks;valid++;
            unsigned j;for(j=0;j<n;j++)if(owners[j].tid==tid && owners[j].task==task)break;
            if(j==32){unknown+=ticks;continue;}
            if(j==n){n++;owners[j].tid=tid;owners[j].task=task;owners[j].pid=pid;owners[j].kind=kind;}
            owners[j].ticks+=ticks;
        }
        say("p127142-burst: lease=%llu at=%llu cpu=%u window_ticks=%llu records=%u unstable=%u known_busy_ticks=%llu overflow_ticks=%llu earliest=%llu scope=completed_recount_only\n",
            (unsigned long long)lease,(unsigned long long)at,cpu,(unsigned long long)span,valid,unstable,(unsigned long long)(total-unknown),(unsigned long long)unknown,(unsigned long long)earliest);
        say("p127143-burst-coverage: lease=%llu cpu=%u capacity=%u head=%llu nested_total=%llu span_ticks=%llu\n",(unsigned long long)lease,cpu,P142_RING,(unsigned long long)head,(unsigned long long)__atomic_load_n(&hakios_p127143_nested[cpu],__ATOMIC_RELAXED),(unsigned long long)(at-earliest));
        for(unsigned rank=0;rank<5 && rank<n;rank++){
            unsigned best=0;for(unsigned j=1;j<n;j++)if(owners[j].ticks>owners[best].ticks)best=j;
            if(!owners[best].ticks)break;
            say("p127142-owner: lease=%llu cpu=%u rank=%u pid=%u tid=%llu task=%llu kind=%u ticks=%llu\n",
                (unsigned long long)lease,cpu,rank+1,owners[best].pid,(unsigned long long)owners[best].tid,(unsigned long long)owners[best].task,owners[best].kind,(unsigned long long)owners[best].ticks);
            p149_owner_note(owners[best].pid,owners[best].task);
            owners[best].ticks=0;
        }
    }
}
static const unsigned p1277_auto_modes[]={17u,33u,49u,65u,5u};
static const uint32_t p1277_auto_rates[]={949000u,832000u,715000u,598000u};
static const uint32_t p1277_auto_uv[]={731250u,700000u,668750u,637500u};
extern bool hakios_p1277_panel_auto_compatible(void);
extern bool hakios_p12713_wifi_pending(void);

/* Cached thermal/ownership evidence only. Called with gate spin lock held
 * by p127_guard or from the governor. The old audit admission (60/59/60)
 * is NOT the idle admission. Retain its active safety ceiling. */
static unsigned p12710_auto_guard_detail(uint64_t lease,unsigned *subreason){
    if(subreason)*subreason=0;
    if(!__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE))return 12;
    uint64_t now=mach_absolute_time();
    if(now>=(lease&~(uint64_t)P127_MASK))return 1;
    if(hakios_display_requested_on()!=0)return 4;
    if(hakios_p12713_wifi_pending())return 6;
    if(!hakios_p123_input_quiet(now))return 7;
    if(!p124_enabled || !gov_running || gov_policy!=2 || ocp_on ||
       clusters[0].online!=4 || clusters[1].online!=4 ||
       big_cores!=SCION_BIG_CORES || hakios_cpu_exit_mask ||
       !hakios_p124_ufs_safe() ||
       __atomic_load_n(&hakios_p12753_busy,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&hakios_p125_lease,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&hakios_p126_lease,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&hakios_p1274_deadline,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&p124_cpu_until,__ATOMIC_ACQUIRE) || p1533_busy() ||
       __atomic_load_n(&p12_cpu_mode,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&p8_big_cap_khz,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&hakios_p1273_offline_fixed,__ATOMIC_ACQUIRE) ||
       __atomic_load_n(&hakios_p1273_offline_duration,__ATOMIC_ACQUIRE))return 6;
    unsigned trace=__atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE);
    unsigned cap=__atomic_load_n(&p1273_cap_state,__ATOMIC_ACQUIRE);
    if((trace!=0 && trace!=4) || cap==2 || cap==3 || __atomic_load_n(&hakios_p1273_gate_watch,__ATOMIC_ACQUIRE))return 6;
    int b=hakios_exynos_tmu_zone_mc(0),l=hakios_exynos_tmu_zone_mc(1);
    int g=hakios_exynos_tmu_zone_mc(2),bat=hakios_battery_temperature();
    unsigned age=hakios_exynos_tmu_age_ms();
    if(b<0 || l<0 || g<0 || bat<=0 || age>2000)return 3;
    unsigned heat=p143_thermal_mask(b,l,g,bat);
    bool cooldown=p1525_cool_mode((unsigned)(lease&P127_MASK));
    if(cooldown && (!hakios_p148_guarded_off() || hakios_p1271463_thermal_stopped() ||
       !p1525_warm_limits(hakios_p152_state(),b,l,g,bat)))return 2;
    if(heat && !cooldown){
        if(subreason && lease==__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE))
            p143_heat_note(lease,now,b,l,g,bat,age,heat);
        return 2;
    }
    /* Only a verified current-generation native UFS handshake can
     * suppress bit 1. The CPU bit and all earlier hard guards are intact. */
    bool io=(hakios_p124_ufs_busy() && !p13_ufs_can_bypass(lease,now)) || p13_ufs_suspend_expired(now);
    unsigned mask=(io?1u:0u) | (clusters[0].sum_now+clusters[1].sum_now>=200u?2u:0u);
    if(mask){
        if(subreason && (mask&2u) && (p1277_auto_state==P77_ACTIVE || p1277_auto_state==P77_TRIAL) &&
           lease==__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE)){
            uint64_t seen=__atomic_load_n(&p14_guard_claim,__ATOMIC_RELAXED);
            if(seen!=lease && __atomic_compare_exchange_n(&p14_guard_claim,&seen,lease,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED)){
                __atomic_store_n(&hakios_p127142_frozen,lease,__ATOMIC_RELEASE);
                 __atomic_store_n(&p14_guard_at,now,__ATOMIC_RELAXED);
                __atomic_store_n(&p14_guard_sums,((uint64_t)clusters[1].sum_now<<32)|clusters[0].sum_now,__ATOMIC_RELAXED);
                __atomic_store_n(&p14_guard_ready,lease,__ATOMIC_RELEASE);
            }
        }
        if(subreason)*subreason=mask;return 8;
    }
    if(hakios_p9_panel_auto_on() && !hakios_p1277_panel_auto_compatible())return 6;
    return 0;
}
static unsigned p1277_auto_guard_reason(uint64_t lease){return p12710_auto_guard_detail(lease,NULL);}
static bool p12710_transient(unsigned reason,unsigned subreason){
    return reason==2 || reason==4 || reason==7 || (reason==8 && subreason && !(subreason&~3u));
}
static void p12710_backoff(uint64_t now){
    p12710_backoff_s=p12710_backoff_s==0?15u:p12710_backoff_s==15?30u:60u;
    p12710_backoff_until=now+p1274_ticks_ms(p12710_backoff_s*1000u);
    p149_retry_quiet=0;p150_fast_quiet=0;p152_cpu_quiet=0;
    p12710_transient_aborts++;
}
static void p12710_backoff_reset(void){p12710_backoff_s=0;p12710_backoff_until=0;}
/* Admission mutex is held by callers enabling automatic ownership.
 * Observe legacy recorder/gate state before allowing an automatic owner.
 * The worker never holds these spin locks across MMIO or PMIC requests. */
static bool p1277_auto_legacy_idle(void){
    lck_spin_lock(&p12752_lock);
    bool idle=p12752_idle_mode==0;
    lck_spin_unlock(&p12752_lock);
    lck_spin_lock(&p1273_gate_lock);
    p1273_gate_refresh_locked(mach_absolute_time());
    idle=idle && !p1273_gate_phase && p1273_gate_idle();
    lck_spin_unlock(&p1273_gate_lock);
    return idle && !__atomic_load_n(&hakios_p12753_busy,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&hakios_p1273_offline_duration,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&hakios_p1273_offline_fixed,__ATOMIC_ACQUIRE);
}
static bool p1277_auto_table(void){
    uint32_t khz[LEVELS_MOST],uv[LEVELS_MOST];
    unsigned n=hakios_acpm_dvfs_table(2,khz,uv,LEVELS_MOST,say);
    if(!n || n>LEVELS_MOST)return false;
    /* Exact already-proven OPP/voltage pairs on this S9 variant. Refuse a
     * changed firmware table, not merely a nearby frequency or voltage. */
    for(unsigned j=0;j<4;j++){
        unsigned hits=0;
        for(unsigned i=0;i<n;i++)
            if(khz[i]==p1277_auto_rates[j] && uv[i]==p1277_auto_uv[j])hits++;
        if(hits!=1)return false;
    }
    return true;
}
static bool p1277_auto_abox_resumed(void){
    uint64_t s=__atomic_load_n(&hakios_p127_abox[0],__ATOMIC_ACQUIRE);
    uint64_t r=__atomic_load_n(&hakios_p127_abox[1],__ATOMIC_ACQUIRE);
    return s>=p1277_auto_stop0 && r>=p1277_auto_resume0 &&
           r-p1277_auto_resume0>=s-p1277_auto_stop0;
}
static void p1277_auto_fail(unsigned code){
    uint64_t lease=__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE);
    p1277_auto_fault=code;
    __atomic_store_n(&p1277_auto_enabled,0,__ATOMIC_RELEASE);
    if(lease)(void)hakios_p127_stop_owned(lease,6);
    /* If a live lease existed, still prove restore. A permanent failure
     * never rearms; an uncertain restore retains the ownership fence. */
    if(!lease)p1277_auto_state=P77_FAULT;
    say("p1277-auto: fault=%u stage=%u; automatic policy retired\n",code,p1277_auto_stage);
}
/* Layer 2 is a one-shot, independently qualified extension. No automatic
 * stacking of register owners, no new driver register programming here.
 * All transitions are serialized on the governor/auto mutex. */
enum { P77_L2_NONE=0,P77_L2_MFC=1,P77_L2_CAM=2,P77_L2_DISP200=3,P77_L2_DISP134=4 };
enum { P77_L2_IDLE=0,P77_L2_HELD=1,P77_L2_RESTORING=2 };
static unsigned p1277_l2_request,p1277_l2_module,p1277_l2_state,p1277_l2_result,p1277_l2_samples;
static uint64_t p1277_l2_until,p1277_l2_sample_at,p1277_l2_restore_until;
static unsigned p12_mfc_request,p12_mfc_fault,p12_mfc_probe_ok,p12_mfc_windows,p12_mfc_owned;
static uint64_t p12_mfc_quiet,p12_mfc_deadline;
static unsigned p13_mfc_busy,p13_mfc_last;
extern unsigned hakios_p12713_mfc_probe(void);
static bool p1277_l2_restored(void){
    return hakios_p545_mfc_restored() && hakios_p545_cam_restored() && hakios_p545_disp_restored();
}
/* Called before direct display admission; never stop/retune another
 * owner from panel_lock. Try the normal admission -> auto order. */
bool hakios_p1271463_power_idle(void){
    if(!p1463_repair_boot || !lck_mtx_try_lock(&p1277_admission_lock))return false;
    if(!lck_mtx_try_lock(&p1277_auto_lock)){
        lck_mtx_unlock(&p1277_admission_lock);return false;
    }
    bool ok=!p1279_auto_pending && !p1277_auto_fault &&
        !__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE) &&
        !p1277_l2_request && !p1277_l2_state &&
        !p12_mfc_request && !p12_mfc_owned &&
        !hakios_p127_mode() && hakios_p124_ufs_safe() &&
        p1277_l2_restored() && p1277_auto_legacy_idle();
    lck_mtx_unlock(&p1277_auto_lock);lck_mtx_unlock(&p1277_admission_lock);
    return ok;
}
static bool p1277_l2_qualified(unsigned m){
    switch(m){
    case P77_L2_MFC:return hakios_p127545_mfc_qualified();
    case P77_L2_CAM:return hakios_p127545_cam_qualified();
    case P77_L2_DISP200:return hakios_p545_disp_qualified(200000);
    case P77_L2_DISP134:return hakios_p545_disp_qualified(134000);
    default:return false;
    }
}
static bool p1277_l2_begin(unsigned m,uint64_t until){
    switch(m){
    case P77_L2_MFC:return hakios_p127545_mfc_begin(until);
    case P77_L2_CAM:return hakios_p127545_cam_begin(until);
    case P77_L2_DISP200:return hakios_p545_disp_begin(200000,until);
    case P77_L2_DISP134:return hakios_p545_disp_begin(134000,until);
    default:return false;
    }
}
static bool p1277_l2_live(unsigned m){
    switch(m){
    case P77_L2_MFC:return hakios_p127545_mfc_live();
    case P77_L2_CAM:return hakios_p127545_cam_live();
    case P77_L2_DISP200:case P77_L2_DISP134:return hakios_p545_disp_live();
    default:return false;
    }
}
static bool p1277_l2_end(unsigned m){
    switch(m){
    case P77_L2_MFC:return hakios_p127545_mfc_end();
    case P77_L2_CAM:return hakios_p127545_cam_end();
    case P77_L2_DISP200:case P77_L2_DISP134:return hakios_p545_disp_end();
    default:return false;
    }
}
/* Result: 1 clean bounded window; 2 aborted/preempted; 3 refused;
 * 4 uncertain restore. Driver end must succeed AND all fences clear
 * for result 1. Hardware watchdogs remain independently bounded. */
static bool p1277_l2_tick(uint64_t now,uint64_t lease){
    if(!p1277_l2_request && !p1277_l2_state)return true;
    bool live=lease && __atomic_load_n(&hakios_p127_lease,__ATOMIC_ACQUIRE)==lease &&
        !p13_ufs_block_floor() && !p1277_auto_guard_reason(lease) && p1277_auto_state==P77_ACTIVE &&
        p1273_gate_faults()==p1277_auto_fault_mark;
    unsigned m=p1277_l2_state?p1277_l2_module:p1277_l2_request;
    /* Do not combine panel and a DISP clock owner in this revision. */
    if(m>=P77_L2_DISP200 && hakios_p9_panel_auto_on())live=false;
    if(p1277_l2_state==P77_L2_IDLE){
        p1277_l2_request=0;p1277_l2_module=m;p1277_l2_result=3;p1277_l2_samples=0;
        if(!live || !p1277_l2_restored() || !p1277_l2_qualified(m) ||
           (lease&~(uint64_t)P127_MASK)-now<p1274_ticks_ms(28000))return true;
        p1277_l2_until=now+p1274_ticks_ms(20000);
        p1277_l2_sample_at=now;
        p1277_l2_state=P77_L2_HELD;
        if(p1277_l2_begin(m,p1277_l2_until+p1274_ticks_ms(2000))){
            p1277_l2_result=0;
            /* Cancellation is distinguished from an active request. */
            p1277_l2_request=m;
        }else{
            p1277_l2_state=P77_L2_RESTORING;
            p1277_l2_restore_until=now+p1274_ticks_ms(5000);
        }
        return true;
    }
    if(p1277_l2_state==P77_L2_HELD){
        bool cancel=!p1277_l2_request || !live || p1277_l2_restored();
        bool complete=now>=p1277_l2_until;
        if(!cancel && now>=p1277_l2_sample_at){
            p1277_l2_sample_at=now+p1274_ticks_ms(1000);
            if(p1277_l2_live(m))p1277_l2_samples++;
            else cancel=true;
        }
        if(!cancel && !complete)return true;
        p1277_l2_result=2;p1277_l2_request=0;
        bool ended=!p1277_l2_restored() && p1277_l2_end(m);
        if(ended && !cancel && complete && p1277_l2_samples>=20 &&
           __atomic_load_n(&hakios_p127_lease,__ATOMIC_ACQUIRE)==lease &&
           !p1277_auto_guard_reason(lease))p1277_l2_result=1;
        p1277_l2_state=P77_L2_RESTORING;
        p1277_l2_restore_until=mach_absolute_time()+p1274_ticks_ms(5000);
    }
    if(!p1277_l2_restored()){
        (void)p1277_l2_end(m);
        if(!p1277_l2_restored()){
            if(mach_absolute_time()>=p1277_l2_restore_until){
                p1277_l2_result=4;p1277_auto_fail(6);p1277_auto_state=P77_FAULT;
            }else if(lease)(void)hakios_p127_stop_owned(lease,6);
            return false;
        }
    }
    p1277_l2_state=P77_L2_IDLE;p1277_l2_request=0;
    say("p1277-layer2: module=%u result=%u samples=%u restored=1\\n",m,p1277_l2_result,p1277_l2_samples);
    return true;
}
/* Rev12 one existing leaf window. Worker-only qualification at stock clocks.
 * Reuse the existing timed restore and decoder self-test; no parent write. */
static void p12_mfc_tick(uint64_t now,uint64_t lease){
    if(p12_mfc_owned && !p1277_l2_request && p1277_l2_state==P77_L2_IDLE){
        p12_mfc_owned=0;if(p1277_l2_result==1)p12_mfc_windows++;
        else if(p1277_l2_result==4)p12_mfc_fault=1;
        p12_mfc_request=0;
    }
    if(p12_mfc_request && (now>=p12_mfc_deadline || !__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE))){
        p12_mfc_request=0;if(p12_mfc_owned)p1277_l2_request=0;
    }
    if(!p12_mfc_request || p12_mfc_fault || p12_mfc_owned || p1277_l2_state || p1277_l2_request)return;
    if(!p1277_l2_qualified(P77_L2_MFC)){
        if(lease || p13_ufs_block_floor() || p1277_auto_state!=P77_READY || !p1277_auto_legacy_idle() || !p1277_l2_restored() ||
           hakios_display_requested_on()!=0 || !hakios_p123_input_quiet(now) || p125_thermal_reason() ||
           !hakios_p124_ufs_safe() || hakios_p124_ufs_busy() || clusters[0].sum_now+clusters[1].sum_now>=150u){p12_mfc_quiet=0;return;}
        if(!p12_mfc_quiet){p12_mfc_quiet=now;return;}
        if(now-p12_mfc_quiet<p1274_ticks_ms(3000))return;
        p12_mfc_quiet=0;
        /* Retry only untouched preflight/mutex failures, within the original deadline.
         * Never retry uncertain hardware mutation. Legacy hakios_p127545_mfc_probe() remains strict. */
        p13_mfc_last=hakios_p12713_mfc_probe();
        if(p13_mfc_last==1)p12_mfc_probe_ok++;
        else if(p13_mfc_last==0)p13_mfc_busy++;
        else{p12_mfc_fault=1;p12_mfc_request=0;}
        return;
    }
    if(lease && !p13_ufs_block_floor() && p1277_auto_state==P77_ACTIVE && p12710_active_samples>=2 && !p1277_auto_guard_reason(lease) &&
       (lease&~(uint64_t)P127_MASK)-now>=p1274_ticks_ms(28000)){
        p1277_l2_request=P77_L2_MFC;p12_mfc_owned=1;
    }
}
static int p12712_mfc_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;int v=(int)p12_mfc_request;lck_mtx_unlock(&p1277_auto_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;if(v<0 || v>1)return EINVAL;
    P1277_ADMISSION(true,false);if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    if(v && (p1525_cooldown || p143_cpu_only || !p1279_profile || !p1277_auto_permission || p1277_auto_fault || p12_mfc_fault || p1277_auto_stage<5 || !__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE) || p12_mfc_request || p1277_l2_state || p1277_l2_request)){lck_mtx_unlock(&p1277_auto_lock);return EPERM;}
    p12_mfc_request=(unsigned)v;p12_mfc_quiet=0;p12_mfc_deadline=mach_absolute_time()+p1274_ticks_ms(120000);
    if(!v && p12_mfc_owned)p1277_l2_request=0;
    lck_mtx_unlock(&p1277_auto_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_mfc,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_mfc_sysctl,"I","Rev12 existing functional leaf qualification and one bounded MFC window");
static int p12712_mfc_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;char out[200];snprintf(out,sizeof(out),"version=1 request=%u owned=%u fault=%u probes=%u windows=%u result=%u busy=%u probe_result=%u",p12_mfc_request,p12_mfc_owned,p12_mfc_fault,p12_mfc_probe_ok,p12_mfc_windows,p1277_l2_result,p13_mfc_busy,p13_mfc_last);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_mfc_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_mfc_stats,"A","Rev12 MFC bounded request and result");
static int p1277_layer2_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    int v=(int)p1277_l2_request;lck_mtx_unlock(&p1277_auto_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v<0 || v>4)return EINVAL;
    P1277_ADMISSION(true,false);
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    uint64_t lease=__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE);
    if(v && (p1525_cooldown || p143_cpu_only || !p1277_auto_permission || p1277_auto_state!=P77_ACTIVE || !lease ||
       p13_ufs_block_floor() || p1277_auto_guard_reason(lease) || p1277_l2_request || p1277_l2_state ||
       !p1277_l2_restored() || (v>=P77_L2_DISP200 && hakios_p9_panel_auto_on()) ||
       !p1277_l2_qualified((unsigned)v))){
        lck_mtx_unlock(&p1277_auto_lock);return EPERM;
    }
    p1277_l2_request=(unsigned)v;
    lck_mtx_unlock(&p1277_auto_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_layer2,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_layer2_sysctl,"I","Rev7 one-shot previously qualified module: 1 MFC 2 CAM 3 DISP200 4 DISP134; 0 cancel");
static int p1277_layer2_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    char out[180];
    snprintf(out,sizeof(out),"version=1 request=%u module=%u state=%u result=%u samples=%u restored=%u power_qualified=0",
        p1277_l2_request,p1277_l2_module,p1277_l2_state,p1277_l2_result,p1277_l2_samples,p1277_l2_restored()?1u:0u);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_layer2_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_layer2_stats_sysctl,"A","Rev7 bounded extension and rollback witness, not power qualification");

static bool p1277_auto_start(uint64_t now,unsigned mode,bool active){
    bool cool=p1525_cool_mode(mode);
    if(cool && !p1525_budget)return false;
    uint64_t span=p1274_ticks_ms(cool?60000u:active?120000u:20000u);
    if(cool && p1526_cool_deadline){
        if(now>=p1526_cool_deadline || p1526_cool_deadline-now<p1274_ticks_ms(3000))return false;
        uint64_t expiry=p1527_retry_expiry(p1526_cool_deadline);
        if(expiry<=now || expiry-now<p1274_ticks_ms(3000))return false;
        span=expiry-now;
    }
    uint64_t lease=((now+span)&~(uint64_t)P127_MASK)|mode,expect=0;
    if(cool && (lease==p1527_cool_last_token ||
       (p1527_cool_native && hakios_p150_ufs_generation()!=p1527_cool_io_gen)))return false;
    if(!p1277_auto_legacy_idle() || p13_ufs_block_floor() || p1277_auto_guard_reason(lease) || hakios_p124_ufs_busy() ||
       clusters[0].sum_now+clusters[1].sum_now>=150u ||
       (P127_FLOOR(mode) && !p127_floor_safe(mode)) ||
       !hakios_p545_mfc_restored() || !hakios_p545_cam_restored() ||
       !hakios_p545_disp_restored())return false;
    lck_spin_lock(&p1273_gate_lock);
    p1273_gate_refresh_locked(now);
    if(p1273_gate_phase || !p1273_gate_idle() || p13_ufs_block_floor() || p1277_auto_guard_reason(lease) ||
       (cool && p1527_cool_native && hakios_p150_ufs_generation()!=p1527_cool_io_gen)){
        lck_spin_unlock(&p1273_gate_lock);return false;
    }
    p1277_auto_stop0=__atomic_load_n(&hakios_p127_abox[0],__ATOMIC_ACQUIRE);
    p1277_auto_resume0=__atomic_load_n(&hakios_p127_abox[1],__ATOMIC_ACQUIRE);
    p1277_auto_wait0=__atomic_load_n(&hakios_p127_abox[2],__ATOMIC_ACQUIRE);
    if(cool){p1527_cool_stop_before=__atomic_load_n(&hakios_p127543_stop_at,__ATOMIC_ACQUIRE);
        p1527_cool_seq_before=__atomic_load_n(&hakios_p1527_stop_seq,__ATOMIC_ACQUIRE);}
    __atomic_store_n(&p1277_auto_lease,lease,__ATOMIC_RELEASE);
    bool ok=__atomic_compare_exchange_n(&hakios_p127_lease,&expect,lease,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    if(!ok)__atomic_store_n(&p1277_auto_lease,0,__ATOMIC_RELEASE);
    else __atomic_store_n(&hakios_p127_reason,0,__ATOMIC_RELEASE);
    lck_spin_unlock(&p1273_gate_lock);
    if(!ok)return false;
    if(cool){
        p1525_budget--;p1525_starts++;p1525_last_mode=mode;
        if(!p1526_cool_deadline)p1526_cool_deadline=lease&~(uint64_t)P127_MASK;
        p1527_cool_last_token=lease;
        if(p1526_cool_retry_used){p1526_cool_retries++;if(p1527_cool_native)p1527_cool_native_retries++;}
        if(hakios_p152_state()==2)p1526_cool_warm++;
        say("p1525-cooldown: start mode=%u lease=%llu retry=%u state=%u deadline=%llu\n",mode,(unsigned long long)lease,p1526_cool_retry_used,hakios_p152_state(),(unsigned long long)p1526_cool_deadline);
    }
    p1277_auto_started=now;p1277_auto_sample_at=now+p1274_ticks_ms(3000);
    p1277_auto_samples=0;p1277_auto_stage_pass=false;p1277_auto_was_active=active;
    p1277_auto_state=active?P77_ACTIVE:P77_TRIAL;
    p1277_auto_quiet=0;
    p12710_active_samples=0;
    unsigned subreason=0,why=p12710_auto_guard_detail(lease,&subreason);
    if(why)(void)hakios_p12710_stop_owned(lease,why,subreason);
    say("p1277-auto: %s stage=%u mode=%u lease=%llu\n",active?"active":"trial",
        p1277_auto_stage,mode,(unsigned long long)lease);
    return true;
}
/* One fresh frequency witness, using the same measurement helper as the
 * existing governor summary. Never rely on a requested clock alone. */
static bool p1277_auto_rate(uint32_t target,bool stock){
    uint32_t cur=clusters[0].cur;
    if(stock?cur<1053000u:cur!=target)return false;
    uint32_t m=measure_mhz(&clusters[0]);
    p1277_auto_last_mhz=m;
    return cur==clusters[0].cur && p1273_rate_matches(m,cur);
}
/* One explicit CPU burst trigger, using the existing bounded PID/TID
 * recount ring. Do not overwrite a frozen trace or invent pretrigger data.
 * Release and prove the automatic floor first; no trace overlaps a lease. */
static unsigned p1277_burst_request,p1277_burst_owned;
static uint64_t p1277_burst_since,p1277_burst_trigger,p1277_burst_until;
static void p1277_burst_cancel(uint64_t now){
    p1277_burst_request=0;p1277_burst_since=0;
    if(p1277_burst_owned && __atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE)==2)
        hakios_p1273_trace_stop(6,now);
}
static bool p1277_burst_tick(uint64_t now,uint64_t lease){
    if(!p1277_burst_request)return false;
    if(!__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE) || now>=p1277_burst_until ||
       __atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE)!=0 ||
       __atomic_load_n(&hakios_p1274_trace_late,__ATOMIC_ACQUIRE)){
        p1277_burst_request=0;p1277_burst_since=0;return false;
    }
    if(p125_thermal_reason() || hakios_display_requested_on()!=0 ||
       !hakios_p123_input_quiet(now) || !hakios_p124_ufs_safe() ||
       clusters[0].sum_now+clusters[1].sum_now<150u){
        p1277_burst_since=0;return false;
    }
    if(!p1277_burst_since)p1277_burst_since=now;
    if(now-p1277_burst_since<p1274_ticks_ms(250))return false;
    if(lease){
        (void)hakios_p12710_stop_owned(lease,8,2);
        return false; /* run normal restore proof, never block it */
    }
    if(p1277_l2_state || !p1277_l2_restored() || !p1277_auto_legacy_idle())return true;
    if(hakios_p1273_trace_arm(now,now+p1274_ticks_ms(10000),p1274_ticks_ms(250))){
        uint64_t zero=0;
        (void)__atomic_compare_exchange_n(&hakios_p1273_trace_trigger,&zero,now,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
        p1277_burst_owned=1;p1277_burst_trigger=now;
    }
    p1277_burst_request=0;p1277_burst_since=0;
    return true;
}
static int p1277_burst_trace_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    int v=(int)p1277_burst_request;lck_mtx_unlock(&p1277_auto_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    P1277_ADMISSION(true,false);
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    if(v){
        if(!p1277_auto_permission || !__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE) ||
           p1277_auto_fault || p1277_burst_request || p1277_burst_owned ||
           __atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE)!=0 ||
           __atomic_load_n(&hakios_p1274_trace_late,__ATOMIC_ACQUIRE)){
            lck_mtx_unlock(&p1277_auto_lock);return EPERM;
        }
        p1277_burst_since=0;p1277_burst_request=1;
        p1277_burst_until=mach_absolute_time()+p1274_ticks_ms(120000);
    }else p1277_burst_cancel(mach_absolute_time());
    lck_mtx_unlock(&p1277_auto_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_burst_trace,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_burst_trace_sysctl,"I","Rev7 120s wait for one sustained OFF CPU burst, then 10s existing PID/TID recorder; 0 cancel");
static int p1277_burst_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    char out[240];
    snprintf(out,sizeof(out),"version=1 request=%u owned=%u trace_state=%u observed_trigger=%llu trace_generation=%llu threshold=150 dwell_ms=250 pretrigger=0",
        p1277_burst_request,p1277_burst_owned,__atomic_load_n(&hakios_p1273_trace_state,__ATOMIC_ACQUIRE),
        (unsigned long long)p1277_burst_trigger,(unsigned long long)__atomic_load_n(&hakios_p1273_trace_generation,__ATOMIC_ACQUIRE));
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_burst_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_burst_stats_sysctl,"A","Rev7 trigger witness; trace coverage and drops must be checked separately");

static void p1277_auto_tick_locked(uint64_t now){
    uint64_t lease=__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE);
    bool enabled=__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE)!=0;
    if(p1277_auto_state==P77_FAULT)return;
    p12_mfc_tick(now,lease);
    if(!p1277_l2_tick(now,lease))return;
    if(p1277_burst_tick(now,lease))return;
    if(lease){
        uint64_t live=__atomic_load_n(&hakios_p127_lease,__ATOMIC_ACQUIRE);
        if(p1277_auto_state==P77_RESTORE){
            if(live){p1277_auto_fail(4);p1277_auto_state=P77_FAULT;return;}
            if(now<p1277_auto_sample_at)return;
            p1277_auto_sample_at=now+p1274_ticks_ms(1000);
            if(p1273_gate_faults()!=p1277_auto_fault_mark || !hakios_p124_ufs_safe()){
                p1277_auto_fail(4);p1277_auto_state=P77_FAULT;return;
            }
            if(__atomic_load_n(&hakios_p1273_last_stop_lease,__ATOMIC_ACQUIRE)==lease &&
               (p1529_var_token!=lease ||
                (__atomic_load_n(&hakios_p1273_last_stop_reason,__ATOMIC_RELAXED)==13 &&
                 __atomic_load_n(&hakios_p12710_last_stop_subreason,__ATOMIC_RELAXED)==0 &&
                 __atomic_load_n(&hakios_p1527_stop_seq,__ATOMIC_RELAXED)==p1529_var_seq+1 &&
                 p1527_fresh_stop(__atomic_load_n(&hakios_p127543_stop_at,__ATOMIC_RELAXED),p1529_var_at,p1277_auto_started))) &&
               (!p1525_cool_mode((unsigned)(lease&P127_MASK)) ||
                (p1527_fresh_stop(__atomic_load_n(&hakios_p127543_stop_at,__ATOMIC_RELAXED),p1527_cool_stop_before,p1277_auto_started) &&
                 __atomic_load_n(&hakios_p1527_stop_seq,__ATOMIC_RELAXED)==p1527_cool_seq_before+1)) &&
               p1277_auto_rate(0,true) && p1277_auto_abox_resumed()){
                __atomic_store_n(&p1277_auto_lease,0,__ATOMIC_RELEASE);
                if(p1277_auto_fault){p1277_auto_state=P77_FAULT;return;}
                /* Read stop metadata only after the exact stop lease is published. */
                p1277_auto_last_reason=__atomic_load_n(&hakios_p1273_last_stop_reason,__ATOMIC_RELAXED);
                p12710_last_subreason=__atomic_load_n(&hakios_p12710_last_stop_subreason,__ATOMIC_RELAXED);
                bool cool=p1525_cool_mode((unsigned)(lease&P127_MASK));
                if(cool){
                    p1527_cool_stop_at=__atomic_load_n(&hakios_p127543_stop_at,__ATOMIC_RELAXED);
                    p1527_cool_seq=__atomic_load_n(&hakios_p1527_stop_seq,__ATOMIC_RELAXED);
                    p1527_cool_fresh_stops++;
                    say("p1527-cool-stop: token=%llu stop_seq=%llu before_seq=%llu at=%llu before_at=%llu\n",(unsigned long long)lease,(unsigned long long)p1527_cool_seq,(unsigned long long)p1527_cool_seq_before,(unsigned long long)p1527_cool_stop_at,(unsigned long long)p1527_cool_stop_before);
                    p1525_restores++;p1525_last_reason=p1277_auto_last_reason;p1526_cool_sub=p12710_last_subreason;
                    p1526_cool_guard_lease=p1526_cool_guard_at=p1526_cool_guard_sums=0;
                    if(p1525_last_reason==8 && (p1526_cool_sub&2u) &&
                       __atomic_load_n(&p14_guard_ready,__ATOMIC_ACQUIRE)==lease &&
                       __atomic_load_n(&p14_guard_at,__ATOMIC_RELAXED)>=p1277_auto_started &&
                       __atomic_load_n(&p14_guard_at,__ATOMIC_RELAXED)<=p1527_cool_stop_at){
                        p1526_cool_guard_lease=lease;
                        p1526_cool_guard_at=__atomic_load_n(&p14_guard_at,__ATOMIC_RELAXED);
                        p1526_cool_guard_sums=__atomic_load_n(&p14_guard_sums,__ATOMIC_RELAXED);
                    }
                    say("p1525-cooldown: restored mode=%u reason=%u sub=%u guard_lease=%llu guard_at=%llu big_sum=%u lit_sum=%u\n",
                        (unsigned)(lease&P127_MASK),p1525_last_reason,p1526_cool_sub,(unsigned long long)p1526_cool_guard_lease,
                        (unsigned long long)p1526_cool_guard_at,(unsigned)(p1526_cool_guard_sums>>32),(unsigned)p1526_cool_guard_sums);
                    unsigned io=__atomic_load_n(&hakios_p12712_last_ufs_state,__ATOMIC_RELAXED);
                    bool cpu_only=p1525_last_reason==8 && p1526_cool_sub==2 && io==0;
                    bool native=p1525_last_reason==8 && p1526_cool_sub==1 && io==10u;
                    /* Same single retry budget. Native write requires a stable
                     * generation over the full 3s admission; no bypass. */
                    if(enabled && !p1526_cool_retry_used && (cpu_only || native) &&
                       hakios_p148_guarded_off() && p1526_cool_deadline>now &&
                       p1526_cool_deadline-now>=p1274_ticks_ms(native?6100u:11100u)){
                        p1526_cool_retry_used=1;p1525_budget=1;
                        p1527_cool_native=native;
                        p1527_cool_io_gen=hakios_p150_ufs_generation();
                    }
                }
                if(p1529_var_token==lease){
                    if(p1277_auto_last_reason==13 && p12710_last_subreason==0 &&
                       __atomic_load_n(&hakios_p1527_stop_seq,__ATOMIC_RELAXED)==p1529_var_seq+1 &&
                       p1527_fresh_stop(__atomic_load_n(&hakios_p127543_stop_at,__ATOMIC_RELAXED),p1529_var_at,p1277_auto_started)){
                        p1529_var_restores++;
                        say("p1529-var-restore: lease=%llu seq=%llu stock=1\n",(unsigned long long)lease,(unsigned long long)(p1529_var_seq+1));
                    }
                    p1529_var_token=0;
                }
                bool transient=!cool && p1279_profile && enabled && p12710_transient(p1277_auto_last_reason,p12710_last_subreason);
                if(transient || cool){
                    if(p1277_auto_last_reason==8){if(p12710_last_subreason&1u)p12_abort_ufs++;if(p12710_last_subreason&2u)p12_abort_cpu++;}
                    if(p1277_auto_last_reason==8 && (p12710_last_subreason&2u) &&
                       __atomic_load_n(&p14_guard_ready,__ATOMIC_ACQUIRE)==lease &&
                       (!cool || p1526_cool_guard_lease==lease)){
                        uint64_t sums=__atomic_load_n(&p14_guard_sums,__ATOMIC_RELAXED);
                        say("p12714-cpu-guard: lease=%llu at_ticks=%llu big_sum=%u lit_sum=%u witness=guard_sample_not_pid\n",
                            (unsigned long long)lease,(unsigned long long)__atomic_load_n(&p14_guard_at,__ATOMIC_RELAXED),
                            (unsigned)(sums>>32),(unsigned)sums);
                         if(__atomic_load_n(&hakios_p127142_burst_enabled,__ATOMIC_ACQUIRE))p142_burst_report(lease,__atomic_load_n(&p14_guard_at,__ATOMIC_RELAXED));
                    }
                    if(p1277_auto_last_reason==7)p12_abort_input++;
                    if(p1277_auto_last_reason==2){p12_abort_thermal++;p143_heat_report(lease);}
                    if(p1277_auto_last_reason==8 && (p12710_last_subreason&1u))
                        hakios_p150_ufs_report(lease,__atomic_load_n(&hakios_p127543_stop_at,__ATOMIC_RELAXED),p149_owner_note);
                    if(transient){
                        p12710_backoff(now);p1277_auto_samples=0;p1277_auto_stage_pass=false;
                        say("p12710-auto: transient=%u subreason=%u backoff_s=%u stage=%u\n",p1277_auto_last_reason,p12710_last_subreason,p12710_backoff_s,p1277_auto_stage);
                    }
                    uint64_t ns=0;absolutetime_to_nanoseconds(__atomic_load_n(&hakios_p127543_stop_at,__ATOMIC_RELAXED),&ns);
                    say("p12712-idle-stop: lease=%llu at_ms=%llu ufs_state=%u big_sum_now=%u lit_sum_now=%u reason=%u sub=%u\n",(unsigned long long)lease,(unsigned long long)(ns/NSEC_PER_MSEC),__atomic_load_n(&hakios_p12712_last_ufs_state,__ATOMIC_RELAXED),clusters[1].sum_now,clusters[0].sum_now,p1277_auto_last_reason,p12710_last_subreason);
                }
                if(!transient && !p1277_auto_was_active){
                    if(p1277_auto_stage_pass && __atomic_load_n(&hakios_p1273_last_stop_reason,__ATOMIC_ACQUIRE)==0){
                        if(p1277_auto_stage==4)p1277_auto_abox_ok=1;
                        p1277_auto_stage++;p1277_auto_retries=0;p12710_backoff_reset();
                    }else if(enabled && ++p1277_auto_retries>=3){
                        if(p1277_auto_stage==4){p1277_auto_stage=5;p1277_auto_abox_ok=0;}
                        else{p1277_auto_fail(3);return;}
                    }
                }
                p1277_auto_state=p1277_auto_stage>=5?P77_READY:P77_WAIT;
                p1277_auto_quiet=0;
                say("p1277-auto: restore verified stage=%u next=%u abox_driver_ok=%u\n",
                    p1277_auto_stage,p1277_auto_state,p1277_auto_abox_ok);
            }else if(now>=p1277_auto_restore_until){
                p1277_auto_fault=4;p1277_auto_state=P77_FAULT;
                __atomic_store_n(&p1277_auto_enabled,0,__ATOMIC_RELEASE);
                say("p1277-auto: restore uncertain; fence retained, reboot required\n");
            }
            return;
        }
        if(live!=lease){
            /* Never accept another owner's stop as our evidence. */
            if(live){p1277_auto_fail(5);p1277_auto_state=P77_FAULT;return;}
            /* A revoked trial cannot qualify, even if samples matched. */
            if(__atomic_load_n(&hakios_p1273_last_stop_lease,__ATOMIC_ACQUIRE)!=lease)p1277_auto_stage_pass=false;
            p1277_auto_last_reason=__atomic_load_n(&hakios_p1273_last_stop_reason,__ATOMIC_ACQUIRE);
            p12710_last_subreason=__atomic_load_n(&hakios_p12710_last_stop_subreason,__ATOMIC_RELAXED);
            if(p1277_auto_last_reason!=0)p1277_auto_stage_pass=false;
            p1277_auto_state=P77_RESTORE;
            p1277_auto_sample_at=now+p1274_ticks_ms(2000);
            p1277_auto_restore_until=now+p1274_ticks_ms(15000);
            return;
        }
        if(p1273_gate_faults()!=p1277_auto_fault_mark || !hakios_p124_ufs_safe()){
            p1277_auto_fail(2);return;
        }
        unsigned subreason=0,why=p12710_auto_guard_detail(lease,&subreason);
        if(why){(void)hakios_p12710_stop_owned(lease,why,subreason);return;}
        if(p1277_auto_state==P77_ACTIVE){
            if(p13_ufs_block_floor())return; /* do not renew/sample a suspended floor */
            bool cool=p1525_cool_mode((unsigned)(lease&P127_MASK));
            if(cool && (lease&P127_MASK)==5u){
                if(now>=p1277_auto_sample_at){
                    p1277_auto_sample_at=now+p1274_ticks_ms(3000);
                    if(__atomic_load_n(&hakios_p127_abox[0],__ATOMIC_ACQUIRE)>p1277_auto_stop0 &&
                       __atomic_load_n(&hakios_p127_abox[2],__ATOMIC_ACQUIRE)>p1277_auto_wait0)p1525_samples++;
                }
                return; /* no floor measurement or renewal for ABOX-only */
            }
            if(p1279_profile && p12710_active_samples<2 && now>=p1277_auto_sample_at){
                p1277_auto_sample_at=now+p1274_ticks_ms(3000);
                if(p1277_auto_rate(598000u,false)){
                    uint8_t v=0;int err=hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC,0x23,&v);
                    if(__atomic_load_n(&hakios_p127_lease,__ATOMIC_ACQUIRE)!=lease || p1277_auto_guard_reason(lease) || clusters[0].cur!=598000u)return;
                    p1277_auto_last_uv=err?0:300000u+6250u*v;
                    if(err || p1277_auto_last_uv!=637500u){p1277_auto_fail(1);return;}
                    if(cool)p1525_samples++;
                    if(++p12710_active_samples==2)p12710_backoff_reset();
                    say("p12710-active: lease=%llu mhz=%u uv=%u samples=%u abox_driver_ok=%u\n",(unsigned long long)lease,p1277_auto_last_mhz,p1277_auto_last_uv,p12710_active_samples,p1277_auto_abox_ok);
                }
            }
            /* Refresh only the exact automatic lease after live checks.
             * Legacy trials remain non-renewable. */
            if(!cool && (lease&~(uint64_t)P127_MASK)-now<p1274_ticks_ms(30000)){
                uint64_t next=((now+p1274_ticks_ms(120000))&~(uint64_t)P127_MASK)|(lease&P127_MASK),expect=lease;
                lck_spin_lock(&p1273_gate_lock);
                if(!p1277_auto_guard_reason(lease) &&
                   __atomic_compare_exchange_n(&hakios_p127_lease,&expect,next,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
                    __atomic_store_n(&p1277_auto_lease,next,__ATOMIC_RELEASE);
                lck_spin_unlock(&p1273_gate_lock);
            }
            return;
        }
        if(now<p1277_auto_sample_at)return;
        p1277_auto_sample_at=now+p1274_ticks_ms(3000);
        if(p1277_auto_stage<4){
            if(hakios_p124_ufs_busy() || !p127_floor_safe((unsigned)(lease&P127_MASK)))return;
            if(!p1277_auto_rate(p1277_auto_rates[p1277_auto_stage],false))return;
            uint8_t v=0;
            int error=hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC,0x23,&v);
            if(__atomic_load_n(&hakios_p127_lease,__ATOMIC_ACQUIRE)!=lease ||
               p1277_auto_guard_reason(lease) || hakios_p124_ufs_busy() ||
               clusters[0].cur!=p1277_auto_rates[p1277_auto_stage])return;
            p1277_auto_last_uv=error?0:300000u+6250u*v;
            if(error || p1277_auto_last_uv!=p1277_auto_uv[p1277_auto_stage]){
                p1277_auto_fail(1);return;
            }
            if(++p1277_auto_samples>=2)p1277_auto_stage_pass=true;
        }else{
            uint64_t s=__atomic_load_n(&hakios_p127_abox[0],__ATOMIC_ACQUIRE);
            uint64_t w=__atomic_load_n(&hakios_p127_abox[2],__ATOMIC_ACQUIRE);
            if(s>p1277_auto_stop0 && w>p1277_auto_wait0)p1277_auto_stage_pass=true;
        }
        if(p1277_auto_stage_pass && !hakios_p127_stop_owned(lease,0))p1277_auto_stage_pass=false;
        return;
    }
    if(!enabled)return;
    unsigned coolopt=__atomic_load_n(&p1525_cooldown,__ATOMIC_ACQUIRE);
    if(coolopt && (!p1525_budget || p1277_auto_stage<5 || (coolopt==2 && !p1277_auto_abox_ok)))return;
    if(p12_mfc_request && p12_mfc_quiet && !p1277_l2_qualified(P77_L2_MFC))return;
    if(p1277_auto_table_ok && (p1273_gate_faults()!=p1277_auto_fault_mark || !hakios_p124_ufs_safe())){
        p1277_auto_fail(2);return;
    }
    if(coolopt && now<p12710_backoff_until){p1277_auto_quiet=0;return;}
    if(coolopt && p1526_cool_deadline && now>=p1526_cool_deadline){p1525_budget=0;return;}
    if(p1279_profile && now<p12710_backoff_until){
        p1277_auto_quiet=0;
        /* Optional early retry only after a fully restored CPU/UFS abort,
         * with five seconds continuously quiet and <=2 per guarded OFF.
         * The original full three-second admission remains below.
         * Never shorten thermal/input/fault backoff or qualification. */
        bool candidate=p149_retry_opt && p149_retry_budget &&
            p1277_auto_stage>=5 && p1277_auto_state==P77_READY &&
            p1277_auto_last_reason==8 && p12710_last_subreason &&
            !(p12710_last_subreason&~3u) &&
            !p1277_auto_fault && p1273_gate_idle() && p1277_l2_restored() &&
            !p13_ufs_block_floor() && !hakios_p124_ufs_busy() &&
            clusters[0].sum_now+clusters[1].sum_now<150u &&
            !p1277_auto_guard_reason(((now+p1274_ticks_ms(20000))&~(uint64_t)P127_MASK)|P127545_COMPOSITE);
        /* Rev15 UFS-only short re-admission: require native write witness
         * and a stable completion generation throughout the quiet window.
         * The previous lease was cleared only after measured stock restore.
         * Four per owner, separated by >=10s. Existing 3s admission follows. */
        unsigned mask=0,guard=0;
        /* Preserve short circuit ordering: do not call the full guard on
         * a rejected candidate merely to fill a diagnostic field. */
        bool event=p1277_auto_stage>=5 && p1277_auto_last_reason==8 &&
            p12710_last_subreason==1 &&
            __atomic_load_n(&hakios_p12712_last_ufs_state,__ATOMIC_RELAXED)==10u;
        if(!p150_fast_opt || !p150_fast_budget)mask|=1u;
        if(!event || p1277_auto_state!=P77_READY)mask|=2u;
        if(p1277_auto_fault)mask|=4u;
        if(!mask && !p1273_gate_idle())mask|=8u;
        if(!mask && !p1277_l2_restored())mask|=16u;
        if(!mask && p13_ufs_block_floor())mask|=32u;
        if(!mask && hakios_p124_ufs_busy())mask|=64u;
        if(!mask && hakios_p12713_ufs_untracked())mask|=128u;
        if(!mask && p150_fast_last && now-p150_fast_last<p1274_ticks_ms(10000))mask|=256u;
        if(!mask && clusters[0].sum_now+clusters[1].sum_now>=150u)mask|=512u;
        if(!mask){
            guard=p1277_auto_guard_reason(((now+p1274_ticks_ms(20000))&~(uint64_t)P127_MASK)|P127545_COMPOSITE);
            if(guard)mask|=1024u;
        }
        bool fast=!mask;
        uint64_t io_gen=hakios_p150_ufs_generation();
        if(event){
            p1522_retry_checks++;p1522_retry_deadline=p12710_backoff_until;p1522_retry_gen=io_gen;
            if(fast && p150_fast_io_gen==io_gen && p150_fast_quiet && now>=p150_fast_quiet && now-p150_fast_quiet>p1522_retry_longest)
                p1522_retry_longest=now-p150_fast_quiet;
            if(p150_fast_quiet && (!fast || p150_fast_io_gen!=io_gen)){
                p1522_retry_resets++;
                if(fast)mask|=2048u;
            }
            p1522_retry_mask=mask;p1522_retry_guard=guard;
            for(unsigned i=0;i<12;i++)if(mask&(1u<<i))p1522_retry_hist[i]++;
        }
        if(!fast)p150_fast_quiet=0;
        else if(!p150_fast_quiet || p150_fast_io_gen!=io_gen){
            p150_fast_quiet=now;p150_fast_io_gen=io_gen;
        }
        bool cpu=p152_cpu_opt && p152_cpu_budget &&
            p1277_auto_stage>=5 && p1277_auto_state==P77_READY &&
            p1277_auto_last_reason==8 && p12710_last_subreason==2 &&
            __atomic_load_n(&hakios_p12712_last_ufs_state,__ATOMIC_RELAXED)==0 &&
            !p1277_auto_fault && p1273_gate_idle() && p1277_l2_restored() &&
            !p13_ufs_block_floor() && !hakios_p124_ufs_busy() && !hakios_p12713_ufs_untracked() &&
            clusters[0].sum_now+clusters[1].sum_now<150u &&
            !p1277_auto_guard_reason(((now+p1274_ticks_ms(20000))&~(uint64_t)P127_MASK)|P127545_COMPOSITE);
        if(!cpu)p152_cpu_quiet=0;
        else if(!p152_cpu_quiet)p152_cpu_quiet=now;
        if(p152_cpu_quiet && now-p152_cpu_quiet>=p1274_ticks_ms(5000)){
            p152_cpu_budget--;p152_cpu_count++;p152_cpu_quiet=0;
            p12710_backoff_until=now;p149_retry_quiet=0;p150_fast_quiet=0;
            say("p152-cpu-retry: exact CPU-only rollback, quiet5s remaining=%u; full admission follows scope=ordinary_backoff\n",p152_cpu_budget);
        }else if(fast && p150_fast_quiet && p150_fast_io_gen==io_gen &&
                 now-p150_fast_quiet>=p1274_ticks_ms(p1523_ufs_quiet_ms) &&
                 io_gen==hakios_p150_ufs_generation()){
            p150_fast_budget--;p150_fast_count++;p150_fast_last=now;p150_fast_quiet=0;
            p12710_backoff_until=now;p149_retry_quiet=0;
            say("p150-ufs-retry: restored native write abort; quiet%ums gen=%llu remaining=%u; full admission follows\n",p1523_ufs_quiet_ms,(unsigned long long)io_gen,p150_fast_budget);
        }else{
        if(!candidate)p149_retry_quiet=0;
        else if(!p149_retry_quiet)p149_retry_quiet=now;
        if(!p149_retry_quiet || now-p149_retry_quiet<p1274_ticks_ms(5000))return;
        p149_retry_budget--;p149_retry_count++;p149_retry_quiet=0;
        p12710_backoff_until=now;
        say("p127149-retry: quiet5s restored CPU/UFS transient; remaining=%u; full admission still required\n",p149_retry_budget);
        }
    }
    unsigned mode=p1277_auto_stage<5?p1277_auto_modes[p1277_auto_stage]:
        (coolopt==1?65u:coolopt==2?5u:(p1277_auto_abox_ok && !p143_cpu_only?P127545_COMPOSITE:65u));
    uint64_t hypothetical=((now+p1274_ticks_ms(20000))&~(uint64_t)P127_MASK)|mode;
    if(!p12754_optin() || !p1273_gate_enabled() || p1277_auto_guard_reason(hypothetical) ||
       !p1273_gate_idle() || p13_ufs_block_floor() || hakios_p124_ufs_busy() || !__atomic_load_n(&touch_last,__ATOMIC_ACQUIRE) ||
       clusters[0].sum_now+clusters[1].sum_now>=150u ||
       (P127_FLOOR(mode) && !p127_floor_safe(mode))){
        p1277_auto_quiet=0;return;
    }
    if(coolopt && p1526_cool_retry_used &&
       (!p1277_auto_legacy_idle() || !p1277_l2_restored() || hakios_p12713_ufs_untracked())){
        p1277_auto_quiet=0;return;
    }
    if(coolopt && p1527_cool_native){
        uint64_t gen=hakios_p150_ufs_generation();
        if(gen!=p1527_cool_io_gen){p1527_cool_io_gen=gen;p1277_auto_quiet=0;p1527_cool_gen_resets++;}
    }
    if(!p1277_auto_quiet){p1277_auto_quiet=now;return;}
    if(now-p1277_auto_quiet<p1274_ticks_ms(coolopt && p1526_cool_retry_used && !p1527_cool_native?8000u:3000u))return;
    if(!p1277_auto_table_ok){
        if(!p1277_auto_table()){p1277_auto_fail(1);return;}
        p1277_auto_table_ok=true;p1277_auto_fault_mark=p1273_gate_faults();
    }
    (void)p1277_auto_start(now,mode,p1277_auto_stage>=5);
}
static void p1277_auto_tick(uint64_t now){
    if(!p1279_profile && !p1277_auto_blocks())return;
    if(!lck_mtx_try_lock(&p1277_auto_lock))return;
    uint64_t delta=p12_idle_last && now>=p12_idle_last && now-p12_idle_last<=p1274_ticks_ms(2000)?now-p12_idle_last:0;
    p12_idle_last=now;
    if(hakios_display_requested_on()==0){
        p12_off_ticks+=delta;
        uint64_t lease=__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE);
        bool quiet=p1277_auto_stage>=5 && hakios_p123_input_quiet(now) && hakios_p124_ufs_safe() && !hakios_p124_ufs_busy() && clusters[0].sum_now+clusters[1].sum_now<200u;
        bool active=p1277_auto_state==P77_ACTIVE && lease && __atomic_load_n(&hakios_p127_lease,__ATOMIC_ACQUIRE)==lease;
        if(quiet)p12_eligible_ticks+=delta;
        if(active){p12_active_ticks+=delta;
            if(p13_ufs_block_floor())p13_suspend_ticks+=delta;
            if(clusters[0].cur==598000u && !p13_ufs_block_floor())p13_floor_ticks+=delta;
        }
        if(quiet && active)p12_eligible_active_ticks+=delta;
        /* Nonexclusive observed blockers, no relaxed guard. Measure only
         * while an explicit Auto Idle owner is enabled and not active. */
        if(__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE) && !active){
            p149_admission_ticks+=delta;
            if(now<p12710_backoff_until)p149_backoff_ticks+=delta;
            int b=hakios_exynos_tmu_zone_mc(0),l=hakios_exynos_tmu_zone_mc(1);
            int g=hakios_exynos_tmu_zone_mc(2),bat=hakios_battery_temperature();
            bool invalid=b<0 || l<0 || g<0 || bat<=0;
            bool stale=hakios_exynos_tmu_age_ms()>2000;
            unsigned heat=p143_thermal_mask(b,l,g,bat);
            if(invalid || stale || heat)p149_thermal_ticks+=delta;
            /* Mutually exclusive validity reasons; zone counters overlap. */
            if(invalid)p150_invalid_ticks+=delta;
            else if(stale)p150_stale_ticks+=delta;
            else if(heat){
                p150_hot_ticks+=delta;
                for(unsigned i=0;i<4;i++)if(heat&(1u<<i))p150_zone_ticks[i]+=delta;
            }
            if(hakios_p124_ufs_busy() || !hakios_p124_ufs_safe())p149_ufs_ticks+=delta;
            if(clusters[0].sum_now+clusters[1].sum_now>=150u)p149_cpu_ticks+=delta;
            if(quiet)p149_quiet_ticks+=delta;
        }
    }
    if(p1277_auto_blocks())p1277_auto_tick_locked(now);
    lck_mtx_unlock(&p1277_auto_lock);
}
/* Governor context only; preserve admission -> auto -> gate ordering.
 * No fabricated qualification and no auto-rearm after operator disable. */
static void p1279_auto_admit(void){
    if(!p1279_profile || !__atomic_load_n(&p1279_auto_pending,__ATOMIC_ACQUIRE))return;
    if(!lck_mtx_try_lock(&p1277_admission_lock))return;
    if(!lck_mtx_try_lock(&p1277_auto_lock)){lck_mtx_unlock(&p1277_admission_lock);return;}
    if(__atomic_load_n(&p1279_auto_pending,__ATOMIC_ACQUIRE) && p1277_auto_permission && !p1277_auto_fault && p12754_optin() && p1273_gate_enabled() &&
        !__atomic_load_n(&hakios_p12753_busy,__ATOMIC_ACQUIRE) && p1277_auto_legacy_idle() &&
        !__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE)){
        __atomic_store_n(&p1279_auto_pending,false,__ATOMIC_RELEASE);
        __atomic_store_n(&p1277_auto_enabled,1,__ATOMIC_RELEASE);
        say("p1279-auto: admitted existing same-boot qualification\n");
    }
    lck_mtx_unlock(&p1277_auto_lock);lck_mtx_unlock(&p1277_admission_lock);
}
static int p1277_auto_idle_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(!p1277_auto_permission)return ENODEV;
    P1277_ADMISSION(true,false);
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    __atomic_store_n(&p1279_auto_pending,false,__ATOMIC_RELEASE);
    if(v){
        if(p1277_auto_fault || !p12754_optin() || !p1273_gate_enabled() ||
           __atomic_load_n(&hakios_p12753_busy,__ATOMIC_ACQUIRE)){
            lck_mtx_unlock(&p1277_auto_lock);return EPERM;
        }
        if(!__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE)){
            bool ok=p1277_auto_legacy_idle() && !__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE);
            if(ok)__atomic_store_n(&p1277_auto_enabled,1,__ATOMIC_RELEASE);
            if(!ok){lck_mtx_unlock(&p1277_auto_lock);return EBUSY;}
        }
    }else{
        p1277_burst_cancel(mach_absolute_time());
        p1277_l2_request=0;
        __atomic_store_n(&p1277_auto_enabled,0,__ATOMIC_RELEASE);
        uint64_t lease=__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE);
        if(lease)(void)hakios_p127_stop_owned(lease,12);
        p1277_auto_quiet=0;
    }
    lck_mtx_unlock(&p1277_auto_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_auto_idle,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_auto_idle_sysctl,"I","Rev7 explicit auto-idle owner, 0 stop 1 enable if boot permission");
static int p127143_cpu_only_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    int v=(int)p143_cpu_only;lck_mtx_unlock(&p1277_auto_lock);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    P1277_ADMISSION(true,false);
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    bool ok=p1279_profile && p1277_auto_stage>=5 && p1277_auto_table_ok && !p1277_auto_fault &&
        !__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE) && p1277_auto_state==P77_READY &&
        !p1277_l2_request && !p1277_l2_state && !p12_mfc_request && !p12_mfc_owned &&
        p1277_l2_restored() && p1277_auto_legacy_idle() && hakios_display_requested_on()==1;
    if(ok){p143_cpu_only=(unsigned)v;p1277_auto_quiet=0;p12710_backoff_reset();}
    lck_mtx_unlock(&p1277_auto_lock);return ok?0:EBUSY;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127143_cpu_only,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127143_cpu_only_ctl,"I","Rev14.3 same-boot BASE+LITTLE598 only; stop and restore auto first, no thermal relaxation");
static int p1277_auto_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    char out[320];
    snprintf(out,sizeof(out),"version=1 permission=%u enabled=%u state=%u stage=%u samples=%u retries=%u abox_driver_ok=%u fault=%u last_uv=%u last_mhz=%u last_reason=%u own_lease=%llu live_mode=%u ufs_safe=%u interactive_qualification=0",
        p1277_auto_permission,__atomic_load_n(&p1277_auto_enabled,__ATOMIC_ACQUIRE),
        p1277_auto_state,p1277_auto_stage,p1277_auto_samples,p1277_auto_retries,
        p1277_auto_abox_ok,p1277_auto_fault,p1277_auto_last_uv,p1277_auto_last_mhz,p1277_auto_last_reason,
        (unsigned long long)__atomic_load_n(&p1277_auto_lease,__ATOMIC_ACQUIRE),
        hakios_p127_mode(),hakios_p124_ufs_safe()?1u:0u);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_auto_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_auto_stats_sysctl,"A","Rev7 automatic driver/clock witness, not functional audio or power qualification");

/* Active thermal is a lower-only boost profile. CPU thermal governor,
 * frequency floors, saturated-load response and frame floor stay intact. */
static int p1277_active_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p1277_active_enabled,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    if(v && !p1277_active_permission)return ENODEV;
    P1277_ADMISSION(true,false);
    if(__atomic_load_n(&hakios_p12753_busy,__ATOMIC_ACQUIRE))return EBUSY;
    __atomic_store_n(&p1277_active_enabled,(unsigned)v,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_active,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_active_sysctl,"I","Rev7 lower-only active CPU boost profile; GPU IRQ independently controlled");
/* Permission only at boot; persistent G2 is separate from the short
 * P127542 trial. The renderer retains its context-local fault latch. */
static uint32_t p1277_g2_request;
static bool p12710_g2_allowed(void){
    if(!p1279_profile)return p127542_g2_safe();
    return p12754_optin() && p1277_g2_permission && hakios_display_requested_on()!=0 && !__atomic_load_n(&hakios_p12753_busy,__ATOMIC_ACQUIRE);
}
static int p1277_g2_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=__atomic_load_n(&p1277_g2_request,__ATOMIC_ACQUIRE) && p12710_g2_allowed();
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=1)return EINVAL;
    P1277_ADMISSION(true,false);
    if(v && (!p1277_g2_permission || !p12710_g2_allowed()))return EPERM;
    __atomic_store_n(&p1277_g2_request,(unsigned)v,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_g2,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_g2_sysctl,"I","Rev7 verified G2 context opt-in, active only on safe display-on path");
/* Query only. Conduit may be intercepted by Carbon/EL2. Never claim
 * these results prove EL3 execution or a valid XNU resume path. */
static uint32_t p1277_psci_done,p1277_psci_version,p1277_psci_features;
#if defined(__arm64__) || defined(__aarch64__)
static uint32_t p1277_psci_read(uint32_t id,uint32_t arg){
    /* Whitelist both read-only function IDs even at the helper boundary. */
    if((id!=0x84000000u || arg!=0) && (id!=0x8400000au || arg!=0xc4000001u))return UINT32_MAX;
    register uint64_t x0 __asm__("x0")=id,x1 __asm__("x1")=arg;
    register uint64_t x2 __asm__("x2")=0,x3 __asm__("x3")=0;
    __asm__ volatile("smc #0":"+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3)::
        "x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory");
    return (uint32_t)x0;
}
#endif
static void p1277_psci_query_once(void){
    if(!p1277_psci_permission || __atomic_load_n(&p1277_psci_done,__ATOMIC_ACQUIRE))return;
    uint32_t v=UINT32_MAX,f=UINT32_MAX;
#if defined(__arm64__) || defined(__aarch64__)
    v=p1277_psci_read(0x84000000u,0);
    if((int32_t)v>=0 && (v>>16)>=1)f=p1277_psci_read(0x8400000au,0xc4000001u);
#endif
    p1277_psci_version=v;p1277_psci_features=f;
    __atomic_store_n(&p1277_psci_done,1,__ATOMIC_RELEASE);
    say("p1277-psci: conduit=SMC_EL2_possible version=0x%08x features=0x%08x signed=%d suspend_called=0\n",v,f,(int32_t)f);
}
static int p1277_psci_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    unsigned done=__atomic_load_n(&p1277_psci_done,__ATOMIC_ACQUIRE);
    uint32_t v=done?p1277_psci_version:UINT32_MAX,f=done?p1277_psci_features:UINT32_MAX;
    char out[240];
    snprintf(out,sizeof(out),"version=1 permission=%u done=%u raw_version=0x%08x raw_features=0x%08x signed_features=%d osi=%u extended=%u conduit=SMC_EL2_possible suspend_called=0",
        p1277_psci_permission,done,v,f,(int32_t)f,(int32_t)f>=0?(f&1u):0u,(int32_t)f>=0?((f>>1)&1u):0u);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_psci_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_psci_stats_sysctl,"A","Read-only PSCI capability query; no CPU suspend");
#include "hakios.p1603_little_idle.h"
/* Phase 3A: Automatic read-only PSCI capability probe under c68=1.
 * Whitelists ONLY PSCI_VERSION, PSCI_FEATURES, and PSCI_AFFINITY_INFO64.
 * Never calls CPU_SUSPEND, CPU_OFF, or SYSTEM_SUSPEND. */
static uint32_t p1603_psci_done,p1603_psci_ver,p1603_psci_f_cs,p1603_psci_f_co,p1603_psci_f_ss,p1603_psci_f_sr,p1603_psci_aff_big0;
#if defined(__arm64__) || defined(__aarch64__)
static uint32_t p1603_psci_ro_smc(uint32_t id,uint64_t arg1,uint64_t arg2){
    if(!p1603_psci_ro_allowed(id,arg1,arg2))return UINT32_MAX;
    register uint64_t x0 __asm__("x0")=id,x1 __asm__("x1")=arg1;
    register uint64_t x2 __asm__("x2")=arg2,x3 __asm__("x3")=0;
    __asm__ volatile("smc #0":"+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3)::
        "x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory");
    return (uint32_t)x0;
}
#endif
static __unused void p1603_psci_probe_once(bool enabled){
    if(!enabled || __atomic_load_n(&p1603_psci_done,__ATOMIC_ACQUIRE))return;
    uint32_t ver=UINT32_MAX,f_cs=UINT32_MAX,f_co=UINT32_MAX,f_ss=UINT32_MAX,f_sr=UINT32_MAX,aff=UINT32_MAX;
#if defined(__arm64__) || defined(__aarch64__)
    ver=p1603_psci_ro_smc(P1603_PSCI_VERSION_ID,0,0);
    if((int32_t)ver>=0 && (ver>>16)>=1){
        f_cs=p1603_psci_ro_smc(P1603_PSCI_FEATURES_ID,P1603_PSCI_Q_CPU_SUSPEND64,0);
        f_co=p1603_psci_ro_smc(P1603_PSCI_FEATURES_ID,P1603_PSCI_Q_CPU_OFF,0);
        f_ss=p1603_psci_ro_smc(P1603_PSCI_FEATURES_ID,P1603_PSCI_Q_SYSTEM_SUSPEND64,0);
        f_sr=p1603_psci_ro_smc(P1603_PSCI_FEATURES_ID,P1603_PSCI_Q_STAT_RESIDENCY64,0);
        aff=p1603_psci_ro_smc(P1603_PSCI_AFFINITY_INFO64_ID,P1603_PSCI_MPIDR_BIG0,0);
    }
#endif
    p1603_psci_ver=ver;p1603_psci_f_cs=f_cs;p1603_psci_f_co=f_co;
    p1603_psci_f_ss=f_ss;p1603_psci_f_sr=f_sr;p1603_psci_aff_big0=aff;
    __atomic_store_n(&p1603_psci_done,1u,__ATOMIC_RELEASE);
    say("p1603-psci: conduit=SMC_EL2_possible ver=0x%08x cpu_suspend=0x%08x(signed=%d,osi=%u,ext=%u) cpu_off=0x%08x sys_suspend=0x%08x stat_res=0x%08x aff_big0=0x%08x suspend_called=0\n",
        ver,f_cs,(int32_t)f_cs,(int32_t)f_cs>=0?(f_cs&1u):0u,(int32_t)f_cs>=0?((f_cs>>1)&1u):0u,
        f_co,f_ss,f_sr,aff);
}
static int p1603_psci_probe_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    unsigned done=__atomic_load_n(&p1603_psci_done,__ATOMIC_ACQUIRE);
    uint32_t ver=done?p1603_psci_ver:UINT32_MAX,f_cs=done?p1603_psci_f_cs:UINT32_MAX;
    uint32_t f_co=done?p1603_psci_f_co:UINT32_MAX,f_ss=done?p1603_psci_f_ss:UINT32_MAX;
    uint32_t f_sr=done?p1603_psci_f_sr:UINT32_MAX,aff=done?p1603_psci_aff_big0:UINT32_MAX;
    char out[320];
    snprintf(out,sizeof(out),"version=1 done=%u ver=0x%08x cpu_suspend=0x%08x signed_cs=%d osi=%u ext=%u cpu_off=0x%08x sys_suspend=0x%08x stat_res=0x%08x aff_big0=0x%08x suspend_called=0",
        done,ver,f_cs,(int32_t)f_cs,(int32_t)f_cs>=0?(f_cs&1u):0u,(int32_t)f_cs>=0?((f_cs>>1)&1u):0u,
        f_co,f_ss,f_sr,aff);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1603_psci_probe,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1603_psci_probe_sysctl,"A","P1603 Phase 3A read-only PSCI capability probe; never invokes suspend");
static int p1278_active_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    uint64_t boost_ns=0,burst_ns=0;
    absolutetime_to_nanoseconds(p1277_boost_span(),&boost_ns);
    absolutetime_to_nanoseconds(p1277_burst_span(),&burst_ns);
    unsigned policy=gov_policy;
    bool tail=p12781_profile && p1277_active_now() && policy==2;
    uint32_t lit=p1277_touch_floor(&clusters[0],policy>=2?clusters[0].scion_touch:clusters[0].touch_khz);
    uint32_t big=p1277_touch_floor(&clusters[1],policy>=2?clusters[1].scion_touch:clusters[1].touch_khz);
    uint32_t frame=clusters[1].frame_khz;
    if(policy==2 && p1277_active_now() && __atomic_load_n(&p12_big_frame,__ATOMIC_ACQUIRE) && frame>1066000u)frame=1066000u;
    char out[420];
    snprintf(out,sizeof(out),"version=1 active=%u boost_ms=%llu burst_ms=%llu lit_touch=%u big_touch=%u big_frame=%u g2_request=%u g2_effective=%u policy=%u tail=%u lit_tail=%u big_tail=%u lit_floor=%u big_floor=%u tail_hits=%llu tail_bypass=%llu",
        p1277_active_now()?1u:0u,(unsigned long long)(boost_ns/NSEC_PER_MSEC),(unsigned long long)(burst_ns/NSEC_PER_MSEC),
        lit,big,frame,
        __atomic_load_n(&p1277_g2_request,__ATOMIC_ACQUIRE),
        (__atomic_load_n(&p1277_g2_request,__ATOMIC_ACQUIRE) && p12710_g2_allowed())?1u:0u,
        policy,tail?1u:0u,p12781_tail_target(lit,false,tail,policy,0,0,false,false,false),
        p12781_tail_target(big,true,tail,policy,0,0,false,false,false),
        clusters[0].boost_floor,clusters[1].boost_floor,
        (unsigned long long)__atomic_load_n(&p12781_tail_hits,__ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&p12781_tail_bypass,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1278_active_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1278_active_stats_sysctl,"A","Rev8 active control and raw G2 rollback witness, not context skip proof");
static uint32_t p12_var_sync;
static int p12712_var_sync_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=(int)__atomic_load_n(&p12_var_sync,__ATOMIC_ACQUIRE);int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v!=0 && v!=15 && v!=30)return EINVAL;
    if(v && (!p1279_profile || !hakios_p124_ufs_safe()))return EPERM;
    __atomic_store_n(&p12_var_sync,(uint32_t)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_var_sync,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_var_sync_sysctl,"I","Rev12 OFF flush interval 0 stock5,15,30 seconds; reset-loss window increases");
static int p12712_cpu_policy(__unused struct sysctl_oid *o,void *a,__unused int b,struct sysctl_req *req){
    uint32_t *slot=(uint32_t *)a;int v=(int)__atomic_load_n(slot,__ATOMIC_ACQUIRE);
    int e=sysctl_io_number(req,v,sizeof(v),&v,NULL);if(e || !req->newptr)return e;
    if(v<0 || v>1)return EINVAL;if(v && (!p1279_profile || gov_policy!=2 || !p1277_active_now()))return EPERM;
    __atomic_store_n(slot,(uint32_t)v,__ATOMIC_RELEASE);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_big_touch,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,&p12_big_touch,0,p12712_cpu_policy,"I","Rev12 candidate BIG touch floor1261, not burst ceiling");
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_big_frame,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,&p12_big_frame,0,p12712_cpu_policy,"I","Rev12 candidate BIG frame floor1066");
static int p12712_tail_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[480];size_t used=0;used=snprintf(out,sizeof(out),"version=1 touch=%u frame=%u",__atomic_load_n(&p12_big_touch,__ATOMIC_ACQUIRE),__atomic_load_n(&p12_big_frame,__ATOMIC_ACQUIRE));
    for(unsigned c=0;c<2;c++){
        used+=snprintf(out+used,sizeof(out)-used," c%u=%llu",c,(unsigned long long)__atomic_load_n(&p12_tail_decisions[c],__ATOMIC_RELAXED));
        for(unsigned i=0;i<7;i++)used+=snprintf(out+used,sizeof(out)-used,",%llu",(unsigned long long)__atomic_load_n(&p12_tail_reason[c][i],__ATOMIC_RELAXED));
    }
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_tail_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_tail_stats,"A","Rev12 per cluster decisions,disabled,policy,load,sum,held,moving,late");
static int p12712_idle_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    uint64_t off=0,active=0,eligible=0,both=0;absolutetime_to_nanoseconds(p12_off_ticks,&off);absolutetime_to_nanoseconds(p12_active_ticks,&active);absolutetime_to_nanoseconds(p12_eligible_ticks,&eligible);absolutetime_to_nanoseconds(p12_eligible_active_ticks,&both);
    char out[240];snprintf(out,sizeof(out),"version=1 off_ms=%llu active_ms=%llu quiet_candidate_ms=%llu quiet_active_ms=%llu abort_cpu=%u abort_ufs=%u abort_input=%u abort_thermal=%u",(unsigned long long)(off/NSEC_PER_MSEC),(unsigned long long)(active/NSEC_PER_MSEC),(unsigned long long)(eligible/NSEC_PER_MSEC),(unsigned long long)(both/NSEC_PER_MSEC),p12_abort_cpu,p12_abort_ufs,p12_abort_input,p12_abort_thermal);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
static int p12713_idle_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    uint64_t floor=0,suspend=0;
    absolutetime_to_nanoseconds(p13_floor_ticks,&floor);absolutetime_to_nanoseconds(p13_suspend_ticks,&suspend);
    char out[200];snprintf(out,sizeof(out),"version=1 floor598_ms=%llu suspended_ms=%llu big_off_cap=%u cap_hits=%llu",
        (unsigned long long)(floor/NSEC_PER_MSEC),(unsigned long long)(suspend/NSEC_PER_MSEC),
        __atomic_load_n(&p13_big_off_cap,__ATOMIC_ACQUIRE)/1000u,(unsigned long long)__atomic_load_n(&p13_big_cap_hits,__ATOMIC_RELAXED));
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12713_idle_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12713_idle_stats,"A","Rev13 sampled effective requested LITTLE598 vs suspended and BIG cap decisions");
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12712_idle_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12712_idle_stats,"A","Rev12 sampled idle residency and abort attribution, quiet candidate not full admission");
static int p149_idle_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    uint64_t t[]={p149_admission_ticks,p149_backoff_ticks,p149_thermal_ticks,p149_ufs_ticks,p149_cpu_ticks,p149_quiet_ticks};
    unsigned retries=p149_retry_count;
    lck_mtx_unlock(&p1277_auto_lock);
    for(unsigned i=0;i<6;i++){uint64_t ns=0;absolutetime_to_nanoseconds(t[i],&ns);t[i]=ns/NSEC_PER_MSEC;}
    char out[400];snprintf(out,sizeof(out),"version=1 waiting_ms=%llu backoff_ms=%llu thermal_or_stale_ms=%llu ufs_ms=%llu cpu_ms=%llu quiet_candidate_ms=%llu nonexclusive=1 ufs_hold_available=0 retry_count=%u",
        (unsigned long long)t[0],(unsigned long long)t[1],(unsigned long long)t[2],(unsigned long long)t[3],(unsigned long long)t[4],(unsigned long long)t[5],retries);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127149_idle_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p149_idle_stats,"A","Sampled overlapping blockers to Auto Idle admission");
static int p152_cpu_retry_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    unsigned opt=p152_cpu_opt,budget=p152_cpu_budget,count=p152_cpu_count;
    lck_mtx_unlock(&p1277_auto_lock);
    char out[120];snprintf(out,sizeof(out),"version=1 enabled=%u budget=%u retries=%u quiet_ms=5000 admission_ms=3000",opt,budget,count);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p152_cpu_retry_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p152_cpu_retry_stats,"A","CPU-only stage5 early retry evidence");
static int p1522_retry_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    uint64_t ns=0;absolutetime_to_nanoseconds(p1522_retry_longest,&ns);
    char out[440];
    snprintf(out,sizeof(out),"version=1 checks=%u mask=%u guard=%u resets=%u longest_observed_ms=%llu deadline_ticks=%llu io_gen=%llu hist=%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",
        p1522_retry_checks,p1522_retry_mask,p1522_retry_guard,p1522_retry_resets,(unsigned long long)(ns/NSEC_PER_MSEC),
        (unsigned long long)p1522_retry_deadline,(unsigned long long)p1522_retry_gen,
        p1522_retry_hist[0],p1522_retry_hist[1],p1522_retry_hist[2],p1522_retry_hist[3],p1522_retry_hist[4],p1522_retry_hist[5],p1522_retry_hist[6],p1522_retry_hist[7],p1522_retry_hist[8],p1522_retry_hist[9],p1522_retry_hist[10],p1522_retry_hist[11]);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1522_retry_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1522_retry_stats,"A","Native-write fast re-admission first blocking guard and quiet resets");
static int p150_idle_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    uint64_t t[]={p150_hot_ticks,p150_stale_ticks,p150_invalid_ticks,p150_zone_ticks[0],p150_zone_ticks[1],p150_zone_ticks[2],p150_zone_ticks[3]};
    unsigned enabled=p150_fast_opt,count=p150_fast_count,budget=p150_fast_budget;
    lck_mtx_unlock(&p1277_auto_lock);
    for(unsigned i=0;i<7;i++){uint64_t ns=0;absolutetime_to_nanoseconds(t[i],&ns);t[i]=ns/NSEC_PER_MSEC;}
    char out[400];snprintf(out,sizeof(out),"version=1 fast_enabled=%u fast_count=%u budget=%u hot_ms=%llu stale_ms=%llu invalid_ms=%llu big_hot_ms=%llu little_hot_ms=%llu gpu_hot_ms=%llu battery_hot_ms=%llu zone_overlap=1 ufs_hold_available=0",
        enabled,count,budget,(unsigned long long)t[0],(unsigned long long)t[1],(unsigned long long)t[2],(unsigned long long)t[3],(unsigned long long)t[4],(unsigned long long)t[5],(unsigned long long)t[6]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p150_idle_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p150_idle_stats,"A","Post-restore UFS retry and split thermal admission evidence");
static int p12710_auto_stats_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(!lck_mtx_try_lock(&p1277_auto_lock))return EBUSY;
    char out[220];
    snprintf(out,sizeof(out),"version=1 transient_aborts=%u subreason=%u backoff_s=%u active_samples=%u retries=%u fault=%u",p12710_transient_aborts,p12710_last_subreason,p12710_backoff_s,p12710_active_samples,p1277_auto_retries,p1277_auto_fault);
    lck_mtx_unlock(&p1277_auto_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12710_auto_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12710_auto_stats_sysctl,"A","Rev10 transient and active witness");
static int p12710_revision_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){int v=10;return SYSCTL_OUT(req,&v,sizeof(v));}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p12710_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p12710_revision_sysctl,"I","Rev10 draft ABI");
static int p1279_revision_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=9;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1279_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1279_revision_sysctl,"I","Rev9 autonomous profile ABI");
static int p1278_revision_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=81;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1278_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1278_revision_sysctl,"I","P1278.1 implementation revision (81); legacy audit ABI 6 unchanged");
static int p1277_revision_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=7;return SYSCTL_OUT(req,&v,sizeof(v));
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1277_revision,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1277_revision_sysctl,"I","P1277 implementation revision; audit ABI unchanged");
#endif
