#ifndef HAKIOS_P1551_INPUT_H
#define HAKIOS_P1551_INPUT_H
/* Included after p1549_manager. Single battery worker is the sole writer.
 * A coherent BC1.2 CDP + valid sink CC is required; legacy CC00/08 and
 * CC71/08 remain WDT-only evidence, never permission to increase current.
 * One bounded input-only lease. No change to charge, float, mode, USB
 * descriptor, WDTEN or PD/AFC. Polling is NOT an atomic detach interlock. */
static bool p1556_input_profile,p1558_input_profile,p1559_input_profile,p1562_input_profile;
static unsigned p1559_audit_battery_reason;
static unsigned p1556_renewals,p1556_detail,p1556_sessions;
#if __has_include("hakios.p1594_bus.h")
#include "hakios.p1594_bus.h"
#else
#include "../exynos/hakios.p1594_bus.h"
#endif
static struct p1592_chg_hyst p1592_chg_hyst_st;
static unsigned p1594_chg_saves;
static bool p1594_chg_nearfull_flag;
static bool p1551_used,p1551_active,p1551_raised,p1551_rollback_attempted,p1551_rollback_verified,p1551_fault;
static unsigned p1551_guard,p1551_stable,p1551_ma;
static uint64_t p1551_candidate_epoch,p1551_candidate_usb,p1551_lease_usb,p1551_deadline_at,p1551_pub,p1551_last_monitor,p1551_battery_at,p1551_pub_at,p1551_seq;
static uint64_t p1552_candidate_cc_epoch,p1552_lease_cc_epoch,p1553_candidate_irq_epoch,p1553_lease_irq_epoch;
static uint8_t p1551_candidate_c0,p1551_candidate_c1,p1551_c12,p1551_mode,p1551_charge,p1551_float,p1551_protect;
static void p1551_publish(void){
    uint64_t v=(uint64_t)p1551_guard|((uint64_t)p1551_ma<<16)|((uint64_t)p1551_stable<<32)|
        ((uint64_t)p1551_used<<40)|((uint64_t)p1551_active<<41)|((uint64_t)p1551_raised<<42)|
        ((uint64_t)p1551_rollback_attempted<<43)|((uint64_t)p1551_rollback_verified<<44)|((uint64_t)p1551_fault<<45);
    __atomic_fetch_add(&p1551_seq,1,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1551_pub,v,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1551_pub_at,mach_absolute_time(),__ATOMIC_SEQ_CST);
    __atomic_fetch_add(&p1551_seq,1,__ATOMIC_SEQ_CST);
}
static unsigned p1551_check(const struct p1549_snapshot *x,uint8_t c12,bool c12_ok){
    unsigned why=p1591_input_profile?p1591_source_guard(&x->i,x->cc_valid,x->cc0,x->cc1,x->epoch):
        (p1552_input_profile?p1552_source_guard(&x->i,x->cc_valid,x->cc0,x->cc1,x->epoch):
        p1551_source_guard(&x->i,x->cc_valid,x->cc0,x->cc1,x->epoch));
    uint64_t now=mach_absolute_time(),ns=0;
    if(p1551_battery_at && now>=p1551_battery_at)absolutetime_to_nanoseconds(now-p1551_battery_at,&ns);
    if(!p1551_battery_at || now<p1551_battery_at || ns>6500000000ull)why|=1u;
    /* c51 retains the historical predicate; c52 fixes the Samsung
     * wired 0x60 interpretation and verifies independent input status. */
    if(p1552_input_profile){
        if(!p1552_wired_ok(&x->i,c12_ok,c12))why|=32u;
        if(!p1552_source_sample(x,c12,c12_ok))why|=4u;
        if(!p1552_cc_generation(x))why|=256u;
        if(p1553_input_profile && !(p1591_input_profile?p1591_irq_generation():p1553_irq_generation()))why|=256u;
    }else if(!c12_ok || (c12&0x60u)!=0x20u)why|=32u;
    int hottest=hakios_thermal_max_mc();
    if(!hakios_p152_ready() || hakios_p152_state()!=0 || hottest<1000 || (p1591_input_profile?(hottest>=P1592_CHG_TRIP_MC):(hottest>=67000)))why|=64u;
    if(p1594_chg_nearfull_warm(p1591_input_profile,x->i.valid && x->i.temp_valid,x->i.soc>0?(unsigned)x->i.soc:0u,x->i.uv>0?(uint32_t)x->i.uv:0u,hottest,x->i.temp)){why|=64u;p1594_chg_nearfull_flag=true;}else p1594_chg_nearfull_flag=false;
    if(p1549_st.terminal || p1549_st.io_fault || p1549_st.expired || p1549_st.hot ||
       p1549_st.cold || p1549_st.owned_off || !(x->i.c00&1u))why|=128u;
    if(!p1549_last_kick || x->i.seconds<p1549_last_kick || x->i.seconds-p1549_last_kick>30u)why|=256u;
    return why;
}
/* A downward containment action has a separate guard: it must not
 * require the disappeared source or good AICL. Never restore a stale
 * high setting; do not write in OTG/unlocked/unknown mode. */
static bool p1551_limit_read(uint8_t *mode,uint8_t *protect,uint8_t *limit){
    return read8(CHARGER,CHG_CNFG_00,mode)==0 &&
        read8(CHARGER,CHG_CNFG_06,protect)==0 && read8(CHARGER,0xc0,limit)==0;
}
static void p1551_rollback(unsigned why){
    if(p1551_rollback_attempted)return;
    p1551_rollback_attempted=true;p1551_active=false;p1549_st.input_epoch=0;
    if(p1552_input_profile)__atomic_store_n(&p1552_watch_cc,0,__ATOMIC_RELEASE);
    p1551_guard=why;p1551_ma=0;
    uint8_t m=0,p=0,c=0,m2=0,p2=0,c2=0;
    bool ok=p1551_limit_read(&m,&p,&c) && p1551_limit_read(&m2,&p2,&c2) &&
        m==m2 && (p&~3u)==(p2&~3u) && c==c2;
    if(ok && p142_input_ma(c)<=475u){p1551_rollback_verified=true;p1551_ma=p142_input_ma(c);}
    else if(ok && p1551_rollback_allowed(m,p,c)){
        uint8_t want=(c&128u)|0x12u;
        if(!charger_write(0xc0,want) && p1551_limit_read(&m2,&p2,&c2) &&
           m2==m && (p2&~3u)==(p&~3u) && c2==want){
            p1551_rollback_verified=true;p1551_ma=475;
        }
    }
    if(!p1551_rollback_verified){p1551_fault=true;p1549_st.io_fault=true;}
    if(p1594_chg_nearfull_flag && why==64u && p1551_rollback_verified)__atomic_fetch_add(&p1594_chg_saves,1u,__ATOMIC_RELAXED);
    say("p1551-input: rollback why=%u verified=%u fault=%u input_ma=%u\n",
        why,p1551_rollback_verified,p1551_fault,p1551_ma);
    p1551_publish();
}
/* Read adjacent status bytes together and compare against ordinary
 * samples. Failed bulk read/mismatch cannot authorize a raise. */
static bool p1551_cc_pair(const struct p1549_snapshot *x){
    uint8_t cc[2]={0};
    return locked_read(MUIC,0x0a,cc,2)==0 && x->cc_valid && cc[0]==x->cc0 && cc[1]==x->cc1;
}
static void p1551_monitor(const struct hakios_battery_state *b,bool battery_ok){
    if(!p1551_active)return;
    struct p1549_snapshot x=p1549_read(b,battery_ok);
    uint8_t c12=0;bool c12_ok=read8(CHARGER,0xc3,&c12)==0;
    unsigned why=p1551_check(&x,c12,c12_ok);
    if(!p1551_cc_pair(&x) || p1549_epoch(x.i.bc)!=x.epoch)why|=4u;
    if(hakios_p1551_usb_identity()!=p1551_lease_usb)why|=2u;
    if(p1552_input_profile && !p1591_input_profile && p1552_cc_generation(&x)!=p1552_lease_cc_epoch)why|=4u;
    if(p1553_input_profile && !p1591_input_profile && p1553_irq_generation()!=p1553_lease_irq_epoch)why|=4u;
    if(!p1551_lease_matches(&p1549_st,&x.i,x.cc_valid,x.cc0,x.cc1,x.epoch) ||
       x.i.c00!=p1551_mode || x.i.c02!=p1551_charge || x.i.c04!=p1551_float ||
       (x.i.c06&~3u)!=p1551_protect || c12!=p1551_c12)why|=512u;
    uint64_t now=mach_absolute_time(),gap=0;
    if(p1551_last_monitor && now>=p1551_last_monitor)absolutetime_to_nanoseconds(now-p1551_last_monitor,&gap);
    if(!p1551_last_monitor || now<p1551_last_monitor || gap>750000000ull)why|=8192u;
    /* A clean, still-owned session may renew without another hardware
     * write. Do not extend past the legacy five-hour safety budget. */
    if(p1556_input_profile && (!p1549_st.attached || x.i.seconds<p1549_st.session_start ||
       x.i.seconds-p1549_st.session_start>=18000u || p1549_st.charging_s>=18000u))why|=128u;
    if(now>=p1551_deadline_at){
        if(p1556_input_profile && !why){
            uint64_t duration=0;nanoseconds_to_absolutetime(600000000000ull,&duration);
            p1551_deadline_at=now+duration;
            __atomic_fetch_add(&p1556_renewals,1,__ATOMIC_RELAXED);
        }else why|=1024u;
    }
    if(why)p1551_rollback(why);else{p1551_last_monitor=now;p1551_publish();}
}
static bool p1552_start_limit(const struct p142_charge_in *i){
    unsigned ma=p142_input_ma(i->c09);
    return ma==500u || (p1552_input_profile && ma==475u);
}
static void p1551_try(const struct hakios_battery_state *b,bool battery_ok){
    struct p1549_snapshot x=p1551_last_snapshot;
    if(p1556_input_profile)__atomic_store_n(&p1556_probe_allowed,0,__ATOMIC_RELEASE);
    /* A verified downward close can release the one-attempt budget only
     * after two legacy physical-absence samples, a detached clean/dry CC,
     * USB unconfigured and no boot-latched fault. Never re-raise on a
     * persistent source, ambiguous rollback or CCIC fault. */
    if(p1556_input_profile && p1551_used && !p1551_active && !p1551_fault &&
       p1551_rollback_verified && !p1549_st.terminal && !p1549_st.io_fault &&
       !p1549_st.attached && p1549_st.absent>=2 && p1549_absent(&x.i) &&
       x.cc_valid && x.cc0==0 && !(x.cc1&0x36u) &&
       !(hakios_p1551_usb_identity()&1u) &&
       (p1591_input_profile?(!p1553_lifecycle.por_edges && !p1553_lifecycle.invalid && !__atomic_load_n(p1591_irq_block_slot(),__ATOMIC_ACQUIRE)):
        (!p1553_lifecycle.blocked && !__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE)))){
        p1551_used=p1551_raised=p1551_rollback_attempted=p1551_rollback_verified=false;
        p1551_stable=0;p1551_candidate_epoch=0;p1551_guard=2u;
        p1551_ma=p142_input_ma(x.i.c09);
        __atomic_fetch_add(&p1556_sessions,1,__ATOMIC_RELAXED);
        p1592_chg_hyst_st.cool_since_ms=0;
        p1551_publish();
    }
    if(p1591_input_profile){
        uint64_t now_ns=0;
        absolutetime_to_nanoseconds(mach_absolute_time(),&now_ns);
        bool therm_only=p1551_used && !p1551_active && !p1551_fault &&
            p1551_rollback_verified && p1551_guard==64u &&
            !p1549_st.terminal && !p1549_st.io_fault && !p1549_st.expired &&
            !p1549_st.hot && !p1549_st.cold && !p1549_st.owned_off &&
            p1549_st.attached && x.i.valid && x.cc_valid &&
            p1591_cc1_ok_vbus(x.cc1) &&
            !p1553_lifecycle.por_edges && !p1553_lifecycle.invalid &&
            !__atomic_load_n(p1591_irq_block_slot(),__ATOMIC_ACQUIRE) &&
            hakios_p152_ready() && hakios_p152_state()==0;
        int hottest_rearm=hakios_thermal_max_mc();
        therm_only=p1594_chg_rearm_eligible(therm_only,x.i.soc>0?(unsigned)x.i.soc:0u,hottest_rearm);
        if(p1592_chg_hyst_should_rearm(&p1592_chg_hyst_st,now_ns/1000000ull,
           therm_only,hottest_rearm,x.i.temp,(x.i.ok&0x80u)!=0,x.i.temp_valid)){
            p1551_used=p1551_raised=p1551_rollback_attempted=p1551_rollback_verified=false;
            p1551_stable=0;p1551_candidate_epoch=0;p1551_guard=256u;
            p1551_ma=p142_input_ma(x.i.c09);
            __atomic_fetch_add(&p1556_sessions,1,__ATOMIC_RELAXED);
            say("p1592-charger: thermal hysteresis rearm=%u soc_mc=%d batt_dc=%d input_ma=%u\n",
                p1592_chg_hyst_st.rearms,hottest_rearm,x.i.temp,p1551_ma);
            p1551_publish();
        }
    }
    if(p1551_used || p1551_fault)return;
    uint8_t c12=0;bool c12_ok=read8(CHARGER,0xc3,&c12)==0;
    if(p1552_input_profile){
        bool watch=!p1552_source_guard(&x.i,x.cc_valid,x.cc0,x.cc1,x.epoch) && p1552_wired_ok(&x.i,c12_ok,c12) && p1552_start_limit(&x.i);
        /* Observe independently of CC entitlement on an exact healthy
         * physical CDP path. Raw generation is never a current grant. */
        if(p1556_input_profile && x.i.bc==0x82 && x.i.host && x.epoch &&
           x.i.temp_valid && x.i.temp>=1000 && x.i.temp<=3900 &&
           !p1549_st.terminal && !p1549_st.io_fault && !p1549_st.expired &&
           p1552_wired_ok(&x.i,c12_ok,c12) && p1552_start_limit(&x.i))watch=true;
        __atomic_store_n(&p1552_watch_cc,watch,__ATOMIC_RELEASE);
    }
    unsigned why=p1551_check(&x,c12,c12_ok);
    uint64_t cc_epoch=p1552_input_profile?p1552_cc_generation(&x):0;
    uint64_t irq_epoch=p1553_input_profile?(p1591_input_profile?p1591_irq_generation():p1553_irq_generation()):0;
    if(!p1551_cc_pair(&x))why|=4u;
    uint64_t usb=hakios_p1551_usb_identity();
    if(!(usb&1u))why|=2u;
    if(!p1552_start_limit(&x.i))why|=16u;
    if(p1556_input_profile){
        unsigned detail=((p1591_input_profile?p1591_source_path(&x.i,x.cc_valid,x.cc0,x.cc1):p1552_source_path(&x.i,x.cc_valid,x.cc0,x.cc1))?0u:1u) |
            (!cc_epoch?2u:0u) | (!irq_epoch?4u:0u) | (!(usb&1u)?8u:0u) |
            (!p1549_last_kick || x.i.seconds<p1549_last_kick || x.i.seconds-p1549_last_kick>30u?16u:0u) |
            (p1553_lifecycle.blocked?32u:0u) | (!p1552_wired_ok(&x.i,c12_ok,c12)?64u:0u);
        __atomic_store_n(&p1556_detail,detail,__ATOMIC_RELEASE);
        /* P1559: independent read-only audit gate. Preserve every nonthermal
         * guard, require fresh WDT, ready state0 and valid <70C, not a
         * relaxation of the 67C current gate. Only the initial no-fault
         * tuple is considered by the USB owner. */
        if(p1559_input_profile){
            int hottest=hakios_thermal_max_mc();
            unsigned ar=why&~(4u|64u|256u);
            if(!hakios_p152_ready() || hakios_p152_state()!=0 || hottest<1000 || hottest>=70000)ar|=64u;
            if(detail&~(1u|2u|4u))ar|=256u;
            if(!x.cc_valid || x.cc0 || x.cc1!=8 || x.i.bc!=0x82 || !p1548_inherited_limit(&x.i) || !p1552_wired_ok(&x.i,c12_ok,c12))ar|=4u;
            bool quarantine=__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE)!=0;
            /* Request2 is diagnostic only. USB owner must still validate
             * the exact immutable historical row, not any quarantine. */
            if(p1553_lifecycle.blocked || (quarantine && !p1562_input_profile))ar|=512u;
            if(quarantine && p1562_input_profile && (!(why&4u) || detail!=5u))ar|=512u;
            __atomic_store_n(&p1559_audit_battery_reason,ar,__ATOMIC_RELEASE);
            if(!ar)__atomic_store_n(&p1556_probe_allowed,quarantine?2u:3u,__ATOMIC_RELEASE);
        }
        /* Only the exact inherited CDP tuple may request the diagnostic
         * read opcodes; never while a high-current transaction can start. */
        if(!p1559_input_profile && (why&4u) && !(why&(1u|2u|8u|16u|32u|64u|128u)) &&
           x.cc_valid && x.cc0==0 && x.cc1==8 && x.i.bc==0x82 &&
           p1548_inherited_limit(&x.i) && !p1553_lifecycle.blocked &&
           !__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE))
            __atomic_store_n(&p1556_probe_allowed,1,__ATOMIC_RELEASE);
        /* Separate request for a read-only audit on the historical P1557
         * tuple. Worker independently checks exact immutable IRQ history.
         * This value is never consumed by current admission. */
        else if(!p1559_input_profile && p1558_input_profile && (why&4u) && !(why&~(4u|256u)) &&
            detail==5u && x.cc_valid && x.cc0==0 && x.cc1==8 && x.i.bc==0x82 &&
            p1548_inherited_limit(&x.i) && p1552_wired_ok(&x.i,c12_ok,c12) &&
            !p1553_lifecycle.blocked && __atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE))
            __atomic_store_n(&p1556_probe_allowed,2,__ATOMIC_RELEASE);
    }
    if(p1552_input_profile && (why&~256u) && !p1556_input_profile)__atomic_store_n(&p1552_watch_cc,0,__ATOMIC_RELEASE);
    p1551_ma=x.i.valid?p142_input_ma(x.i.c09):0;
    if(why){p1551_stable=0;p1551_candidate_epoch=0;}
    else if(x.epoch!=p1551_candidate_epoch || usb!=p1551_candidate_usb || cc_epoch!=p1552_candidate_cc_epoch || irq_epoch!=p1553_candidate_irq_epoch || x.cc0!=p1551_candidate_c0 || x.cc1!=p1551_candidate_c1){
        p1551_candidate_epoch=x.epoch;p1551_candidate_usb=usb;p1552_candidate_cc_epoch=cc_epoch;p1553_candidate_irq_epoch=irq_epoch;p1551_candidate_c0=x.cc0;p1551_candidate_c1=x.cc1;p1551_stable=1;
    }else if(p1551_stable<3u)p1551_stable++;
    unsigned guard=why|(p1551_stable<3u?256u:0u);
    if(guard!=p1551_guard || p1551_stable==3u)say("p1551-input: guard=%u stable=%u bc=%02x cc=%02x/%02x cnfg12=%02x input_ma=%u\n",guard,p1551_stable,x.i.bc,x.cc0,x.cc1,c12,p1551_ma);
    // Battery-owned witness, existing reads only; no new source permission.
    if(hakios_p1568_requested()){
        static uint64_t last69;static unsigned old69=~0u;
        if(old69!=guard || !last69 || (x.i.seconds>=last69 && x.i.seconds-last69>=30u)){
            old69=guard;last69=x.i.seconds;
            say("p1569-source: at=%llu guard=%u why=%u stable=%u bc=%02x cc=%02x/%02x pd=%02x pd_valid=%u wired=%u path=%u bc_epoch=%llu cc_epoch=%llu irq_epoch=%llu usb=%llu scope=existing_snapshot_no_permission\n",
                (unsigned long long)mach_absolute_time(),guard,why,p1551_stable,x.i.bc,x.cc0,x.cc1,x.pd0,x.pd_valid,p1552_wired_ok(&x.i,c12_ok,c12),p1552_source_path(&x.i,x.cc_valid,x.cc0,x.cc1),
                (unsigned long long)x.epoch,(unsigned long long)cc_epoch,(unsigned long long)irq_epoch,(unsigned long long)usb);
        }
    }
    p1551_guard=guard;p1551_publish();
    if(why || p1551_stable<3u)return;
    uint64_t at=mach_absolute_time();
    struct p1549_snapshot before=p1549_read(b,battery_ok);
    uint8_t before12=0;bool before12_ok=read8(CHARGER,0xc3,&before12)==0;
    uint64_t elapsed=0;absolutetime_to_nanoseconds(mach_absolute_time()-at,&elapsed);
    if(elapsed>500000000ull || !p1549_same(&x,&before) ||
       p1551_check(&before,before12,before12_ok) || !p1551_cc_pair(&before) || before12!=c12 ||
       p1549_epoch(before.i.bc)!=before.epoch || hakios_p1551_usb_identity()!=usb || !p1552_start_limit(&before.i) ||
       (p1552_input_profile && (!cc_epoch || p1552_cc_generation(&before)!=cc_epoch)) ||
       (p1553_input_profile && (!irq_epoch || (p1591_input_profile?p1591_irq_generation()!=irq_epoch:p1553_irq_generation()!=irq_epoch)))){
        p1551_stable=0;p1551_candidate_epoch=0;p1551_guard=512u;p1551_publish();return;
    }
    p1551_used=true;p1551_ma=0;p1551_publish();
    uint8_t want=(before.i.c09&128u)|0x23u;
    /* At most one increase. If ACK/readback is ambiguous, do not retry
     * the raise. Attempt conservative downward containment exactly once. */
    if(charger_write(0xc0,want)){
        p1551_fault=true;p1549_st.io_fault=true;p1551_rollback(2048u);return;
    }
    struct p1549_snapshot after=p1549_read(b,battery_ok);
    uint8_t after12=0;bool after12_ok=read8(CHARGER,0xc3,&after12)==0;
    struct p1549_snapshot expected=before;expected.i.c09=want;
    /* Exact pre/post comparison includes actual CC and all config bytes. */
    if(!p1549_same(&expected,&after) || p1551_check(&after,after12,after12_ok) || !p1551_cc_pair(&after) ||
       after12!=before12 || p1549_epoch(after.i.bc)!=after.epoch || hakios_p1551_usb_identity()!=usb ||
       (p1552_input_profile && p1552_cc_generation(&after)!=cc_epoch) ||
       (p1553_input_profile && (p1591_input_profile?p1591_irq_generation()!=irq_epoch:p1553_irq_generation()!=irq_epoch))){
        p1551_fault=true;p1549_st.io_fault=true;p1551_rollback(4096u);return;
    }
    p1549_st.input_epoch=after.epoch;p1549_st.input_cc0=after.cc0;p1549_st.input_cc1=after.cc1;p1551_lease_usb=usb;
    if(p1552_input_profile){p1549_st.input_bc=after.i.bc;p1549_st.input_path=p1591_input_profile?p1591_source_path(&after.i,after.cc_valid,after.cc0,after.cc1):p1552_source_path(&after.i,after.cc_valid,after.cc0,after.cc1);p1552_lease_cc_epoch=cc_epoch;}
    p1553_lease_irq_epoch=irq_epoch;
    p1551_c12=after12;p1551_mode=after.i.c00;p1551_charge=after.i.c02;p1551_float=after.i.c04;
    p1551_protect=after.i.c06&~3u;
    uint64_t duration=0;nanoseconds_to_absolutetime(600000000000ull,&duration);
    p1551_last_monitor=mach_absolute_time();p1551_deadline_at=p1551_last_monitor+duration;
    p1551_active=true;p1551_raised=true;p1551_ma=900;p1551_guard=0;p1551_publish();
    if(p1552_input_profile)say("p1552-input: path=%u cc_epoch=%llu initial_ma=%u scope=qualified_register_lease\n",p1549_st.input_path,(unsigned long long)cc_epoch,p142_input_ma(before.i.c09));
    say("p1551-input: verified input=900 charge=%u epoch=%llu cc=%02x/%02x lease_s=600\n",
        (after.i.c02&63u)*50u,(unsigned long long)after.epoch,after.cc0,after.cc1);
}
static int p1551_input_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t seq=__atomic_load_n(&p1551_seq,__ATOMIC_SEQ_CST);
    if(seq&1u)return EBUSY;
    uint64_t v=__atomic_load_n(&p1551_pub,__ATOMIC_SEQ_CST),at=__atomic_load_n(&p1551_pub_at,__ATOMIC_SEQ_CST);
    if(seq!=__atomic_load_n(&p1551_seq,__ATOMIC_SEQ_CST))return EBUSY;
    uint64_t now=mach_absolute_time(),ns=0;
    if(at && now>=at)absolutetime_to_nanoseconds(now-at,&ns);
    unsigned age=at && now>=at && ns/1000000u<0xffffffffu?(unsigned)(ns/1000000u):0xffffffffu;
    char out[320];snprintf(out,sizeof(out),"version=1 enabled=%u age_ms=%u guard=%u input_ma=%u stable=%u attempted=%u active=%u raised=%u rollback_attempted=%u rollback_verified=%u fault=%u scope=%s",
        hakios_p1551_requested() && __atomic_load_n(&p1549_enabled,__ATOMIC_ACQUIRE),
        age,(unsigned)(v&65535u),(unsigned)((v>>16)&65535u),(unsigned)((v>>32)&255u),
        (unsigned)((v>>40)&1u),(unsigned)((v>>41)&1u),(unsigned)((v>>42)&1u),
        (unsigned)((v>>43)&1u),(unsigned)((v>>44)&1u),(unsigned)((v>>45)&1u),
        hakios_p1552_requested()?"qualified_source_lease":"qualified_cdp_lease");
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1551_input_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1551_input_stats,"A","Qualified CDP bounded input-only lease");
static int p1556_input_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[192];snprintf(out,sizeof(out),"version=1 detail=%u renewals=%u sessions=%u watching=%u scope=qualified_session_not_current",
        __atomic_load_n(&p1556_detail,__ATOMIC_ACQUIRE),__atomic_load_n(&p1556_renewals,__ATOMIC_RELAXED),__atomic_load_n(&p1556_sessions,__ATOMIC_RELAXED),__atomic_load_n(&p1552_watch_cc,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1556_input_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1556_input_stats,"A","Source diagnostics and clean-session renewals");
/* Keep the reader with the battery-owned publication, after its declaration. */
static int p1559_cc_battery(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[160];snprintf(out,sizeof(out),"version=1 reason=%u request=%u scope=read_only_battery_gate",
        __atomic_load_n(&p1559_audit_battery_reason,__ATOMIC_ACQUIRE),__atomic_load_n(&p1556_probe_allowed,__ATOMIC_ACQUIRE));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1559_cc_battery,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1559_cc_battery,"A","Read-only independent battery audit gate");
static int p1591_charger_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v=__atomic_load_n(&p1551_pub,__ATOMIC_SEQ_CST);
    char out[288];
    snprintf(out,sizeof(out),"version=1 enabled=%u vsafe0v_fix=1 sink_pd19_wdt=1 irq_block=%u input_ma=%u active=%u raised=%u rollback_verified=%u fault=%u guard=%u path=%u rearms=%u scope=p1591_vsafe0v_cdp_input_lease",
        p1591_input_profile && __atomic_load_n(&p1549_enabled,__ATOMIC_ACQUIRE),
        __atomic_load_n(p1591_irq_block_slot(),__ATOMIC_ACQUIRE),
        (unsigned)((v>>16)&65535u),(unsigned)((v>>41)&1u),(unsigned)((v>>42)&1u),
        (unsigned)((v>>44)&1u),(unsigned)((v>>45)&1u),(unsigned)(v&65535u),
        (unsigned)p1549_st.input_path,__atomic_load_n(&p1592_chg_hyst_st.rearms,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1591_charger_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1591_charger_stats,"A","P1591 VSAFE0V fix, Sink PD19 WDT decoupling and 900mA input lease");
unsigned hakios_p1594_chg_saves_get(void);
unsigned hakios_p1594_chg_saves_get(void){return __atomic_load_n(&p1594_chg_saves,__ATOMIC_RELAXED);}
#endif
