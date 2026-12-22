/* S9 G3D Power Lab: included from hakios.mali.c AFTER the sleep sysctls.
 * All new controls default OFF. No GPU MMIO is accessed by the sampler.
 * No new boot arguments or userland ABI are required.
 */
/* One-shot awake gate; a watchdog-induced power-on is not a job witness. */
static void p1537_gpu_finish_locked(void){
    if(!p1537_gpu_active)return;
    bool lease=p1539_gpu_lease!=0;
    if(lease && p1542_gpu_adaptive)p1542_gpu_present_finish(p1539_gpu_jobs);
    __atomic_store_n(&p1542_gpu_hint,0,__ATOMIC_RELEASE);
    if(lease && !g3d_awake)p1539_gpu_forced=1;
    if(g3d_lab_fault || p1537_gpu_wake_failed || (!g3d_awake && !g3d_power_on()) || !p1272_mmio_ok()){
        p1537_gpu_result=4;p1538_gpu_off_delta=g3d_lab_off_count-p1537_gpu_off0;g3d_lab_trip(7);p1537_gpu_active=0;
        if(lease){p1539_gpu_stop=5;p1539_gpu_end=mach_absolute_time();p1539_gpu_lease=0;}return;
    }
    g3d_lab_gate=2;p9_auto_gpu=1;g3d_sleep=1;
    p1538_gpu_off_delta=g3d_lab_off_count-p1537_gpu_off0;
    p1537_gpu_result=p1537_gpu_job_ok?2u:g3d_lab_off_count==p1537_gpu_off0+1?3u:1u;
    p1537_gpu_active=0;
    if(lease){
        p1539_gpu_off_ns=g3d_lab_off_residency_ns-p1539_gpu_off_ns0;
        p1539_gpu_end=mach_absolute_time();p1539_gpu_lease=0;
    }
}
static bool p1547_gpu_ready_locked(uint64_t now,bool auto_rearm){
    if(p1537_gpu_active || (!auto_rearm && (p1539_gpu_used || p1538_gpu_round>=3 || (p1537_gpu_used && p1537_gpu_result!=2))) || !p9_auto_gpu || g3d_lab_gate!=2 || !g3d_sleep || !gov_on ||
       g3d_lab_fault || p1277_dvs_live || (gov_dvs && !p1606_gpu_dvs_active) || g3d_lab_mv!=950 || !p1272_mmio_ok() ||
       !__atomic_load_n(&p1272_cap_ready,__ATOMIC_ACQUIRE) ||
       hakios_display_requested_on()!=1 || !p1537_gpu_thermal() || !hakios_p123_input_quiet(now) ||
       g3d_lab_idle_ms!=10000 ||
       g3d_lab_age_ms(now,__atomic_load_n(&g3d_last_busy,__ATOMIC_RELAXED))<10000 ||
       g3d_lab_age_ms(now,__atomic_load_n(&gov_frame_last,__ATOMIC_RELAXED))<10000 ||
       __atomic_load_n(&p7_gpu_mode,__ATOMIC_RELAXED))return false;
    lck_mtx_lock(&mali_queue_lock);bool empty=mali_queue_count==0;lck_mtx_unlock(&mali_queue_lock);
    return empty;
}
static bool p1537_gpu_ready_locked(uint64_t now){return p1547_gpu_ready_locked(now,false);}
static int p1537_gpu_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    if(v!=0 && v!=60 && v!=120)return EINVAL;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    if(!v){if(p1539_gpu_lease){lck_mtx_unlock(&mali_job_lock);return EBUSY;}p1537_gpu_finish_locked();e=p1537_gpu_result==4?EIO:0;lck_mtx_unlock(&mali_job_lock);return e;}
    uint64_t now=mach_absolute_time();
    if(!p1537_gpu_ready_locked(now)){
        lck_mtx_unlock(&mali_job_lock);return EBUSY;
    }
    p1537_gpu_used=1;p1538_gpu_round++;p1538_gpu_off_delta=0;p1537_gpu_job_ok=0;p1537_gpu_wake_failed=0;
    p1537_gpu_active=1;p1537_gpu_result=0;p1537_gpu_off0=g3d_lab_off_count;
    clock_interval_to_deadline((unsigned)v*1000u,NSEC_PER_MSEC,&p1537_gpu_until);
    p9_auto_gpu=0;g3d_lab_gate=3;
    lck_mtx_unlock(&mali_job_lock);
    g3d_lab_monitor_start();return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1537_gpu,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1537_gpu_ctl,"I","One awake quiet gate per round, max three only after successful job wake, restores P9 mode2");
static int p1537_gpu_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    unsigned domain=pmu && (rd(pmu,PMU_G3D_STATUS)&G3D_ON)==G3D_ON;
    char out[320];snprintf(out,sizeof(out),"version=1 used=%u active=%u result=%u off_delta=%u job_ok=%u wake_failed=%u mode=%u auto=%u domain=%u safe=%u fault=%u eligible=%u round=%u scope=one_gate",
        p1537_gpu_used,p1537_gpu_active,p1537_gpu_result,p1537_gpu_active?g3d_lab_off_count-p1537_gpu_off0:p1538_gpu_off_delta,p1537_gpu_job_ok,p1537_gpu_wake_failed,
        g3d_lab_gate,p9_auto_gpu,domain,(unsigned)p1272_mmio_ok(),g3d_lab_fault,(unsigned)p1537_gpu_ready_locked(mach_absolute_time()),p1538_gpu_round);
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1537_gpu_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1537_gpu_stats,"A","Exact job wake and verified restoration, not optical evidence");
/* Lease uses the qualified mode3 path; no independent power transition.
 * Every next gate requires an actual completed first job from the prior OFF.
 * Expiry/thermal/display change can restore without a job, counted separately. */
static unsigned p1546_gpu_streak,p1546_gpu_auto;
static unsigned p1547_gpu_sessions,p1547_gpu_gates,p1547_gpu_last_clean,p1547_gpu_stop_mask;
static uint64_t p1547_gpu_spent_ms,p1547_gpu_accounted_end,p1547_gpu_off_ms;
static void p1539_gpu_begin_locked(unsigned v,bool adaptive,uint64_t now){
    p1539_gpu_used=1;p1539_gpu_lease=v;p1539_gpu_limit=v==300?12u:24u;
    p1539_gpu_jobs=p1539_gpu_stop=p1539_gpu_forced=0;
    p1542_gpu_long_streak=p1542_gpu_present_last=0;
    __atomic_store_n(&p1542_gpu_grace,10000,__ATOMIC_RELEASE);
    p1542_gpu_adaptive=adaptive?1u:0u;
    __atomic_store_n(&p1542_gpu_hint,p1542_gpu_adaptive,__ATOMIC_RELEASE);
    p1539_gpu_start=now;p1539_gpu_end=0;p1539_gpu_off_ns=0;p1539_gpu_off_ns0=g3d_lab_off_residency_ns;
    p1537_gpu_used=p1537_gpu_active=1;p1537_gpu_result=p1537_gpu_job_ok=p1537_gpu_wake_failed=0;
    p1537_gpu_off0=g3d_lab_off_count;p1538_gpu_off_delta=0;
    clock_interval_to_deadline(v*1000u,NSEC_PER_MSEC,&p1537_gpu_until);
    p9_auto_gpu=0;g3d_lab_gate=3;
}
static void p1547_gpu_admit_locked(uint64_t now){
    if(p1547_gpu_sessions && !p1537_gpu_active && p1539_gpu_end && p1539_gpu_end!=p1547_gpu_accounted_end){
        uint64_t ns=0;absolutetime_to_nanoseconds(p1539_gpu_end-p1539_gpu_start,&ns);
        p1547_gpu_spent_ms+=(ns+999999u)/1000000u;
        p1547_gpu_gates+=p1538_gpu_off_delta;p1547_gpu_off_ms+=p1539_gpu_off_ns/1000000u;
        unsigned fault_any=g3d_lab_fault || last_failure.count || g3d_lab_wake_failed;
        p1547_gpu_last_clean=p1596_gpu_shadow_profile
            ?p1597_gpu_clean(p1537_gpu_result,p1539_gpu_stop,fault_any,p1537_gpu_wake_failed,
                p1539_gpu_forced,p1538_gpu_off_delta,p1539_gpu_jobs)
            :p1547_gpu_clean(p1537_gpu_result,fault_any,p1537_gpu_wake_failed,
                p1539_gpu_forced,p1538_gpu_off_delta,p1539_gpu_jobs);
        p1547_gpu_accounted_end=p1539_gpu_end;p1546_gpu_streak=0;
        say("p1547-gpu-close: sessions=%u stop=%u mask=%u clean=%u spent_ms=%llu gates=%u off_ms=%llu\n",
            p1547_gpu_sessions,p1539_gpu_stop,p1547_gpu_stop_mask,p1547_gpu_last_clean,
            (unsigned long long)p1547_gpu_spent_ms,p1547_gpu_gates,(unsigned long long)p1547_gpu_off_ms);
    }
    if(p1537_gpu_active || last_failure.count || g3d_lab_wake_failed || g3d_lab_fault ||
       (!p1547_gpu_sessions && (p1537_gpu_used || p1539_gpu_used)))return;
    uint64_t since=p1547_gpu_accounted_end?g3d_lab_age_ms(now,p1547_gpu_accounted_end):0;
    unsigned seconds=p1596_gpu_shadow_profile
        ?p1597_gpu_plan(p1547_gpu_spent_ms,p1547_gpu_gates,p1547_gpu_sessions,p1539_gpu_stop,p1547_gpu_last_clean,since)
        :p1547_gpu_plan(p1547_gpu_spent_ms,p1547_gpu_gates,p1547_gpu_sessions,p1539_gpu_stop,p1547_gpu_last_clean,since);
    bool ready=seconds && hakios_p1546_ready() && hakios_p152_ready() &&
        __atomic_load_n(&g3d_lab_monitor_started,__ATOMIC_ACQUIRE) &&
        p1547_gpu_ready_locked(now,p1547_gpu_sessions!=0);
    p1546_gpu_streak=p1546_quiet_step(p1546_gpu_streak,ready);
    if(p1546_gpu_streak==2){
        p1546_gpu_auto=1;p1547_gpu_sessions++;p1547_gpu_stop_mask=0;
        p1547_gpu_ticket_base=p1547_gpu_gates;
        p1539_gpu_begin_locked(seconds,true,now);
        p1542_gpu_present_last=p1547_gpu_ticket_base;
        if(p1596_gpu_shadow_profile)p1539_gpu_limit=p1597_gpu_gate_limit(p1547_gpu_gates);
        else p1539_gpu_limit=P1547_GPU_MAX_GATES-p1547_gpu_gates;
        say("p1547-gpu-auto: session=%u seconds=%u gates=%u spent_ms=%llu scope=remaining_boot_budget\n",
            p1547_gpu_sessions,seconds,p1539_gpu_limit,(unsigned long long)p1547_gpu_spent_ms);
    }
}
extern uint64_t HakiosMaliP1547Madvise(void);
extern uint64_t HakiosMaliP1550Param(void);
extern uint64_t HakiosMaliP1550Compact(void);
static int p1550_mali_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[192];snprintf(out,sizeof(out),"version=1 enabled=%u param_unlocked=%llu compact_madvise=%llu scope=immutable_or_noop_not_bo_lifetime",
        hakios_p1550_enabled(),(unsigned long long)HakiosMaliP1550Param(),(unsigned long long)HakiosMaliP1550Compact());
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1550_mali_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1550_mali_stats,"A","Immutable and no-op request fast paths");
extern uint64_t HakiosMaliP1573BO(unsigned i);
static int p1573_bo_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[768];snprintf(out,sizeof(out),"version=1 requests=%llu profile=%llu batch=%llu bytes=%llu lt64k=%llu lt1m=%llu ge1m=%llu alloc_fail=%llu newbuf_fail=%llu success=%llu segments=%llu pages=%llu alloc_us=%llu va_us=%llu map_us=%llu publish_us=%llu batch_done=%llu batch_segments=%llu batch_pages=%llu trace_rows=%llu scope=relaxed_cumulative",
        (unsigned long long)HakiosMaliP1573BO(0),
        (unsigned long long)HakiosMaliP1573BO(1),
        (unsigned long long)HakiosMaliP1573BO(2),
        (unsigned long long)HakiosMaliP1573BO(3),
        (unsigned long long)HakiosMaliP1573BO(4),
        (unsigned long long)HakiosMaliP1573BO(5),
        (unsigned long long)HakiosMaliP1573BO(6),
        (unsigned long long)HakiosMaliP1573BO(7),
        (unsigned long long)HakiosMaliP1573BO(8),
        (unsigned long long)HakiosMaliP1573BO(9),
        (unsigned long long)HakiosMaliP1573BO(10),
        (unsigned long long)HakiosMaliP1573BO(11),
        (unsigned long long)HakiosMaliP1573BO(12),
        (unsigned long long)HakiosMaliP1573BO(13),
        (unsigned long long)HakiosMaliP1573BO(14),
        (unsigned long long)HakiosMaliP1573BO(15),
        (unsigned long long)HakiosMaliP1573BO(16),
        (unsigned long long)HakiosMaliP1573BO(17),
        (unsigned long long)HakiosMaliP1573BO(18),
        (unsigned long long)HakiosMaliP1573BO(19));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1573_bo_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1573_bo_stats,"A","P1573 cumulative Mali evidence");
extern uint64_t HakiosMaliP1573Close(unsigned i);
static int p1573_close_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[768];snprintf(out,sizeof(out),"version=1 calls=%llu lock1_us=%llu timeouts=%llu wait_us=%llu lock2_us=%llu free_us=%llu reap_us=%llu scope=relaxed_cumulative",
        (unsigned long long)HakiosMaliP1573Close(0),
        (unsigned long long)HakiosMaliP1573Close(1),
        (unsigned long long)HakiosMaliP1573Close(2),
        (unsigned long long)HakiosMaliP1573Close(3),
        (unsigned long long)HakiosMaliP1573Close(4),
        (unsigned long long)HakiosMaliP1573Close(5),
        (unsigned long long)HakiosMaliP1573Close(6));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1573_close_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1573_close_stats,"A","P1573 cumulative Mali evidence");
extern uint64_t HakiosMaliP1580Close(unsigned bin,unsigned slot);
static int p1580_close_sizes(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[512];size_t used=0;
    int n=snprintf(out,sizeof(out),"version=1 scope=count_bytes_unmap_us_release_us_private_pages");
    if(n<0 || (size_t)n>=sizeof(out))return EINVAL;
    used=(size_t)n;
    const char *names[3]={"lt64k","lt1m","ge1m"};
    for(unsigned bin=0;bin<3;bin++){
        n=snprintf(out+used,sizeof(out)-used," %s=%llu/%llu/%llu/%llu/%llu",names[bin],
          (unsigned long long)HakiosMaliP1580Close(bin,0),(unsigned long long)HakiosMaliP1580Close(bin,1),
          (unsigned long long)HakiosMaliP1580Close(bin,2),(unsigned long long)HakiosMaliP1580Close(bin,3),
          (unsigned long long)HakiosMaliP1580Close(bin,4));
        if(n<0 || (size_t)n>=sizeof(out)-used)return EINVAL;
        used+=(size_t)n;
    }
    return SYSCTL_OUT(req,out,used+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1580_close_sizes,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1580_close_sizes,"A","P1580 BO disposition by size");
extern uint64_t HakiosMaliP1574Lifetime(unsigned i);
static int p1574_lifetime_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[768];snprintf(out,sizeof(out),"version=1 dispose_calls=%llu unmap_fail=%llu unmap_us=%llu private_done=%llu private_pages=%llu private_flushes=%llu complete_us=%llu release_us=%llu surface_us=%llu disposed=%llu alloc_small_us=%llu alloc_mid_us=%llu alloc_large_us=%llu alloc_small_bytes=%llu alloc_mid_bytes=%llu alloc_large_bytes=%llu alloc_success=%llu alloc_large_success=%llu scope=relaxed_cumulative",
        (unsigned long long)HakiosMaliP1574Lifetime(0),
        (unsigned long long)HakiosMaliP1574Lifetime(1),
        (unsigned long long)HakiosMaliP1574Lifetime(2),
        (unsigned long long)HakiosMaliP1574Lifetime(3),
        (unsigned long long)HakiosMaliP1574Lifetime(4),
        (unsigned long long)HakiosMaliP1574Lifetime(5),
        (unsigned long long)HakiosMaliP1574Lifetime(6),
        (unsigned long long)HakiosMaliP1574Lifetime(7),
        (unsigned long long)HakiosMaliP1574Lifetime(8),
        (unsigned long long)HakiosMaliP1574Lifetime(9),
        (unsigned long long)HakiosMaliP1574Lifetime(10),
        (unsigned long long)HakiosMaliP1574Lifetime(11),
        (unsigned long long)HakiosMaliP1574Lifetime(12),
        (unsigned long long)HakiosMaliP1574Lifetime(13),
        (unsigned long long)HakiosMaliP1574Lifetime(14),
        (unsigned long long)HakiosMaliP1574Lifetime(15),
        (unsigned long long)HakiosMaliP1574Lifetime(16),
        (unsigned long long)HakiosMaliP1574Lifetime(17));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1574_lifetime_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1574_lifetime_stats,"A","P1574 BO lifetime split");
extern uint64_t HakiosMaliP1575Hot(unsigned i);
extern uint64_t hakios_p1575_profile_evidence(unsigned i);
static int p1575_hot_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[896];snprintf(out,sizeof(out),"version=1 ready=%llu profile=%llu init_parse_ns=%llu create_gate_calls=%llu create_gate_ns=%llu close_gate_calls=%llu close_gate_ns=%llu dispose_gate_calls=%llu dispose_gate_ns=%llu reclaim_calls=%llu reclaim_us=%llu dispose_calls=%llu dispose_us=%llu deferred=%llu create_calls=%llu create_total_us=%llu close_calls=%llu close_total_us=%llu scope=immutable_profile_not_live_safety",
        (unsigned long long)hakios_p1575_profile_evidence(0),
        (unsigned long long)hakios_p1575_profile_evidence(1),
        (unsigned long long)hakios_p1575_profile_evidence(2),
        (unsigned long long)HakiosMaliP1575Hot(0),
        (unsigned long long)HakiosMaliP1575Hot(1),
        (unsigned long long)HakiosMaliP1575Hot(2),
        (unsigned long long)HakiosMaliP1575Hot(3),
        (unsigned long long)HakiosMaliP1575Hot(4),
        (unsigned long long)HakiosMaliP1575Hot(5),
        (unsigned long long)HakiosMaliP1575Hot(6),
        (unsigned long long)HakiosMaliP1575Hot(7),
        (unsigned long long)HakiosMaliP1575Hot(8),
        (unsigned long long)HakiosMaliP1575Hot(9),
        (unsigned long long)HakiosMaliP1575Hot(10),
        (unsigned long long)HakiosMaliP1575Hot(11),
        (unsigned long long)HakiosMaliP1575Hot(12),
        (unsigned long long)HakiosMaliP1575Hot(13),
        (unsigned long long)HakiosMaliP1575Hot(14));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1575_hot_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1575_hot_stats,"A","P1575 cached boot predicate and hot path split");
extern uint64_t hakios_p1576_map_evidence(unsigned i);
extern uint64_t hakios_p1585_pmap_read(unsigned i);
extern uint64_t HakiosMaliP1585Age(unsigned i);
static int p1585_pmap_wc(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[8];for(unsigned i=0;i<8;i++)v[i]=hakios_p1585_pmap_read(i);
    char out[384];snprintf(out,sizeof(out),"version=1 samples=%llu changed=%llu lock_ticks=%llu update_ticks=%llu unlock_ticks=%llu sync_ticks=%llu total_ticks=%llu candidates=%llu scope=scalar_nonmonitor_wc_every256",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1585_pmap_wc,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1585_pmap_wc,"A","P1585 sampled scalar WC cache change");
static int p1585_reclaim_age(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[8];for(unsigned i=0;i<8;i++)v[i]=HakiosMaliP1585Age(i);
    char out[384];snprintf(out,sizeof(out),"version=1 small_count=%llu small_ticks=%llu small_max=%llu small_ge1s=%llu medium_count=%llu medium_ticks=%llu medium_max=%llu medium_ge1s=%llu scope=busy_enqueue_to_successful_dispose",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1585_reclaim_age,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1585_reclaim_age,"A","P1585 successful deferred retirement age");
extern uint64_t hakios_p1584_ref_read(unsigned i);
extern uint64_t hakios_p1584_vm_read(unsigned i);
extern uint64_t HakiosMaliP1584Reclaim(unsigned i);
static int p1584_ref(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[9];for(unsigned i=0;i<9;i++)v[i]=hakios_p1584_ref_read(i);
    char out[480];snprintf(out,sizeof(out),"version=1 count=%llu fail=%llu entry_calls=%llu entry_bytes=%llu ref_alloc_ticks=%llu named_ticks=%llu adjust_ticks=%llu grow_ticks=%llu total_ticks=%llu scope=first32_generic_32m_reference",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7],(unsigned long long)v[8]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1584_ref,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1584_ref,"A","P1584 named memory reference stages");
static int p1584_vm_entry(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[8];for(unsigned i=0;i<8;i++)v[i]=hakios_p1584_vm_read(i);
    char out[480];snprintf(out,sizeof(out),"version=1 success=%llu extract_ticks=%llu object_ticks=%llu change_ticks=%llu entry_alloc_ticks=%llu total_ticks=%llu changed=%llu extract_fail=%llu scope=first32_kernel_pmap_32m_normal_return",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1584_vm_entry,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1584_vm_entry,"A","P1584 VM entry extract and cache mode timings");
static int p1584_reclaim(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[256];snprintf(out,sizeof(out),"version=1 attempts=%llu busy_deferred=%llu not_busy=%llu busy_reaped=%llu scope=private_retired_64k_256k_shared_budget",
      (unsigned long long)HakiosMaliP1584Reclaim(0),(unsigned long long)HakiosMaliP1584Reclaim(1),(unsigned long long)HakiosMaliP1584Reclaim(2),(unsigned long long)HakiosMaliP1584Reclaim(3));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1584_reclaim,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1584_reclaim,"A","P1584 medium BO deferred retirement");
static int p1584_medium_unmap(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[10];for(unsigned i=0;i<10;i++)v[i]=__atomic_load_n(&p1584_unmap_ticks[i],__ATOMIC_RELAXED);
    char out[384];snprintf(out,sizeof(out),"version=1 count=%llu fail=%llu on=%llu off=%llu job_wait_ticks=%llu mmu_wait_ticks=%llu pte_ticks=%llu as0_ticks=%llu total_ticks=%llu max_ticks=%llu scope=first128_medium_private_relaxed",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7],(unsigned long long)v[8],(unsigned long long)v[9]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1584_medium_unmap,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1584_medium_unmap,"A","P1584 medium private unmap timing");
extern uint64_t hakios_p1583_iomd_read(unsigned i);
extern uint64_t HakiosMaliP1583Reclaim(unsigned i);
static int p1583_iomd(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[10];for(unsigned i=0;i<10;i++)v[i]=hakios_p1583_iomd_read(i);
    char out[512];snprintf(out,sizeof(out),"version=1 init_count=%llu init_fail=%llu entries_ticks=%llu reference_ticks=%llu prepare_ticks=%llu init_total_ticks=%llu prep_count=%llu prep_fail=%llu wire_ticks=%llu prep_total_ticks=%llu scope=first32_each_generic_32m_persistent_auto",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7],(unsigned long long)v[8],(unsigned long long)v[9]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1583_iomd,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1583_iomd,"A","P1583 bounded descriptor and wire phases");
static int p1583_reclaim(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[256];snprintf(out,sizeof(out),"version=1 attempts=%llu busy_deferred=%llu not_busy=%llu busy_reaped=%llu scope=small_private_retired_queue_due",
      (unsigned long long)HakiosMaliP1583Reclaim(0),(unsigned long long)HakiosMaliP1583Reclaim(1),(unsigned long long)HakiosMaliP1583Reclaim(2),(unsigned long long)HakiosMaliP1583Reclaim(3));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1583_reclaim,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1583_reclaim,"A","P1583 try-lock deferred retirement");
static int p1583_submit(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[7];for(unsigned i=0;i<7;i++)v[i]=__atomic_load_n(&p1583_submit_ticks[i],__ATOMIC_RELAXED);
    char out[320];snprintf(out,sizeof(out),"version=1 count=%llu fail=%llu wake_ticks=%llu setup_ticks=%llu wait_ticks=%llu finish_ticks=%llu total_ticks=%llu scope=normal_return_observed_job_hold",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1583_submit,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1583_submit,"A","P1583 serialized submit timings");
static int p1586_gpu_wait(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[256];snprintf(out,sizeof(out),"version=1 acquire_count=%llu acquire_ticks=%llu irq_recheck=%llu irq_blocks=%llu scope=submit_acquire_and_irq_arm_before_recheck",
      (unsigned long long)__atomic_load_n(&p1586_submit_acquire_count,__ATOMIC_RELAXED),
      (unsigned long long)__atomic_load_n(&p1586_submit_acquire_ticks,__ATOMIC_RELAXED),
      (unsigned long long)__atomic_load_n(&p1586_irq_arm_recheck,__ATOMIC_RELAXED),
      (unsigned long long)__atomic_load_n(&p1586_irq_blocks,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1586_gpu_wait,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1586_gpu_wait,"A","P1586 submit acquire and IRQ recheck");
extern uint64_t hakios_p1582_iobmd_read(unsigned i);
static int p1582_iobmd(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[8];for(unsigned i=0;i<8;i++)v[i]=hakios_p1582_iobmd_read(i);
    char out[384];snprintf(out,sizeof(out),"version=1 count=%llu success=%llu fail=%llu alloc_ticks=%llu prefetch_ticks=%llu descriptor_ticks=%llu dma_ticks=%llu total_ticks=%llu scope=first32_exact_32m_shared_wc_not_caller",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1582_iobmd,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1582_iobmd,"A","P1582 exact wired buffer allocation stages");
static int p1587_iobmd(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[768];int n=snprintf(out,sizeof(out),"version=1 scope=first4_exact_32m_valid_success_alloc_prefetch_descriptor_dma_total");
    if(n<0 || (size_t)n>=sizeof(out))return EINVAL;
    size_t used=(size_t)n;
    for(unsigned row=0;row<4;row++){
        uint64_t v[7]={0};v[0]=hakios_p1582_iobmd_read(8+7*row);
        if(v[0])for(unsigned i=1;i<7;i++)v[i]=hakios_p1582_iobmd_read(8+7*row+i);
        n=snprintf(out+used,sizeof(out)-used," r%u=%llu/%llu/%llu/%llu/%llu/%llu/%llu",row,
            (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6]);
        if(n<0 || (size_t)n>=sizeof(out)-used)return EINVAL;
        used+=(size_t)n;
    }
    return SYSCTL_OUT(req,out,used+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1587_iobmd,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1587_iobmd,"A","P1587 individual backing allocation samples");
static int p1582_job_lock(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[768];int n=snprintf(out,sizeof(out),"version=1 scope=hold_count_ticks_max_wait_count_ticks_sampled_not_causal");
    if(n<0 || (size_t)n>=sizeof(out))return EINVAL;
    size_t used=(size_t)n;
    const char *names[P1582_JOB_CLASSES]={"unknown","submit","gov","gate","unmap","legacy","mapped"};
    for(unsigned i=0;i<P1582_JOB_CLASSES;i++){
        n=snprintf(out+used,sizeof(out)-used," %s=%llu/%llu/%llu/%llu/%llu",names[i],
          (unsigned long long)__atomic_load_n(&p1582_job_hold[i][0],__ATOMIC_RELAXED),
          (unsigned long long)__atomic_load_n(&p1582_job_hold[i][1],__ATOMIC_RELAXED),
          (unsigned long long)__atomic_load_n(&p1582_job_hold[i][2],__ATOMIC_RELAXED),
          (unsigned long long)__atomic_load_n(&p1582_job_wait[i][0],__ATOMIC_RELAXED),
          (unsigned long long)__atomic_load_n(&p1582_job_wait[i][1],__ATOMIC_RELAXED));
        if(n<0 || (size_t)n>=sizeof(out)-used)return EINVAL;
        used+=(size_t)n;
    }
    return SYSCTL_OUT(req,out,used+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1582_job_lock,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1582_job_lock,"A","P1582 bounded job lock holder timings and pre-wait samples");
static int p1581_small_unmap(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v[10];for(unsigned i=0;i<10;i++)v[i]=__atomic_load_n(&p1581_unmap_ticks[i],__ATOMIC_RELAXED);
    char out[384];snprintf(out,sizeof(out),"version=1 count=%llu fail=%llu on=%llu off=%llu job_wait_ticks=%llu mmu_wait_ticks=%llu pte_ticks=%llu as0_ticks=%llu total_ticks=%llu max_ticks=%llu scope=first128_small_private_relaxed",
      (unsigned long long)v[0],(unsigned long long)v[1],(unsigned long long)v[2],(unsigned long long)v[3],(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7],(unsigned long long)v[8],(unsigned long long)v[9]);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1581_small_unmap,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1581_small_unmap,"A","P1581 bounded small private unmap timings");
static int p1576_map_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[256];snprintf(out,sizeof(out),"version=1 calls=%llu pages=%llu flushes=%llu fail=%llu scope=private_unpublished_leaf_spans",
        (unsigned long long)hakios_p1576_map_evidence(0),(unsigned long long)hakios_p1576_map_evidence(1),
        (unsigned long long)hakios_p1576_map_evidence(2),(unsigned long long)hakios_p1576_map_evidence(3));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1576_map_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1576_map_stats,"A","P1576 private PTE map flush spans");
static int p1547_gpu_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    char out[380];snprintf(out,sizeof(out),"version=1 enabled=%u sessions=%u closed_ms=%llu closed_gates=%u closed_off_ms=%llu last_clean=%u stop=%u stop_mask=%u active=%u job_fail_boot=%u wake_fail_boot=%u madvise_unlocked=%llu scope=closed_auto_leases",
        hakios_p1547_enabled(),p1547_gpu_sessions,(unsigned long long)p1547_gpu_spent_ms,p1547_gpu_gates,(unsigned long long)p1547_gpu_off_ms,
        p1547_gpu_last_clean,p1539_gpu_stop,p1547_gpu_stop_mask,p1537_gpu_active,last_failure.count,g3d_lab_wake_failed,
        (unsigned long long)HakiosMaliP1547Madvise());
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1547_gpu_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1547_gpu_stats,"A","Bounded automatic lease lifecycle");
static void p1546_gpu_admit_locked(uint64_t now){
    if(hakios_p1547_enabled()){p1547_gpu_admit_locked(now);return;}
    if(!hakios_p1546_enabled() || p1537_gpu_used || p1539_gpu_used)return;
    bool ready=hakios_p1546_ready() && hakios_p152_ready() &&
        __atomic_load_n(&g3d_lab_monitor_started,__ATOMIC_ACQUIRE) && p1537_gpu_ready_locked(now);
    p1546_gpu_streak=p1546_quiet_step(p1546_gpu_streak,ready);
    if(p1546_gpu_streak==2){
        p1546_gpu_auto=1;
        p1539_gpu_begin_locked(600,true,now);
        say("p1546-gpu-auto: admitted seconds=600 gates=24 grace=10000 scope=once_per_boot\n");
    }
}
static int p1546_gpu_auto_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    char out[160];snprintf(out,sizeof(out),"version=1 enabled=%u ready=%u streak=%u admitted=%u used=%u active=%u",
        hakios_p1546_enabled(),hakios_p1546_ready(),p1546_gpu_streak,p1546_gpu_auto,p1539_gpu_used,p1537_gpu_active);
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1546_gpu_auto_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1546_gpu_auto_stats,"A","One automatic bounded GPU adaptive lease");
static int p1539_gpu_ctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    int v=0,e=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(e || !req->newptr)return e;
    bool adaptive=v==601;
    if(adaptive)v=600; /* encoded opt-in; exactly the existing 600s/24-gate budget */
    if(v!=0 && v!=300 && v!=600)return EINVAL;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    if(!v){
        if(p1537_gpu_active && !p1539_gpu_lease){lck_mtx_unlock(&mali_job_lock);return EBUSY;}
        if(p1539_gpu_lease){p1539_gpu_stop=6;p1537_gpu_finish_locked();}
        e=p1537_gpu_result==4?EIO:0;lck_mtx_unlock(&mali_job_lock);return e;
    }
    uint64_t now=mach_absolute_time();
    if(p1537_gpu_used || !p1537_gpu_ready_locked(now) || !__atomic_load_n(&g3d_lab_monitor_started,__ATOMIC_ACQUIRE)){
        lck_mtx_unlock(&mali_job_lock);return EBUSY;
    }
    p1539_gpu_begin_locked((unsigned)v,adaptive,now);
    lck_mtx_unlock(&mali_job_lock);return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1539_gpu_lease,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1539_gpu_ctl,"I","One bounded 300/600s awake lease, 12/24 gates; 601 selects adaptive 600s, zero restores");
static int p1539_gpu_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    uint64_t now=mach_absolute_time(),elapsed=0,remain=0,off=p1539_gpu_off_ns;
    if(p1539_gpu_used && p1539_gpu_start)absolutetime_to_nanoseconds((p1539_gpu_lease?now:p1539_gpu_end)-p1539_gpu_start,&elapsed);
    if(p1539_gpu_lease){
        off=g3d_lab_off_residency_ns-p1539_gpu_off_ns0;
        if(!g3d_awake && g3d_off_at && now>=g3d_off_at){uint64_t ns=0;absolutetime_to_nanoseconds(now-g3d_off_at,&ns);off+=ns;}
        if(now<p1537_gpu_until)absolutetime_to_nanoseconds(p1537_gpu_until-now,&remain);
    }
    unsigned domain=pmu && (rd(pmu,PMU_G3D_STATUS)&G3D_ON)==G3D_ON;
    char out[384];snprintf(out,sizeof(out),"version=1 used=%u active=%u stop=%u gates=%u jobs=%u limit=%u forced=%u elapsed_ms=%llu remaining_ms=%llu off_ms=%llu mode=%u auto=%u domain=%u safe=%u fault=%u wake_failed=%u scope=physical_gate_first_job",
        p1539_gpu_used,(unsigned)(p1539_gpu_lease!=0),p1539_gpu_stop,p1539_gpu_used?(p1539_gpu_lease?g3d_lab_off_count-p1537_gpu_off0:p1538_gpu_off_delta):0,
        p1539_gpu_jobs,p1539_gpu_limit,p1539_gpu_forced,(unsigned long long)(elapsed/1000000),(unsigned long long)(remain/1000000),(unsigned long long)(off/1000000),
        g3d_lab_gate,p9_auto_gpu,domain,(unsigned)p1272_mmio_ok(),g3d_lab_fault,p1537_gpu_wake_failed);
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1539_gpu_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1539_gpu_stats,"A","Lease residency and actual first job completions, forced close separate");
static int p1542_gpu_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    char out[256];snprintf(out,sizeof(out),"version=1 adaptive=%u active=%u grace_ms=%u streak=%u jobs=%u present_closed=%u scope=bounded_grace_not_scanout",
        p1542_gpu_adaptive,(unsigned)(p1539_gpu_lease!=0),p1542_gpu_grace,p1542_gpu_long_streak,p1539_gpu_jobs,p1542_gpu_present_last-p1547_gpu_ticket_base);
    lck_mtx_unlock(&mali_job_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1542_gpu_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1542_gpu_stats,"A","Adaptive grace and closed notification tickets");
static void
g3d_lab_mon(__unused void *arg, __unused wait_result_t why)
{
	for (;;) {
		uint64_t deadline, up_ns, now, off_ns = 0, off_total_ns, wake_us;
		uint32_t status, pll, mux, mode, phase, mv, fault, clocks, rail_probe, off_count;
		uint32_t wakes, wake_failed, shadow, denied, jobs, rail_good, rail_mv;
		uint32_t busy_cnt, gpu_safe, tz_ok, awake_state, ctrl = 0;
		int32_t temp_mc;

		/* Timed kernel sleep, NOT delay(): do not burn a CPU spinning. */
		lck_mtx_lock(&mali_queue_lock);
		clock_interval_to_deadline(5000, NSEC_PER_MSEC, &deadline);
		(void)lck_mtx_sleep_deadline(&mali_queue_lock, LCK_SLEEP_DEFAULT,
		    (event_t)&g3d_lab_monitor_started, THREAD_UNINT, deadline);
		lck_mtx_unlock(&mali_queue_lock);
		/* P5 reuses this independent 5s worker across DISPLAY OFF.
		 * Only PMU/CMU (outside G3D) are read; never touch GPU MMIO. */
		if (!g3d_lab_gate && g3d_lab_mv == 950 && !g3d_lab_rail_probe &&
		    !g3d_lab_fault && !g3d_lab_phase && !__atomic_load_n(&p68_mode,__ATOMIC_RELAXED) &&
		    !__atomic_load_n(&p5_mode,__ATOMIC_RELAXED) &&
		    !__atomic_load_n(&p7_gpu_mode,__ATOMIC_RELAXED))
			continue;
		if (pmu == 0 || cmu_g3d == 0)
			continue;

		lck_mtx_lock(&mali_job_lock);
		now = mach_absolute_time();
		/* P7 only: auto-expire any real long-quiet gate started during a
		 * connected serial A/B. This remains live if the host unplugs. */
		if(p1537_gpu_active){
            if(p1539_gpu_lease){
                unsigned why=0,stop_mask=(hakios_display_requested_on()!=1?1u:0u)|p1547_gpu_thermal_mask();
                if(p1537_gpu_wake_failed || g3d_lab_fault || g3d_lab_gate!=3 ||
                   (hakios_p1547_enabled() && (last_failure.count || g3d_lab_wake_failed)))why=5;
                else if(stop_mask){
                    why=3;
                    if(hakios_p1547_enabled())p1547_gpu_stop_mask=stop_mask;
                }
                else if(g3d_awake && g3d_lab_off_count-p1537_gpu_off0!=p1539_gpu_jobs)why=4;
                else if(p1539_gpu_jobs>=p1539_gpu_limit)why=2;
                else if(now>=p1537_gpu_until)why=1;
                if(why){p1539_gpu_stop=why;p1537_gpu_finish_locked();}
            }else if(now>=p1537_gpu_until || p1537_gpu_job_ok || p1537_gpu_wake_failed || g3d_lab_fault || g3d_lab_gate!=3 || hakios_display_requested_on()!=1 || !p1537_gpu_thermal())p1537_gpu_finish_locked();
        }
        p1546_gpu_admit_locked(now);
		p7_gpu_gate_watchdog(now);
		absolutetime_to_nanoseconds(now, &up_ns);
		status = rd(pmu, PMU_G3D_STATUS);
		pll = rd(cmu_g3d, PLL_CON0);
		mux = rd(cmu_g3d, MUX_G3D_USER);
		mode = g3d_lab_gate;
		phase = g3d_lab_phase;
		mv = (p1606_gpu_dvs_active && g3d_awake && gov_level < GOV_LEVELS) ?
		    (300u + (uint32_t)gov_vsel(gov_level) * 25u / 4u) : g3d_lab_mv;
		fault = g3d_lab_fault;
		gpu_safe = g3d_lab_gpu_safe ? 1u : 0u;
		awake_state = g3d_awake ? 1u : 0u; /* driver hint, separate from PMU status */
		tz_ok = g3d_lab_protection_ok ? 1u : 0u;
		clocks = ((status & G3D_ON) == G3D_ON && (pll & PLL_ENABLE) &&
		    gov_level < GOV_LEVELS) ? g3d_rates[gov_level].mhz : 0;
		off_count = g3d_lab_off_count;
		wakes = g3d_lab_wake_count;
		wake_failed = g3d_lab_wake_failed;
		shadow = g3d_lab_shadow_count;
		denied = g3d_lab_denied_count;
		jobs = g3d_lab_job_faults;
		wake_us = g3d_lab_last_wake_us;
		if (g3d_off_at != 0 && !g3d_awake) {
			absolutetime_to_nanoseconds(now >= g3d_off_at ? now - g3d_off_at : 0, &off_ns);
		}
		off_total_ns = g3d_lab_off_residency_ns + off_ns;
		rail_probe = g3d_lab_rail_probe;
		if (rail_probe && acpm_ok &&
		    (g3d_lab_last_rail_at == 0 || g3d_lab_age_ms(now, g3d_lab_last_rail_at) >= 30000)) {
			uint8_t c = 0, v = 0;
			const int e1 = hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, B6CTRL, &c);
			const int e2 = e1 == 0 ? hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, B6OUT, &v) : e1;
			g3d_lab_last_rail_at = now;
			g3d_lab_rail_valid = e2 == 0;
			if (g3d_lab_rail_valid) {
				g3d_lab_rail_ctrl = c;
				g3d_lab_rail_vsel = v;
			}
		}
		rail_good = g3d_lab_rail_valid ? 1u : 0u;
		rail_mv = rail_good ? s9_g3d_lab_mv_from_vsel(g3d_lab_rail_vsel) : 0u;
		ctrl = rail_good ? g3d_lab_rail_ctrl : 0u;
		lck_mtx_unlock(&mali_job_lock);
		temp_mc = hakios_exynos_tmu_zone_mc(2);
		busy_cnt = (status & G3D_ON) == G3D_ON ? 1u : 0u;
		/* Includes true OFF samples: unlike mali-probe this independent
		 * sampler survives when the G3D worker stops calling gov_window. */
		/* Do not emit G3D Lab lines when P5 is the only observer. */
		if (g3d_lab_gate || g3d_lab_mv != 950 || g3d_lab_rail_probe ||
		    g3d_lab_fault || g3d_lab_phase)
		say("g3d-lab: up=%llums phase=%u mode=%u domain=%u gpu_safe=%u tz_ok=%u pll=%u mux=%u clk=%uMHz target_mv=%u rail_read=%u rail_valid=%u rail_mv=%u rail_ctrl=%#x off_count=%u off_total_ms=%llu wake_count=%u wake_fail=%u wake_last_us=%llu off_pending_ms=%llu shadow=%u denied=%u job_faults=%u fault=%u g3d_mc=%d\n",
		    up_ns / NSEC_PER_MSEC, phase, mode, busy_cnt, gpu_safe, tz_ok,
		    (pll & (PLL_ENABLE | PLL_STABLE)) == (PLL_ENABLE | PLL_STABLE) ? 1u : 0u,
		    (mux & MUX_SEL) ? 1u : 0u, clocks, mv, rail_probe, rail_good, rail_mv, ctrl,
		    off_count, off_total_ns/NSEC_PER_MSEC, wakes, wake_failed, wake_us, off_ns / NSEC_PER_MSEC,
		    shadow, denied, jobs, fault, temp_mc);
		/* Same monotonic uptime as P4/GL; this still executes with
		 * no GPU jobs while the display is off. */
		if (__atomic_load_n(&p5_mode,__ATOMIC_RELAXED))
			p5_monitor_snapshot(now,up_ns,status,pll,mux,awake_state != 0);
		if (__atomic_load_n(&p7_gpu_mode,__ATOMIC_RELAXED))
			p7_gpu_store(now,up_ns,status,pll,mux,awake_state!=0);
		if (__atomic_load_n(&p68_mode,__ATOMIC_RELAXED)) {
			const uint64_t jf=__atomic_load_n(&g3d_last_busy,__ATOMIC_RELAXED);
			const uint64_t ff=__atomic_load_n(&gov_frame_last,__ATOMIC_RELAXED);
			const uint64_t job_age=jf?g3d_lab_age_ms(now,jf):0;
			const uint64_t frame_age=ff?g3d_lab_age_ms(now,ff):0;
			const uint32_t quiet=(jf && ff && job_age>=10000 && frame_age>=10000)?1u:0u;
			const uint32_t domain=(status&G3D_ON)==G3D_ON?1u:0u;
			say("p68-g3d: up=%llums phase=%u domain=%u pll=%u mux=%u awake_hint=%u clock_hint_mhz=%u job_valid=%u frame_valid=%u job_age_ms=%llu frame_age_ms=%llu quiet10s=%u could_shadow=%u actual_off=%u off_count=%u wakes=%u wake_fail=%u fault=%u source=PMU_5s_readback_not_watts_or_true_idle_residency\n",
			    up_ns/NSEC_PER_MSEC,phase,domain,
			    (pll&(PLL_ENABLE|PLL_STABLE))==(PLL_ENABLE|PLL_STABLE)?1u:0u,
			    (mux&MUX_SEL)?1u:0u,awake_state,clocks,jf?1u:0u,ff?1u:0u,
			    job_age,frame_age,quiet,quiet&&domain,
			    !domain,off_count,wakes,wake_failed,fault);
		}
	}
}

static void
g3d_lab_monitor_start(void)
{
	thread_t thread;
	if (__atomic_exchange_n(&g3d_lab_monitor_started, 1u, __ATOMIC_ACQ_REL) != 0)
		return;
	if (kernel_thread_start(g3d_lab_mon, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "G3D power lab read-only probe");
		thread_deallocate(thread);
	} else {
		__atomic_store_n(&g3d_lab_monitor_started, 0u, __ATOMIC_RELEASE);
		say("g3d-lab: WARNING: five-second independent sampler could not start; sysctl stats still work\n");
	}
}

/* P6.8 uses the SAME existing G3D PMU sampler: read-only, no new
 * clock, G3D-MMIO read or power operation. Mode=0 keeps old behavior. */
static int
p68_mode_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    int v=(int)__atomic_load_n(&p68_mode,__ATOMIC_RELAXED);
    int err=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(err || req->newptr==USER_ADDR_NULL)return err;
    if(v<0 || v>1)return EINVAL;
    __atomic_store_n(&p68_mode,(uint32_t)v,__ATOMIC_RELEASE);
    if(v)g3d_lab_monitor_start();
    say("p68: read-only G3D quiet PMU sampler=%d; gate unchanged\n",v);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p68_mode,
    CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p68_mode_sysctl,"I","P6.8 independent G3D 5s quiet vs PMU/PLL monitor, 0 off 1 on");

/* 0 baseline / 1 shadow / 2 real gate after long no-frame quiet /
 * 3 real gate only when >=1.5s no-frame/no-job, with wake cooldown.
 * Mode 2 is for actual screen-OFF tests; frame inactivity is a proxy,
 * not a verified hardware panel power-state signal. */
static int
g3d_lab_gate_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	int value = (int)g3d_lab_gate;
	int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (err != 0 || req->newptr == USER_ADDR_NULL)
		return err;
	if (value < 0 || value > 3)
		return EINVAL;
	if (reached < STEPS || !mali_gov || !gov_on)
		return ENODEV;
	lck_mtx_lock(&mali_job_lock);
	if(p1277_dvs_live || p1537_gpu_active){lck_mtx_unlock(&mali_job_lock);return EBUSY;}
	if (value >= 2 && (g3d_lab_fault || g3d_lab_mv != 950 || gov_dvs ||
	    !g3d_lab_gpu_safe || !g3d_lab_protection_ok)) {
		lck_mtx_unlock(&mali_job_lock);
		return EBUSY;
	}
	if (value <= 1 && g3d_awake && (!g3d_lab_gpu_safe || !g3d_lab_protection_ok)) {
		lck_mtx_unlock(&mali_job_lock);
		say("g3d-lab: GPU needs verified g3d_lab_reset=1 before gate mode changes\n");
		return EIO;
	}
	if (value <= 1 && !g3d_awake && !g3d_power_on()) {
		lck_mtx_unlock(&mali_job_lock);
		return EIO;          /* do NOT clear g3d_sleep while GPU is OFF */
	}
	p9_auto_gpu = 0; /* explicit manual Lab gate overrides P9 auto */
	g3d_lab_gate = (uint32_t)value;
	g3d_sleep = value >= 2 ? 1u : 0u;
	lck_mtx_unlock(&mali_job_lock);
	g3d_lab_monitor_start();
	lck_mtx_lock(&mali_queue_lock);
	wakeup((caddr_t)&mali_queue_count);
	lck_mtx_unlock(&mali_queue_lock);
	say("g3d-lab: gate mode=%d: 0=alwaysON 1=shadow 2=screen-off-quiet 3=long-quiet, idle=%ums, voltage=%umV\n",
	    value, g3d_lab_idle_ms, g3d_lab_mv);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_lab_gate,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_lab_gate_sysctl, "I", "G3D Lab gating: 0=OFF, 1=shadow, 2=screen-off quiet, 3=long quiet");

/* P9: promote the physically verified P7 OFF/ON path to an opt-in
 * screen-OFF policy. Always require the real display request *as well as*
 * ten seconds without GPU work or a new displayed frame.
 * No PMIC voltage changes, no new G3D reset implementation.
 * Explicit legacy G3D sysctls take precedence, so P8 cleanup still works.
 */
static int
p9_auto_gpu_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
    int value = (int)__atomic_load_n(&p9_auto_gpu, __ATOMIC_RELAXED);
    int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
    if (err || req->newptr == USER_ADDR_NULL) return err;
    if (value < 0 || value > 1) return EINVAL;
    if (reached < STEPS || !mali_gov || !gov_on || !pmu || !cmu_g3d)
        return ENODEV;
    lck_mtx_lock(&mali_job_lock);
    if(p1537_gpu_active || (p1277_dvs_live && value!=(int)p9_auto_gpu)){lck_mtx_unlock(&mali_job_lock);return EBUSY;}
    if (value == (int)p9_auto_gpu) {
        lck_mtx_unlock(&mali_job_lock);
        return 0;
    }
    if (value) {
        /* Refuse to steal the GPU while another experiment owns it. */
        if (g3d_sleep || g3d_lab_gate || g3d_lab_fault || gov_dvs ||
            g3d_lab_mv != 950 || !g3d_awake || !g3d_lab_gpu_safe ||
            !g3d_lab_protection_ok) {
            lck_mtx_unlock(&mali_job_lock);
            return EBUSY;
        }
        g3d_lab_idle_ms = 10000;
        g3d_sleep = 1;
        g3d_lab_gate = 2;
        p9_auto_gpu = 1;
    } else {
        /* May be physically OFF. Restore BEFORE clearing the sleep gate:
         * otherwise the next submit could use inaccessible GPU MMIO. */
        if (!g3d_awake && !g3d_power_on()) {
            lck_mtx_unlock(&mali_job_lock);
            say("p9-gpu: disable REFUSED GPU wake failed; fault held\n");
            return EIO;
        }
        if (!g3d_lab_gpu_safe || !g3d_lab_protection_ok) {
            lck_mtx_unlock(&mali_job_lock);
            return EIO;
        }
        g3d_sleep = 0;
        g3d_lab_gate = 0;
        p9_auto_gpu = 0;
    }
    lck_mtx_unlock(&mali_job_lock);
    if (value) g3d_lab_monitor_start();
    lck_mtx_lock(&mali_queue_lock);
    wakeup((caddr_t)&mali_queue_count);
    lck_mtx_unlock(&mali_queue_lock);
    say("p9-gpu: auto=%d screen_off_required=1 idle_ms=10000 "
        "queue_empty_required=1 voltage_write=0 CPU_OFF=0\n", value);
    return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, p9_auto_gpu,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    p9_auto_gpu_sysctl, "I", "P9 screen-off automatic physical G3D gate, 0=stock 1=auto");

/* P12 boot opt-in is equivalent to P9's validated enable path, but never
 * bypasses its GPU safe, protection, voltage, active experiment, MMU or
 * readiness checks. The actual OFF is still deferred >=10s and only after
 * both GPU job and display frame have gone quiet with display OFF. */
static void
p12_gpu_boot_enable(void)
{
    bool allow;
    lck_mtx_lock(&mali_job_lock);
    allow = reached >= STEPS && mali_gov && gov_on && pmu && cmu_g3d &&
        !g3d_sleep && !g3d_lab_gate && !g3d_lab_fault && !gov_dvs &&
        g3d_lab_mv == 950 && g3d_awake && g3d_lab_gpu_safe &&
        g3d_lab_protection_ok;
    if (allow) {
        g3d_lab_idle_ms = 10000;
        g3d_sleep = 1;
        g3d_lab_gate = 2;
        p9_auto_gpu = 1;
        p12_gpu_boot_status = 1;
    } else {
        p12_gpu_boot_status = 2; /* DENIED: no power or voltage writes */
    }
    lck_mtx_unlock(&mali_job_lock);
    if (allow) {
        g3d_lab_monitor_start(); /* independent 5s PMU/PLL while G3D OFF */
        lck_mtx_lock(&mali_queue_lock);
        wakeup((caddr_t)&mali_queue_count);
        lck_mtx_unlock(&mali_queue_lock);
    }
    say("p12-gpu: boot_request=1 status=%u p9_auto=%u "
        "pmu_worker=%u screen_off_only=1 quiet_ms=10000 "
        "CPU_OFF=0 voltage_write=0\n",
        p12_gpu_boot_status, p9_auto_gpu, allow ? 1u : 0u);
}

static int
p12_gpu_boot_stats_sysctl(__unused struct sysctl_oid *oidp,
    __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
    char line[160];
    snprintf(line, sizeof(line), "boot_arg=%u status=%u p9_auto=%u mode=%u domain_awake_hint=%u fault=%u voltage_write=0",
        p12_gpu_boot_auto, p12_gpu_boot_status, p9_auto_gpu,
        g3d_lab_gate, g3d_awake ? 1u : 0u, g3d_lab_fault);
    return SYSCTL_OUT(req, line, strlen(line) + 1);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, p12_gpu_boot_stats,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    p12_gpu_boot_stats_sysctl, "A", "P12 boot-autonomous GPU-gate status; read-only");

static int
g3d_lab_idle_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	int value = (int)g3d_lab_idle_ms;
	int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (err != 0 || req->newptr == USER_ADDR_NULL)
		return err;
	if (value < 500 || value > 60000)
		return EINVAL;
	/* Mode 3 has an extra minimum 1500ms even if sysctl is lower. */
	g3d_lab_idle_ms = (uint32_t)value;
	say("g3d-lab: requested idle grace=%dms (mode3 minimum is 1500ms)\n", value);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_lab_idle_ms,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_lab_idle_sysctl, "I", "time without GPU jobs AND frames before gate; 500..60000 ms");

/* Conservative manual rail experiment: only three explicit values,
 * 25mV steps, serialized with every GPU job by mali_job_lock.
 * No live automatic DVS, PLL change, or lower-than-900mV rail allowed. */
static int
g3d_lab_mv_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	int value = (int)g3d_lab_mv;
	int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	uint8_t actual = 0;
	if (err != 0 || req->newptr == USER_ADDR_NULL)
		return err;
	if (value < 0 || !s9_g3d_lab_mv_allowed((uint32_t)value))
		return EINVAL;
	if (reached < STEPS || !mali_acpm || !acpm_ok || !b6out_known || !mali_gov || !gov_on)
		return ENODEV;
	lck_mtx_lock(&mali_job_lock);
	if (!g3d_awake || !g3d_lab_gpu_safe || !g3d_lab_protection_ok ||
	    g3d_sleep || g3d_lab_gate >= 2 ||
	    (rd(pmu, PMU_G3D_STATUS) & G3D_ON) != G3D_ON || gov_dvs ||
	    (g3d_lab_fault && value != 950)) {
		lck_mtx_unlock(&mali_job_lock);
		return EBUSY;
	}
	if (value == (int)g3d_lab_mv) {
		lck_mtx_unlock(&mali_job_lock);
		return 0;
	}
	if (value != 950 && (value > (int)g3d_lab_mv + 25 ||
	    value < (int)g3d_lab_mv - 25)) {
		lck_mtx_unlock(&mali_job_lock);
		return EINVAL;       /* test 950 -> 925 -> 900; no 50mV jumps */
	}
	if (hakios_acpm_pmic_read(HAKIOS_ACPM_PMIC_PMIC, B6OUT, &actual) != 0 ||
	    actual != s9_g3d_lab_vsel(g3d_lab_mv)) {
		g3d_lab_trip(5);
		lck_mtx_unlock(&mali_job_lock);
		say("g3d-lab: unexpected BUCK6 setting; voltage change REFUSED\n");
		return EIO;
	}
	if (!rail_set((uint8_t)s9_g3d_lab_vsel((uint32_t)value))) {
		bool restored;
		g3d_lab_trip(5);
		restored = rail_set(B6OUT_950MV); /* failure is NOT treated as a successful recovery */
		if (restored)
			g3d_lab_mv = 950;
		lck_mtx_unlock(&mali_job_lock);
		say("g3d-lab: PMIC write/readback failed; restore 950mV %s; no further undervolt until reset\n",
		    restored ? "VERIFIED" : "FAILED: reboot/rollback needed");
		return EIO;
	}
	g3d_lab_mv = (uint32_t)value;
	lck_mtx_unlock(&mali_job_lock);
	g3d_lab_monitor_start();
	say("g3d-lab: BUCK6 readback PASS, target=%dmV; no GPU clock or thermal changes\n", value);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_lab_mv,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_lab_mv_sysctl, "I", "BUCK6 manual test 950/925/900mV, max 25mV per transition");

/* PMIC reads only, max once per 30sec; separate from user P3 p3rail. */
static int
g3d_lab_rail_probe_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	int value = (int)g3d_lab_rail_probe;
	int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (err != 0 || req->newptr == USER_ADDR_NULL)
		return err;
	if (value < 0 || value > 1)
		return EINVAL;
	g3d_lab_rail_probe = (uint32_t)value;
	if (value)
		g3d_lab_monitor_start();
	say("g3d-lab: 30-second read-only PMIC sampler=%u\n", g3d_lab_rail_probe);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_lab_rail_probe,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_lab_rail_probe_sysctl, "I", "read BUCK6 B6CTRL/B6OUT without writes every 30 seconds");

/* Live read-only summary also works when the full G3D domain is OFF. */
static int
g3d_lab_stats_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	char line[512];
	uint64_t active_off_ns = 0, now, total_off_ns;
	uint64_t wake_last, wake_max, wake_avg;
	uint32_t pmu_on = 0, pll_on = 0, live_rail_mv, gpu_safe, tz_ok;
	lck_mtx_lock(&mali_job_lock);
	now = mach_absolute_time();
	if (pmu != 0)
		pmu_on = (rd(pmu, PMU_G3D_STATUS) & G3D_ON) == G3D_ON;
	if (cmu_g3d != 0)
		pll_on = (rd(cmu_g3d, PLL_CON0) & (PLL_ENABLE|PLL_STABLE)) ==
		    (PLL_ENABLE|PLL_STABLE);
	if (!g3d_awake && g3d_off_at != 0)
		absolutetime_to_nanoseconds(now >= g3d_off_at ? now-g3d_off_at : 0, &active_off_ns);
	total_off_ns = g3d_lab_off_residency_ns + active_off_ns;
	wake_last = g3d_lab_last_wake_us;
	wake_max = g3d_lab_max_wake_us;
	wake_avg = g3d_lab_wake_count ? g3d_lab_total_wake_us/g3d_lab_wake_count : 0;
	live_rail_mv = g3d_lab_rail_valid ? s9_g3d_lab_mv_from_vsel(g3d_lab_rail_vsel) : 0;
	gpu_safe = g3d_lab_gpu_safe ? 1u : 0u;
	tz_ok = g3d_lab_protection_ok ? 1u : 0u;
	snprintf(line, sizeof(line),
	    "phase=%u mode=%u grace_ms=%u requested_mv=%u domain=%u pll=%u gpu_safe=%u tz_ok=%u off_count=%u off_total_ms=%llu wake_count=%u wake_fail=%u wake_last_us=%llu wake_max_us=%llu wake_avg_us=%llu shadow=%u denied=%u job_faults=%u fault=%u rail_valid=%u rail_last_mv=%u",
	    g3d_lab_phase, g3d_lab_gate, g3d_lab_idle_ms, g3d_lab_mv, pmu_on, pll_on, gpu_safe, tz_ok,
	    g3d_lab_off_count, total_off_ns/NSEC_PER_MSEC,
	    g3d_lab_wake_count, g3d_lab_wake_failed, wake_last, wake_max, wake_avg,
	    g3d_lab_shadow_count, g3d_lab_denied_count, g3d_lab_job_faults,
	    g3d_lab_fault, g3d_lab_rail_valid?1u:0u, live_rail_mv);
	lck_mtx_unlock(&mali_job_lock);
	return SYSCTL_OUT(req, line, strlen(line)+1);
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_lab_stats,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_lab_stats_sysctl, "A", "read-only PMU/rail/ON-OFF residency/wake/error statistics");

/* P12.7.2 qualification snapshot. Only outside-domain PMU/CMU and
 * cached temperatures; never GPU MMIO and never a power change. Trylock
 * so a userland or serial reader cannot wait behind a hung GPU job. */
extern int hakios_battery_temperature(void);
/* Only called under mali_job_lock, all temperature reads are cached. */
static bool
p1272_probe_eligible_locked(void)
{
    int32_t b=hakios_exynos_tmu_zone_mc(0),l=hakios_exynos_tmu_zone_mc(1),g=hakios_exynos_tmu_zone_mc(2);
    int bat=hakios_battery_temperature();
    return hakios_mali_ready() && pmu && cmu_g3d &&
        hakios_display_requested_on()==0 && (rd(pmu,PMU_G3D_STATUS)&G3D_ON)==0 &&
        !(rd(cmu_g3d,MUX_G3D_USER)&MUX_SEL) &&
        (rd(cmu_g3d,PLL_CON0)&(PLL_ENABLE|PLL_STABLE))!=(PLL_ENABLE|PLL_STABLE) &&
        !g3d_awake && !g3d_lab_gpu_safe && !g3d_lab_fault &&
        g3d_off_at && g3d_lab_age_ms(mach_absolute_time(),g3d_off_at)>=10000 &&
        hakios_exynos_tmu_age_ms()<=2000 && b>=0 && b<70000 &&
        l>=0 && l<67000 && g>=0 && g<68000 && bat>=0 && bat<45;
}
static int
p1272_probe_state_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    if(!hakios_mali_ready() || !pmu || !cmu_g3d)return ENODEV;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    uint32_t domain=rd(pmu,PMU_G3D_STATUS)&G3D_ON;
    uint32_t pll=rd(cmu_g3d,PLL_CON0),mux=rd(cmu_g3d,MUX_G3D_USER);
    int display=hakios_display_requested_on();
    uint32_t eligible=p1272_probe_eligible_locked();
    char buf[320];
    snprintf(buf,sizeof(buf),"version=1 eligible=%u display=%d domain=%u pll=%u mux=%u wake=%u off=%u wake_fail=%u fault=%u safe=%u tz=%u",
        eligible,display,domain,(pll&(PLL_ENABLE|PLL_STABLE))==(PLL_ENABLE|PLL_STABLE)?1u:0u,
        (mux&MUX_SEL)?1u:0u,g3d_lab_wake_count,g3d_lab_off_count,g3d_lab_wake_failed,g3d_lab_fault,
        g3d_lab_gpu_safe?1u:0u,g3d_lab_protection_ok?1u:0u);
    lck_mtx_unlock(&mali_job_lock);
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1272_probe_state,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p1272_probe_state_sysctl,"A","P12.7.2 read-only qualification state");

/* One shot request for the opt-in userland worker, no MMIO or policy
 * write. Expiry/cancel does not require USB. Only one request per boot. */
static int
p1272_probe_request_sysctl(__unused struct sysctl_oid *oidp,__unused void *arg1,
    __unused int arg2,struct sysctl_req *req)
{
    int v=mach_absolute_time()<__atomic_load_n(&p1272_probe_until,__ATOMIC_ACQUIRE);
    int err=sysctl_io_number(req,v,sizeof(v),&v,NULL);
    if(err || req->newptr==USER_ADDR_NULL)return err;
    if(v==0){__atomic_store_n(&p1272_probe_until,0,__ATOMIC_RELEASE);return 0;}
    if(v!=1)return EINVAL;
    if(!p1272_probe_enabled || !hakios_mali_ready())return ENODEV;
    if(!lck_mtx_try_lock(&mali_job_lock))return EBUSY;
    if(p1272_probe_used || !p1272_probe_eligible_locked()){
        lck_mtx_unlock(&mali_job_lock);return EPERM;
    }
    p1272_probe_used=1;
    uint64_t until=0;
    clock_interval_to_deadline(60,NSEC_PER_SEC,&until);
    __atomic_store_n(&p1272_probe_until,until,__ATOMIC_RELEASE);
    lck_mtx_unlock(&mali_job_lock);
    return 0;
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1272_probe_request,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,
    p1272_probe_request_sysctl,"I","P12.7.2 opt-in once-per-boot userland qualification request (60s)");

/* A phase tag is pure instrumentation: lets one serial log contain
 * multiple voltage/gating A/B steps with unambiguous boundaries. */
static int
g3d_lab_phase_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	int value = (int)g3d_lab_phase;
	int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	uint64_t uptime_ns;
	if (err != 0 || req->newptr == USER_ADDR_NULL)
		return err;
	if (value < 0 || value > 99)
		return EINVAL;
	g3d_lab_phase = (uint32_t)value;
	g3d_lab_monitor_start();
	absolutetime_to_nanoseconds(mach_absolute_time(), &uptime_ns);
	say("g3d-lab: PHASE=%d up=%llums: no hardware setting changed by phase tag\n",
	    value, uptime_ns / NSEC_PER_MSEC);
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_lab_phase,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_lab_phase_sysctl, "I", "0..99 test-phase identifier, read-only effect on GPU hardware");

/* One sysctl to roll back to 950mV, restore domain, stop gating.
 * On any incomplete restore the fault remains latched, never claim
 * success or silently let job submission touch a powered-off GPU. */
static int
g3d_lab_reset_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	int value = 0;
	const char *which = NULL;
	int err = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (err != 0 || req->newptr == USER_ADDR_NULL)
		return err;
	if (value != 1)
		return EINVAL;
	if(!hakios_mali_ready())return ENODEV;
	lck_mtx_lock(&mali_job_lock);
	/* Explicit recovery retires the Rev7 voltage pilot before wake. */
	if(p1277_dvs_live){p1277_dvs_live=0;gov_dvs=false;p1277_dvs_failed=1;}
	if(p1606_gpu_dvs_active){p1606_gpu_dvs_active=false;gov_dvs=false;}
	if (!g3d_awake && !g3d_power_on()) {
		lck_mtx_unlock(&mali_job_lock);
		say("g3d-lab: RESET failed: power recovery incomplete, reboot/rollback needed\n");
		return EIO;
	}
	/* Restore/verify full voltage BEFORE resetting cores if the live
	 * GPU was left unsafe by a previous PMIC/SMC fault. */
	if (!acpm_ok || !rail_set(B6OUT_950MV)) {
		g3d_lab_trip(5);
		lck_mtx_unlock(&mali_job_lock);
		say("g3d-lab: RESET failed: BUCK6 not verified at 950mV, reboot/rollback needed\n");
		return EIO;
	}
	if (g3d_awake && !g3d_lab_protection_ok) {
		/* PMU can be ON even when the DTZPC restore failed. The SMC
		 * and bus-divider restore MUST pass before GPU reset/MMIO. */
		powered_here = true;
		if (!step_dtzpc()) {
			g3d_lab_trip(3);
			lck_mtx_unlock(&mali_job_lock);
			say("g3d-lab: RESET refused: DTZPC restore FAILED, no GPU MMIO permitted\n");
			return EIO;
		}
		g3d_lab_protection_ok = true;
	}
	if (g3d_awake && !p1272_mmio_ok()) {
        mali_irq_detach();
        __atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
		if (!p1272_power_present() || !g3d_lab_protection_ok || !gpu_reset() || !gpu_cores_on(&which)) {
			g3d_lab_trip(3);
			lck_mtx_unlock(&mali_job_lock);
			say("g3d-lab: RESET failed: GPU cores did not recover; reboot required\n");
			return EIO;
		}
		lck_mtx_lock(&mali_lock);
		as0_update(pt_transtab, pt_transcfg());
		lck_mtx_unlock(&mali_lock);
		gpu_answered = true;
		g3d_lab_gpu_safe = true;
		__atomic_store_n(&p1272_live,1,__ATOMIC_RELEASE);
		if (mali_irq)
			(void)mali_irq_arm();
	}
	if (!p1272_mmio_ok()) {
		g3d_lab_trip(3);
		lck_mtx_unlock(&mali_job_lock);
		return EIO;
	}
	g3d_lab_mv = 950;
	g3d_lab_gate = 0;
	p9_auto_gpu = 0;
	g3d_lab_fault = 0;
	g3d_sleep = 0;
	lck_mtx_unlock(&mali_job_lock);
	lck_mtx_lock(&mali_queue_lock);
	wakeup((caddr_t)&mali_queue_count);
	lck_mtx_unlock(&mali_queue_lock);
	say("g3d-lab: RESET VERIFIED: G3D ON, BUCK6 950mV, gate OFF, fault cleared\n");
	return 0;
}
SYSCTL_PROC(_kern_hakios, OID_AUTO, g3d_lab_reset,
    CTLTYPE_INT | CTLFLAG_WR | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
    g3d_lab_reset_sysctl, "I", "write 1: verify G3D ON and BUCK6 950mV, stop all Lab experiments");

/* Called AFTER a completed/failed job, outside the GPU submit lock. */
static void
g3d_lab_restore_after_job_error(void)
{
	lck_mtx_lock(&mali_job_lock);
	if(p1277_dvs_live){
		g3d_lab_job_faults++;
		g3d_lab_trip(6);
		(void)p1277_dvs_fallback_locked();
		lck_mtx_unlock(&mali_job_lock);return;
	}
	if(g3d_lab_mv==950){lck_mtx_unlock(&mali_job_lock);return;}
	g3d_lab_job_faults++;
	g3d_lab_trip(6);
	if (g3d_awake && acpm_ok && rail_set(B6OUT_950MV)) {
		g3d_lab_mv = 950;
		say("g3d-lab: GPU job error during undervolt; BUCK6 restored to 950mV, further changes latched OFF\n");
	} else {
		g3d_lab_gpu_safe = false; /* never dispatch another job with unknown rail voltage */
		__atomic_store_n(&p1272_live,0,__ATOMIC_RELEASE);
		say("g3d-lab: GPU job error: BUCK6 restore failed, GPU dispatch blocked until recovery\n");
	}
	lck_mtx_unlock(&mali_job_lock);
}
