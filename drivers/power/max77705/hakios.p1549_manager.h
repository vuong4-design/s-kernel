#ifndef HAKIOS_P1549_MANAGER_H
#define HAKIOS_P1549_MANAGER_H
#include "hakios.p1549_policy.h"
/* Included once after MAX77705 bus and legacy watchdog functions.
 * P1549 accounting is only for this manager; c51 input lease is accounted
 * separately by p1551_input_stats. Only the battery worker writes. The USB
 * observer merely publishes BC transitions; it never writes charger. */
static unsigned p1549_enabled;
static struct p1549_state p1549_st;
static uint64_t p1549_seq,p1549_at,p1549_a,p1549_b,p1549_c,p1549_d,p1549_e,p1549_f,p1549_g,p1549_h;
static unsigned p1549_writes,p1549_verified,p1549_errors,p1549_kicks,p1549_downs,p1549_offs;
static unsigned p1550_cc_retained;
static uint64_t p1549_last_kick;
static uint64_t p1567_wdt_report_s;
static unsigned p1567_wdt_report_key;
static bool p1567_wdt_reported;
static struct p1570_buck p1570_buck_state;
static uint64_t p1570_buck_pub;
struct p1549_snapshot {
    struct p142_charge_in i;
    uint8_t cc0,cc1,c12,pd0,pd1;
    bool cc_valid,c12_valid,pd_valid;
    uint64_t epoch;
};
/* Single-worker last snapshot; the input manager does not repeat the
 * entire I2C scan when merely evaluating an ineligible candidate. */
static struct p1549_snapshot p1551_last_snapshot;
static uint64_t p1549_epoch(uint8_t bc){
    uint64_t a=__atomic_load_n(&p1549_link_word,__ATOMIC_ACQUIRE);
    uint64_t at=__atomic_load_n(&p1549_link_at,__ATOMIC_ACQUIRE),ns=0,now=mach_absolute_time();
    if(!at || now<at || a!=__atomic_load_n(&p1549_link_word,__ATOMIC_ACQUIRE) ||
       (a&511u)!=(256u|bc))return 0;
    absolutetime_to_nanoseconds(now-at,&ns);
    return ns<=1500000000ull?a>>9:0;
}
static struct p1549_snapshot p1549_read(const struct hakios_battery_state *b,bool battery_ok){
    struct p1549_snapshot x={0};
    struct p142_charge_in *i=&x.i;
    i->valid=read8(MUIC,MUIC_BC_STATUS,&i->bc)==0 &&
        read8(MUIC,MUIC_USBC_STATUS1,&i->st1)==0 &&
        read8(CHARGER,CHG_INT_OK,&i->ok)==0 &&
        read8(CHARGER,0xb3,&i->dtls00)==0 && read8(CHARGER,CHG_DTLS_01,&i->dtls01)==0 &&
        read8(CHARGER,0xb5,&i->dtls02)==0 && read8(CHARGER,CHG_CNFG_00,&i->c00)==0 &&
        read8(CHARGER,0xb9,&i->c02)==0 && read8(CHARGER,0xbb,&i->c04)==0 &&
        read8(CHARGER,CHG_CNFG_06,&i->c06)==0 && read8(CHARGER,0xc0,&i->c09)==0;
    if(hakios_p1568_requested()){
        uint8_t cp[4]={0};
        x.cc_valid=x.pd_valid=locked_read(MUIC,0x0a,cp,sizeof(cp))==0;
        x.cc0=cp[0];x.cc1=cp[1];x.pd0=cp[2];x.pd1=cp[3];
        x.c12_valid=read8(CHARGER,0xc3,&x.c12)==0;
    }else x.cc_valid=read8(MUIC,0x0a,&x.cc0)==0 && read8(MUIC,0x0b,&x.cc1)==0;
    i->temp_valid=battery_ok && b->present && last_adc>=0;
    i->temp=battery_ok?b->temperature_hundredths:-27300;
    i->uv=battery_ok?b->voltage_uv:0;i->soc=battery_ok?b->percent_hundredths:0;
    i->host=hakios_p127142_usb_host();i->siop=hakios_display_requested_on()!=0;
    uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);i->seconds=ns/1000000000ull;
    x.epoch=p1549_epoch(i->bc);
    /* No transaction after a failed gauge read, even a downward one. */
    if(!battery_ok || !b->present)i->valid=false;
    return x;
}
static bool p1549_same(const struct p1549_snapshot *a,const struct p1549_snapshot *b){
    const struct p142_charge_in *i=&a->i,*j=&b->i;
    return i->valid && j->valid && a->cc_valid && b->cc_valid && a->epoch==b->epoch &&
        a->cc0==b->cc0 && a->cc1==b->cc1 && i->bc==j->bc && i->st1==j->st1 &&
        i->host==j->host && i->ok==j->ok && i->dtls00==j->dtls00 &&
        i->dtls01==j->dtls01 && i->dtls02==j->dtls02 && i->c00==j->c00 &&
        i->c02==j->c02 && i->c04==j->c04 && i->c09==j->c09 &&
        (i->c06&~3u)==(j->c06&~3u);
}
static bool p1549_after(const struct p1549_snapshot *a,const struct p1549_snapshot *b,const struct p1549_plan *p){
    const struct p142_charge_in *i=&a->i,*j=&b->i;
    if(!j->valid || !b->cc_valid || a->epoch!=b->epoch ||
       a->cc0!=b->cc0 || a->cc1!=b->cc1 || i->bc!=j->bc || i->host!=j->host ||
       !p1549_base(j) || (i->c06&~3u)!=(j->c06&~3u) || i->c04!=j->c04)return false;
    if(j->c00!=(p->action==P1549_CHARGE_OFF?p->want:i->c00) ||
       j->c02!=(p->action==P1549_CHARGE_DOWN?p->want:i->c02) ||
       j->c09!=(p->action==P1549_INPUT_DOWN?p->want:i->c09))return false;
    unsigned chg=j->dtls01&15u;
    if(p->action==P1549_WDT &&
       ((j->ok&(chg==8u?0xccu:0xdcu))!=(chg==8u?0xccu:0xdcu) || !(j->c00&16u)))return false;
    return chg<=4u || ((p->action==P1549_CHARGE_OFF || p->action==P1549_INPUT_DOWN || p->action==P1549_CHARGE_DOWN || p1549_st.owned_off) &&
        (j->c00&15u)==4u && chg==8u);
}
static bool p1570_physical_snapshot(const struct p1549_state *s,const struct p1549_snapshot *x){
    return p1570_buck_physical(s,&x->i,x->cc_valid,x->pd_valid,x->c12_valid,x->cc0,x->cc1,x->pd0,x->pd1,x->c12);
}
static bool p1570_same_source(const struct p1549_snapshot *a,const struct p1549_snapshot *b,uint64_t usb,uint64_t gen){
    return a->epoch && a->epoch==b->epoch && a->pd_valid && b->pd_valid && a->pd0==b->pd0 && a->pd1==b->pd1 &&
        a->c12_valid && b->c12_valid && a->c12==b->c12 && usb==hakios_p1551_usb_identity() &&
        gen && gen==p1570_hard_generation();
}
static void p1549_manage(const struct hakios_battery_state *b,bool battery_ok){
    uint64_t at=mach_absolute_time();
    struct p1549_snapshot x=p1549_read(b,battery_ok);
    bool due=!p1549_last_kick || x.i.seconds<p1549_last_kick || x.i.seconds-p1549_last_kick>=20u;
    p1549_st.protect68=hakios_p1568_requested() && p1552_wired_ok(&x.i,x.c12_valid,x.c12);
    p1549_st.wdt_block68=hakios_p1568_requested() && (p1549_st.p1591?p1591_wdt_pd_block(x.pd_valid,x.cc0,x.cc1,x.pd0,x.pd1):p1568_wdt_pd_block(x.pd_valid,x.cc0,x.cc1,x.pd0));
    struct p1549_plan p=p1549_step(&p1549_st,&x.i,x.cc_valid,x.cc0,x.cc1,x.epoch,due);
    bool profile70=hakios_p1568_requested()!=0 && !p1549_st.p1591, fallback70=false;
    uint64_t gen70=profile70?p1570_hard_generation():0,usb70=profile70?hakios_p1551_usb_identity():0;
    struct p1570_buck *b70=&p1570_buck_state;
    if(profile70){
        p1570_buck_sample(b70,&p1549_st,&x.i,p1570_physical_snapshot(&p1549_st,&x),x.epoch,usb70,gen70,p1549_last_kick);
        fallback70=p1570_buck_plan(b70,&p1549_st,&x.i,p1570_physical_snapshot(&p1549_st,&x),x.epoch,usb70,gen70,p1549_last_kick,due,&p);
    }
    unsigned result=0;
    uint64_t kick_before=p1549_last_kick;
    if(p.action){
        struct p1549_snapshot before=p1549_read(b,battery_ok);
        /* All actions are checked AGAIN against current source/mode/protect.
         * Pure step is evaluated on a copy to avoid counting time twice. */
        struct p1549_state copy=p1549_st;
        copy.protect68=hakios_p1568_requested() && p1552_wired_ok(&before.i,before.c12_valid,before.c12);
        copy.wdt_block68=hakios_p1568_requested() && (copy.p1591?p1591_wdt_pd_block(before.pd_valid,before.cc0,before.cc1,before.pd0,before.pd1):p1568_wdt_pd_block(before.pd_valid,before.cc0,before.cc1,before.pd0));
        struct p1549_plan check=p1549_step(&copy,&before.i,before.cc_valid,before.cc0,before.cc1,before.epoch,due);
        bool check70=fallback70 && p1570_same_source(&x,&before,usb70,gen70) &&
            p1570_buck_plan(b70,&copy,&before.i,p1570_physical_snapshot(&copy,&before),before.epoch,usb70,gen70,p1549_last_kick,due,&check);
        uint64_t elapsed=0;absolutetime_to_nanoseconds(mach_absolute_time()-at,&elapsed);
        if(elapsed>500000000ull || !p1549_same(&x,&before) || (fallback70 && (!check70 || !p1570_same_source(&x,&before,usb70,gen70))) || check.action!=p.action ||
           check.reg!=p.reg || check.want!=p.want || !p1549_write_allowed(&before.i,&p) ||
           (p.action!=P1549_WDT && !before.epoch) ||
           p1549_epoch(before.i.bc)!=before.epoch ||
           (hakios_p1568_requested() && (!x.pd_valid || !before.pd_valid || x.pd0!=before.pd0)) ||
           ((p.guard&P1549_BAD_CC) && p.action>P1549_WDT && hakios_p1568_requested() && (!x.c12_valid || !before.c12_valid || x.c12!=before.c12 || !copy.protect68))){
            p1549_st.stable=0;p1549_st.legacy_wdt_epoch=0;p.bc_candidate_ma=0;result=1;
            /* Preserve a terminal observation from the recheck even when no write occurred. */
            if(copy.terminal)p1549_st.terminal=true;
        }else{
            if(fallback70 && p.action==P1549_CHARGE_OFF)b70->attempted=true;
            p1549_writes++;
            if(charger_write(p.reg,p.want)){
                p1549_errors++;p1549_st.io_fault=true;x.i.valid=false;result=2;
            }else{
                struct p1549_snapshot after=p1549_read(b,battery_ok);
                uint64_t post70=0;if(fallback70)absolutetime_to_nanoseconds(mach_absolute_time()-at,&post70);
                if(!p1549_after(&before,&after,&p) ||
                   (fallback70 && (post70>500000000ull || !p1570_same_source(&before,&after,usb70,gen70) ||
                     !p1570_physical_snapshot(&p1549_st,&after) || after.i.c00!=0x14u ||
                     (p.action==P1549_WDT && (after.i.dtls01&15u)!=8u))) ||
                   (hakios_p1568_requested() && (!after.pd_valid || before.pd0!=after.pd0)) ||
                   ((p.guard&P1549_BAD_CC) && p.action>P1549_WDT && hakios_p1568_requested() && (!after.c12_valid || before.c12!=after.c12))){
                    p1549_errors++;p1549_st.io_fault=true;x.i.valid=false;result=3;
                }else{
                    p1549_verified++;result=4;
                    if(p.action==P1549_WDT){
                        p1549_kicks++;p1549_last_kick=after.i.seconds;
                        if(fallback70)b70->kicks++;
                        else if(profile70 && after.cc0==0 && after.cc1==8 && after.pd_valid && !after.pd0 &&
                                after.pd1==7 && after.c12_valid && after.c12==0x60 && after.i.bc==0x82 && after.i.host &&
                                !__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE))
                            p1570_buck_clean(b70,after.epoch,hakios_p1551_usb_identity(),after.i.seconds);
                        if(!fallback70 && p1549_st.integrated && after.cc0==0x71u && after.cc1==8u)__atomic_fetch_add(&p1550_cc_retained,1,__ATOMIC_RELAXED);
                        if(p1549_st.integrated && after.epoch && after.i.bc==0x82 && after.i.host &&
                           after.cc0==0 && after.cc1==8 && p1548_inherited_limit(&after.i))
                            p1549_st.legacy_wdt_epoch=after.epoch;
                    }
                    else if(p.action==P1549_CHARGE_OFF){
                        p1549_offs++;p1549_st.owned_off=true;p1549_st.off_epoch=after.epoch;
                        if(fallback70){b70->owned=true;b70->off_s=after.i.seconds;}
                    }else p1549_downs++;
                    x=after;
                }
            }
        }
    }
    if(profile70){
        if(fallback70 && result!=4)b70->retired=true;
        uint64_t pub70=(uint64_t)b70->streak|((uint64_t)b70->attempted<<8)|((uint64_t)b70->owned<<9)|
            ((uint64_t)b70->retired<<10)|((uint64_t)b70->kicks<<16);
        uint64_t old70=__atomic_exchange_n(&p1570_buck_pub,pub70,__ATOMIC_ACQ_REL);
        if(old70!=pub70 || fallback70)say("p1570-buck: at=%llu gen=%llu streak=%u attempted=%u owned=%u retired=%u kicks=%u action=%u result=%u mode=%02x state=%u pd=%02x/%02x input_ma=%u scope=nearfull_buck_only_not_pd_recovery\n",
            (unsigned long long)at,(unsigned long long)gen70,b70->streak,b70->attempted,b70->owned,b70->retired,b70->kicks,
            fallback70?p.action:0u,fallback70?result:0u,x.i.c00,x.i.dtls01&15u,x.pd0,x.pd1,p142_input_ma(x.i.c09));
    }
    if(hakios_p1568_requested() && p.action>P1549_WDT && (p.guard&P1549_BAD_CC))
        say("p1568-protect: at=%llu action=%u result=%u reg=%02x want=%02x input_ma=%u charge_ma=%u cc=%02x/%02x pd=%02x c12=%02x scope=lower_only_verified_if_result4\n",
            (unsigned long long)at,p.action,result,p.reg,p.want,p142_input_ma(x.i.c09),(x.i.c02&63u)*50u,x.cc0,x.cc1,x.pd0,x.c12);
    if(p1549_st.io_fault){p.guard|=P1549_LATCH;p.bc_candidate_ma=0;p1549_st.stable=0;}
    if(p.action>P1549_WDT){p.bc_candidate_ma=0;p1549_st.stable=0;}
    unsigned flags=(p1549_st.hot?1u:0u)|(p1549_st.cold?2u:0u)|(p1549_st.full?4u:0u)|
        (p1549_st.expired?8u:0u)|(p1549_st.terminal?16u:0u)|(p1549_st.io_fault?32u:0u)|
        (p1549_st.owned_off?64u:0u)|(p1549_st.reduced?128u:0u);
    p1551_last_snapshot=x;
    const struct p142_charge_in *i=&x.i;
    if(hakios_p1567_requested()){
        /* Existing worker snapshot only, not another read-to-clear IRQ.
         * Distinguish withheld pulse from failed transaction and terminal
         * state. Do not authorize maintenance from a contradictory CC tuple. */
        unsigned wdt_guard=p1548_wdt_guard(i,x.cc_valid,x.cc0,x.cc1,p1549_st.terminal || p1549_st.io_fault);
        unsigned key=(wdt_guard&0xffffu)|(p.action<<16)|(flags<<20);
        if((due || p.action==P1549_WDT || (flags&48u)) && (!p1567_wdt_reported || key!=p1567_wdt_report_key || i->seconds<p1567_wdt_report_s || i->seconds-p1567_wdt_report_s>=20u)){
            p1567_wdt_reported=true;p1567_wdt_report_key=key;p1567_wdt_report_s=i->seconds;
            if(hakios_p1568_requested())say("p1568-wdt-pd: at=%llu pd_valid=%u pd=%02x blocked=%u c12_valid=%u c12=%02x scope=raw_status_veto_not_permission\n",
                (unsigned long long)at,x.pd_valid,x.pd0,p1549_st.p1591?p1591_wdt_pd_block(x.pd_valid,x.cc0,x.cc1,x.pd0,x.pd1):p1568_wdt_pd_block(x.pd_valid,x.cc0,x.cc1,x.pd0),x.c12_valid,x.c12);
            say("p1567-wdt: at=%llu last_kick_s=%llu age_s=%llu due=%u action=%u result=%u wdt_guard=%x policy_guard=%x lease_epoch=%llu irq_block=%u valid=%u cc_valid=%u cc=%02x/%02x bc=%02x st1=%02x ok=%02x dtls=%02x/%02x/%02x cnfg=%02x/%02x/%02x/%02x/%02x scope=existing_snapshot_no_new_permission\n",
                (unsigned long long)at,(unsigned long long)kick_before,(unsigned long long)(kick_before && i->seconds>=kick_before?i->seconds-kick_before:0),due,p.action,result,wdt_guard,p.guard,
                (unsigned long long)p1549_st.legacy_wdt_epoch,__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE),i->valid,x.cc_valid,x.cc0,x.cc1,i->bc,i->st1,i->ok,i->dtls00,i->dtls01,i->dtls02,i->c00,i->c02,i->c04,i->c06,i->c09);
        }
    }
    uint64_t a=(uint64_t)p.guard|((uint64_t)p.action<<16)|((uint64_t)result<<24)|
        ((uint64_t)p.source<<32)|((uint64_t)flags<<40)|((uint64_t)(i->dtls01&15u)<<48)|
        ((uint64_t)i->valid<<56)|((uint64_t)i->temp_valid<<57)|((uint64_t)x.cc_valid<<58)|((uint64_t)i->host<<59);
    uint64_t bword=(uint64_t)(i->valid?p142_input_ma(i->c09):0u)|
        ((uint64_t)(i->valid?(i->c02&63u)*50u:0u)<<16)|((uint64_t)p.rp<<32)|((uint64_t)p.bc_candidate_ma<<48);
    uint64_t c=(uint64_t)p1549_writes|((uint64_t)p1549_verified<<32);
    uint64_t d=(uint64_t)p1549_errors|((uint64_t)p1549_kicks<<32);
    uint64_t e=(uint64_t)p1549_downs|((uint64_t)p1549_offs<<32);
    uint64_t f=(uint64_t)p1549_st.session|((uint64_t)p1549_st.stable<<32)|((uint64_t)i->bc<<40)|
        ((uint64_t)x.cc0<<48)|((uint64_t)x.cc1<<56);
    uint64_t g=(uint64_t)(uint32_t)p1549_st.charging_s|((uint64_t)(uint32_t)(battery_ok?b->current_ua/1000:0)<<32);
    __atomic_fetch_add(&p1549_seq,1,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1549_at,at,__ATOMIC_SEQ_CST);__atomic_store_n(&p1549_a,a,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1549_b,bword,__ATOMIC_SEQ_CST);__atomic_store_n(&p1549_c,c,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1549_d,d,__ATOMIC_SEQ_CST);__atomic_store_n(&p1549_e,e,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1549_f,f,__ATOMIC_SEQ_CST);__atomic_store_n(&p1549_g,g,__ATOMIC_SEQ_CST);
    __atomic_store_n(&p1549_h,x.epoch,__ATOMIC_SEQ_CST);
    __atomic_fetch_add(&p1549_seq,1,__ATOMIC_SEQ_CST);
    say("p1549-charger: at=%llu epoch=%llu session=%u bc=%02x cc=%02x/%02x rp=%u cdp_preview=%u stable=%u guard=%u action=%u result=%u flags=%u state=%u input_ma=%u charge_ma=%u writes=%u verified=%u errors=%u kicks=%u downs=%u offs=%u temp=%d current_ma=%d charging_s=%llu raise_writes=0 enable_writes=0\n",
        (unsigned long long)at,(unsigned long long)x.epoch,p1549_st.session,i->bc,x.cc0,x.cc1,p.rp,p.bc_candidate_ma,
        p1549_st.stable,p.guard,p.action,result,flags,i->dtls01&15u,i->valid?p142_input_ma(i->c09):0u,
        i->valid?(i->c02&63u)*50u:0u,p1549_writes,p1549_verified,p1549_errors,p1549_kicks,p1549_downs,p1549_offs,
        i->temp,battery_ok?b->current_ua/1000:0,(unsigned long long)p1549_st.charging_s);
}
static int p1549_charger_stats(__unused struct sysctl_oid *o,__unused void *a0,__unused int b0,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t seq=__atomic_load_n(&p1549_seq,__ATOMIC_SEQ_CST);
    if(seq&1u)return EBUSY;
    uint64_t at=__atomic_load_n(&p1549_at,__ATOMIC_SEQ_CST),a=__atomic_load_n(&p1549_a,__ATOMIC_SEQ_CST),
        b=__atomic_load_n(&p1549_b,__ATOMIC_SEQ_CST),c=__atomic_load_n(&p1549_c,__ATOMIC_SEQ_CST),
        d=__atomic_load_n(&p1549_d,__ATOMIC_SEQ_CST),e=__atomic_load_n(&p1549_e,__ATOMIC_SEQ_CST),
        f=__atomic_load_n(&p1549_f,__ATOMIC_SEQ_CST),g=__atomic_load_n(&p1549_g,__ATOMIC_SEQ_CST),
        h=__atomic_load_n(&p1549_h,__ATOMIC_SEQ_CST);
    if(seq!=__atomic_load_n(&p1549_seq,__ATOMIC_SEQ_CST))return EBUSY;
    uint64_t now=mach_absolute_time(),ns=0;
    if(at && now>=at)absolutetime_to_nanoseconds(now-at,&ns);
    unsigned age=at && now>=at && ns/1000000u<0xffffffffu?(unsigned)(ns/1000000u):0xffffffffu;
    char buf[640];
    snprintf(buf,sizeof(buf),"version=1 enabled=%u seq=%llu at=%llu age_ms=%u epoch=%llu valid=%u temp_valid=%u cc_valid=%u host=%u bc=%02x cc0=%02x cc1=%02x source=%u flags=%u state=%u guard=%u action=%u result=%u input_ma=%u charge_ma=%u rp_ma=%u cdp_preview=%u stable=%u session=%u writes=%u verified=%u errors=%u kicks=%u downs=%u offs=%u charging_s=%u current_ma=%d raise_writes=0 enable_writes=0 scope=legacy_manager_only",
        __atomic_load_n(&p1549_enabled,__ATOMIC_ACQUIRE),(unsigned long long)seq,(unsigned long long)at,age,(unsigned long long)h,
        (unsigned)((a>>56)&1),(unsigned)((a>>57)&1),(unsigned)((a>>58)&1),(unsigned)((a>>59)&1),
        (unsigned)((f>>40)&255),(unsigned)((f>>48)&255),(unsigned)(f>>56),
        (unsigned)((a>>32)&255),(unsigned)((a>>40)&255),(unsigned)((a>>48)&255),
        (unsigned)(a&65535),(unsigned)((a>>16)&255),(unsigned)((a>>24)&255),
        (unsigned)(b&65535),(unsigned)((b>>16)&65535),(unsigned)((b>>32)&65535),(unsigned)(b>>48),
        (unsigned)((f>>32)&255),(unsigned)f,(unsigned)c,(unsigned)(c>>32),
        (unsigned)d,(unsigned)(d>>32),(unsigned)e,(unsigned)(e>>32),(unsigned)g,(int32_t)(g>>32));
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1549_charger_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1549_charger_stats,"A","Bounded charger management; no raises or automatic enable");
static int p1550_charger_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    char out[192];snprintf(out,sizeof(out),"version=1 enabled=%u retained_cc_kicks=%u raise_writes=0 scope=maintenance_only",
        hakios_p1550_requested() && __atomic_load_n(&p1549_enabled,__ATOMIC_ACQUIRE),
        __atomic_load_n(&p1550_cc_retained,__ATOMIC_RELAXED));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1550_charger_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1550_charger_stats,"A","Restricted contradictory CC maintenance");
static int p1570_buck_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v=__atomic_load_n(&p1570_buck_pub,__ATOMIC_ACQUIRE);
    char out[224];snprintf(out,sizeof(out),"version=1 streak=%u attempted=%u owned=%u retired=%u kicks=%u hard_gen=%llu scope=nearfull_buck_only_not_pd_recovery",
        (unsigned)(v&255u),(unsigned)((v>>8)&1u),(unsigned)((v>>9)&1u),(unsigned)((v>>10)&1u),(unsigned)(v>>16),
        (unsigned long long)p1570_hard_generation());
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1570_buck_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1570_buck_stats,"A","Bounded near-full buck-only containment");
#endif
