#ifndef HAKIOS_P1549_POLICY_H
#define HAKIOS_P1549_POLICY_H
#include "hakios.p1548_charge.h"
#include "hakios.p1591_charger.h"
/* No current raise, charge enable, mode restart, WDT rearm or AFC.
 * BC classification is independent of Rp; it is NOT an active grant.
 * The fast source observer is a change witness, not a cable identity.
 * Scion #421 21a0c44: Samsung S9 temperature bands and session timers. */
enum {P1549_NONE=0,P1549_WDT=1,P1549_INPUT_DOWN=2,P1549_CHARGE_DOWN=3,P1549_CHARGE_OFF=4};
enum {P1549_BAD_READ=1u,P1549_BAD_SOURCE=2u,P1549_BAD_MODE=4u,P1549_BAD_CC=8u,
      P1549_HW_FAULT=16u,P1549_TEMP=32u,P1549_FULL=64u,P1549_TIMER=128u,
      P1549_LATCH=256u,P1549_OWN_OFF=512u,P1549_NO_RAISE=1024u,P1549_OBSERVER=2048u};
struct p1549_state {
    bool hot,cold,reduced,full,expired,terminal,io_fault,owned_off,attached,integrated,protect68,wdt_block68,p1591;
    unsigned absent,session,stable,last_key;
    uint64_t last_seconds,charging_s,last_epoch,off_epoch,session_start,legacy_wdt_epoch,input_epoch;
    uint8_t input_cc0,input_cc1,input_bc,input_path;
};
struct p1549_plan {
    unsigned action,guard,source,bc_candidate_ma,source_stable,rp,cc_path;
    uint8_t reg,want;
};
static inline bool p1549_absent(const struct p142_charge_in *i){
    /* OVLO (2) is never detach evidence. */
    return i->valid && !(i->bc&128u) && !(i->ok&64u) && (i->st1>>4)==0 &&
        ((i->dtls00>>5)&3u)<2u;
}
static inline bool p1549_base(const struct p142_charge_in *i){
    return i->valid && (i->bc&128u) && (i->st1>>4)==2u &&
        ((i->dtls00>>5)&3u)==3u && (i->ok&0x4cu)==0x4cu &&
        ((i->dtls01>>4)&7u)==3u && !(i->dtls02&15u) &&
        ((i->c00&15u)==4u || (i->c00&15u)==5u) && (i->c06&12u)==12u;
}
static inline bool p1549_cc_safe(const struct p142_charge_in *i,bool valid,uint8_t c0,uint8_t c1){
    /* Exact observed contradiction only permits no-raise protective
     * writes/maintenance, never a grant. Other CC faults stay blocked. */
    return valid && (p1548_rp_ma(c0,c1) ||
        (c0==0 && c1==8 && p1549_base(i) && p1548_inherited_limit(i)));
}
/* Independent final no-increase gate at the hardware transaction boundary. */
static inline bool p1549_write_allowed(const struct p142_charge_in *i,const struct p1549_plan *p){
    if(!p1549_base(i) || p142_float_mv(i->c04)>4350u)return false;
    unsigned chg=i->dtls01&15u;
    if(chg>4u && !((i->c00&15u)==4u && chg==8u))return false;
    switch(p->action){
    case P1549_WDT: return p->reg==0xbdu && (i->c00&16u) &&
        (i->ok&(chg==8u?0xccu:0xdcu))==(chg==8u?0xccu:0xdcu) &&
        p->want==(uint8_t)((i->c06&~3u)|1u);
    case P1549_INPUT_DOWN: return p->reg==0xc0u && (p->want&128u)==(i->c09&128u) &&
        p142_input_ma(p->want)<p142_input_ma(i->c09) && p142_input_ma(p->want)<=500u;
    case P1549_CHARGE_DOWN: return p->reg==0xb9u && (p->want&192u)==(i->c02&192u) &&
        (p->want&63u)<(i->c02&63u) && (p->want&63u)<=9u;
    case P1549_CHARGE_OFF: return p->reg==0xb7u && (i->c00&15u)==5u &&
        p->want==(uint8_t)(i->c00&~1u);
    default:return false;
    }
}
/* A confirmed BC1.2 CDP and a coherent sink attach are separate witnesses.
 * Default Rp is sufficient for CDP classification; contradictory CC is not.
 * No PD, no DCP assumption, no host enumeration as current permission. */
static inline unsigned p1551_source_guard(const struct p142_charge_in *i,bool cc_valid,uint8_t c0,uint8_t c1,uint64_t epoch){
    unsigned why=0;
    if(!i->valid || !i->temp_valid)why|=1u;
    if(!epoch || i->bc!=0x82 || !i->host)why|=2u;
    if(!cc_valid || !p1548_rp_ma(c0,c1))why|=4u;
    if(p1548_wdt_guard(i,cc_valid,c0,c1,false))why|=8u;
    if((i->c02&63u)>9u || p142_input_ma(i->c09)>900u)why|=16u;
    return why;
}
/* Samsung pinned max77705_check_cnfg12_reg: wired expects both
 * select bits, wireless 0x40. Verify the actual physical path as well. */
static inline bool p1552_wired_ok(const struct p142_charge_in *i,bool valid,uint8_t c12){
    return i->valid && valid && (c12&0x60u)==0x60u && p1548_physical_input(i) &&
        !(i->ok&0x20u) && !(i->dtls00&0x18u) && (i->st1&7u)==7u;
}
/* Distinct source permissions: verified CDP with clean sink CC, or
 * clean 1.5/3A Rp with exact SDP classification. Neither accepts a
 * contradictory CC tuple, unknown BC, water, VCONN or DCD timeout. */
static inline unsigned p1552_source_path(const struct p142_charge_in *i,bool cv,uint8_t c0,uint8_t c1){
    unsigned rp=cv?p1548_rp_ma(c0,c1):0;
    if(!rp || (c0&8u))return 0;
    if(i->bc==0x82)return 1;
    if(i->bc==0x81 && rp>=1500u)return 2;
    return 0;
}
static inline unsigned p1552_source_guard(const struct p142_charge_in *i,bool cv,uint8_t c0,uint8_t c1,uint64_t epoch){
    unsigned why=p1551_source_guard(i,cv,c0,c1,epoch);
    if(i->bc==0x81 && p1552_source_path(i,cv,c0,c1)==2 && epoch && i->host)why&=~2u;
    if(!p1552_source_path(i,cv,c0,c1))why|=4u;
    return why;
}
static inline bool p1551_rollback_allowed(uint8_t mode,uint8_t protect,uint8_t limit){
    return ((mode&15u)==4u || (mode&15u)==5u) && (protect&12u)==12u &&
        p142_input_ma(limit)>475u && p142_input_ma(limit)<=900u;
}
static inline bool p1591_lease_matches(const struct p1549_state *s,const struct p142_charge_in *i,bool cv,uint8_t c0,uint8_t c1,uint64_t epoch){
    return s->input_epoch && s->input_epoch==epoch && s->input_bc==i->bc &&
        p142_input_ma(i->c09)==900u && p1591_charge_cap_ok(i) &&
        !s->terminal && !s->io_fault && !s->expired && !s->hot && !s->cold &&
        p1591_source_path(i,cv,c0,c1)!=0u && !p1591_source_guard(i,cv,c0,c1,epoch);
}
static inline bool p1551_lease_matches(const struct p1549_state *s,const struct p142_charge_in *i,bool cv,uint8_t c0,uint8_t c1,uint64_t epoch){
    if(s->p1591)return p1591_lease_matches(s,i,cv,c0,c1,epoch);
    return s->input_epoch && s->input_epoch==epoch && c0==s->input_cc0 && c1==s->input_cc1 &&
        p142_input_ma(i->c09)==900u && !s->terminal && !s->io_fault && !s->expired && !s->hot && !s->cold &&
        (s->input_path?(s->input_bc==i->bc && s->input_path==p1552_source_path(i,cv,c0,c1) &&
         !p1552_source_guard(i,cv,c0,c1,epoch)):!p1551_source_guard(i,cv,c0,c1,epoch));
}
/* P1568: protection is not a CC grant. Accept only an independently
 * healthy wired 5V CDP path and a valid dry contradictory status.
 * No role/PD/IRQ writes, no watchdog permission, no new mode enable.
 * Caller repeats the exact snapshot and the entire plan before writing. */
/* Vendor PDMSG16/19 = received/sent hard reset. A fresh read failure
 * or a nonzero PD message with unresolved CC never grants a WDT pulse. */
static inline bool p1568_wdt_pd_block(bool valid,uint8_t c0,uint8_t c1,uint8_t pd){
    return !valid || pd==0x16u || pd==0x19u || (pd && !p1548_rp_ma(c0,c1));
}
static inline bool p1568_protect_ok(const struct p1549_state *s,const struct p142_charge_in *i,bool cv,uint8_t c0,uint8_t c1,uint64_t epoch){
    unsigned pin=c0>>6,rp=(c0>>4)&3u;
    bool dry=cv && c1==8u && (c0==0u || ((c0&15u)==1u && (pin==1u || pin==2u) && rp));
    return s->protect68 && !s->terminal && !s->io_fault && epoch && dry && i->host &&
        i->bc==0x82 && p1549_base(i) && p1548_physical_input(i) &&
        (i->st1&7u)==7u && !(i->ok&0x20u) && !(i->dtls00&0x18u) &&
        (i->dtls01&15u)<=4u && i->temp_valid && i->temp>=0 && i->temp<4500 &&
        i->uv>=3000000 && i->uv<=4350000 && p142_float_mv(i->c04)<=4350u;
}
/* P1570: one bounded near-full buck-only containment lease, NOT sink PD
 * recovery. Exact previously healthy CDP session + sole-owner hard-reset
 * generation, independent charger physical evidence, no source grant.
 * Never kick in charging mode on PD19; never turn CHG back on. */
struct p1570_buck {
    uint64_t epoch,usb,clean_s,gen,first_s,last_s,off_s;
    unsigned streak,kicks;
    bool attempted,owned,retired;
};
static inline bool p1570_hard_tuple(bool valid,bool baseline,bool blocked,uint8_t uic,uint8_t cc,uint8_t pd,uint8_t sysmsg,
        uint8_t c0,uint8_t c1,uint8_t p0,uint8_t p1){
    return valid && baseline && !blocked && uic==0x04u && cc==0 && pd==0x80u && sysmsg==5u &&
        c0==0x71u && c1==8u && p0==0x19u && p1==7u;
}
static inline void p1570_buck_clean(struct p1570_buck *b,uint64_t epoch,uint64_t usb,uint64_t now){
    if(!b->attempted && !b->retired && !b->gen && epoch && (usb&1u) && now){
        b->epoch=epoch;b->usb=usb;b->clean_s=now;
    }
}
static inline bool p1570_buck_physical(const struct p1549_state *s,const struct p142_charge_in *i,
        bool cv,bool pv,bool c12v,uint8_t c0,uint8_t c1,uint8_t pd0,uint8_t pd1,uint8_t c12){
    return s->attached && s->integrated && s->wdt_block68 && !s->terminal && !s->io_fault && !s->expired && !s->hot && !s->cold && !s->input_epoch &&
        cv && pv && c12v && c0==0x71u && c1==8u && pd0==0x19u && pd1==7u && c12==0x60u &&
        i->host && i->bc==0x82u && i->st1==0x2fu && p1549_base(i) &&
        (i->ok&0xecu)==0xccu && i->dtls00==0xe0u && i->dtls02==0 &&
        i->c09==0x12u && i->c02==0x49u && i->c04==0x13u && (i->c06&~3u)==0x0cu &&
        i->temp_valid && i->temp>=1000 && i->temp<=3900 &&
        i->soc>=9800 && i->soc<=10100 && i->uv>=4100000 && i->uv<=4350000;
}
static inline bool p1570_buck_same(const struct p1570_buck *b,uint64_t epoch,uint64_t usb,uint64_t gen){
    return !b->retired && b->clean_s && epoch && epoch==b->epoch && usb==b->usb && (usb&1u) && gen && (!b->gen || gen==b->gen);
}
static inline void p1570_buck_sample(struct p1570_buck *b,const struct p1549_state *s,const struct p142_charge_in *i,
        bool physical,uint64_t epoch,uint64_t usb,uint64_t gen,uint64_t lastkick){
    if(b->retired)return;
    if(b->owned){
        if(!physical || !p1570_buck_same(b,epoch,usb,gen) || !s->owned_off || s->off_epoch!=epoch ||
           i->c00!=0x14u || i->seconds<b->off_s || i->seconds-b->off_s>=360u || b->kicks>=18u ||
           ((i->dtls01&15u)!=8u && (i->seconds-b->off_s>10u || (i->dtls01&15u)>4u)))b->retired=true;
        return;
    }
    if(b->attempted)return;
    if(b->gen && !p1570_buck_same(b,epoch,usb,gen)){b->retired=true;return;}
    bool ok=physical && p1570_buck_same(b,epoch,usb,gen) && lastkick==b->clean_s &&
        i->seconds>=lastkick && i->seconds-lastkick<=60u && i->c00==0x15u &&
        (i->dtls01&15u)<=4u && (i->ok&0xdcu)==0xdcu;
    if(!ok){b->streak=0;b->first_s=b->last_s=0;return;}
    if(b->last_s && i->seconds==b->last_s)return; // one battery sample, not the transaction recheck
    if(!b->last_s || i->seconds<b->last_s || i->seconds-b->last_s<4u || i->seconds-b->last_s>6u){
        b->streak=1;b->first_s=i->seconds;
    }else if(b->streak<3u)b->streak++;
    b->gen=gen;b->last_s=i->seconds;
}
/* Overlay only a NONE plan. Ordinary protective downshifts take priority.
 * Caller independently validates the same plan and complete raw witness
 * before and after the transaction. No grant after expiry or fault. */
static inline bool p1570_buck_plan(const struct p1570_buck *b,const struct p1549_state *s,
        const struct p142_charge_in *i,bool physical,uint64_t epoch,uint64_t usb,uint64_t gen,
        uint64_t lastkick,bool due,struct p1549_plan *p){
    if(p->action || !physical || !p1570_buck_same(b,epoch,usb,gen) || b->gen!=gen)return false;
    if(!b->attempted && b->streak>=3u && i->seconds>=b->first_s && i->seconds-b->first_s>=8u &&
       i->seconds>=b->last_s && i->seconds-b->last_s<=1u && lastkick==b->clean_s &&
       i->seconds>=lastkick && i->seconds-lastkick<=60u && i->c00==0x15u &&
       (i->dtls01&15u)<=4u && (i->ok&0xdcu)==0xdcu){
        p->action=P1549_CHARGE_OFF;p->reg=0xb7;p->want=0x14;
    }else if(b->attempted && b->owned && due && s->owned_off && s->off_epoch==epoch && i->c00==0x14u &&
             (i->dtls01&15u)==8u && i->seconds>=b->off_s && i->seconds-b->off_s<360u &&
             b->kicks<18u && lastkick && i->seconds>=lastkick && i->seconds-lastkick<75u){
        p->action=P1549_WDT;p->reg=0xbd;p->want=(i->c06&~3u)|1u;
    }else return false;
    p->guard|=P1549_BAD_CC;p->bc_candidate_ma=0;p->source_stable=0;
    return true;
}
static inline struct p1549_plan p1549_step(struct p1549_state *s,const struct p142_charge_in *i,
        bool cc_valid,uint8_t cc0,uint8_t cc1,uint64_t epoch,bool due_wdt){
    struct p1549_plan p={.guard=P1549_NO_RAISE,.source=p142_source_of(i->bc)};
    unsigned chg=i->dtls01&15u,mode=i->c00&15u,chgin=(i->dtls00>>5)&3u,bat=(i->dtls01>>4)&7u;
    bool owned91=s->p1591 && s->input_epoch!=0u && s->input_epoch==epoch && p142_input_ma(i->c09)==900u && p1591_charge_cap_ok(i);
    p.rp=cc_valid?(s->p1591?p1591_rp_ma(cc0,cc1):p1548_rp_ma(cc0,cc1)):0;
    p.cc_path=s->p1591?p1591_cc_path(i,cc_valid,cc0,cc1,owned91):p1548_cc_path(i,cc_valid,cc0,cc1);
    if(!i->valid){s->absent=0;s->stable=0;s->legacy_wdt_epoch=0;s->last_seconds=0;p.guard|=P1549_BAD_READ;return p;}
    /* Thermal alarm permits only a one-way protective CHG-off action. */
    bool hard_fault=chgin==2u || (i->dtls02&15u) || chg==6u || chg==10u || chg==11u ||
       p142_float_mv(i->c04)>4350u || (i->temp_valid && i->uv>4350000) ||
       ((i->bc&128u) && (bat==0u || bat==2u || bat==5u));
    bool thermal_alarm=i->temp_valid && i->temp>=4500;
    if(hard_fault || thermal_alarm)s->terminal=true;
    if(p1549_absent(i)){
        s->legacy_wdt_epoch=0;
        if(s->absent<2u)s->absent++;
        if(s->absent==2u && s->attached){
            /* Terminal/ambiguous I/O faults remain latched for this boot.
             * Clear only the nonterminal session after physical absence. */
            bool terminal=s->terminal,io_fault=s->io_fault,integrated=s->integrated;
            unsigned session=s->session;bool protect68=s->protect68,p1591=s->p1591;
            *s=(struct p1549_state){.terminal=terminal,.io_fault=io_fault,.absent=2,.session=session,.integrated=integrated,.protect68=protect68,.p1591=p1591};
        }
        s->stable=0;s->last_seconds=0;p.guard|=P1549_BAD_SOURCE;return p;
    }
    s->absent=0;
    if(!s->attached && (i->bc&128u)){s->attached=true;s->session++;s->session_start=i->seconds;}
    if(s->owned_off && (epoch!=s->off_epoch || mode!=4u))s->owned_off=false;
    if(i->temp_valid){
        if(i->temp>=4100)s->hot=true;
        else if(i->temp<=3900)s->hot=false;
        if(i->temp<=500)s->cold=true;
        else if(i->temp>=1000)s->cold=false;
        if(i->temp<=1500)s->reduced=true;
        else if(i->temp>=2000)s->reduced=false;
    }
    if(chg==4u || i->soc>=10000)s->full=true;
    else if(s->full && (i->uv<4280000 || i->soc<9800))s->full=false;
    if(s->last_seconds && i->seconds>=s->last_seconds && i->seconds-s->last_seconds<=15u &&
        (i->c00&1u) && chg<=3u)s->charging_s+=i->seconds-s->last_seconds;
    s->last_seconds=i->seconds;
    /* Conservative five-hour session bound; never extend due to BC changes. */
    if(s->charging_s>=18000u || (s->attached && i->seconds>=s->session_start && i->seconds-s->session_start>=18000u))s->expired=true;
    if(s->full)p.guard|=P1549_FULL;
    if(s->expired)p.guard|=P1549_TIMER;
    if(!i->temp_valid || s->hot || s->cold || i->temp<1000 || i->temp>3900)p.guard|=P1549_TEMP;
    bool base=p1549_base(i),safe_cc=s->p1591?p1591_cc_safe(i,cc_valid,cc0,cc1,owned91):p1549_cc_safe(i,cc_valid,cc0,cc1);
    if(!epoch || epoch!=s->legacy_wdt_epoch || i->bc!=0x82 || !i->host ||
       !cc_valid || !(cc1==8u && (cc0==0u || cc0==0x71u)) ||
       p1548_wdt_guard(i,cc_valid,0,8,s->terminal || s->io_fault))s->legacy_wdt_epoch=0;
    /* 315s observation: 71/08 followed a long healthy 00/08 sequence.
     * This is still contradictory CC, NOT a verified source grant. Only
     * retain an inherited WDT lease with the same observed BC epoch and
     * a prior verified pulse, exact tuple and all normal hardware guards.
     * No new configuration writes, no candidate and no restart. */
    bool retained_cc=s->integrated && s->legacy_wdt_epoch && cc0==0x71u && cc1==8u &&
        !s->expired && !s->hot && !s->cold && !p1548_wdt_guard(i,cc_valid,0,8,s->terminal || s->io_fault);
    if(!base)p.guard|=P1549_BAD_SOURCE;
    if(mode!=4u && mode!=5u)p.guard|=P1549_BAD_MODE;
    if(!safe_cc || s->wdt_block68)p.guard|=P1549_BAD_CC;
    if(s->terminal)p.guard|=P1549_HW_FAULT;
    if(s->io_fault)p.guard|=P1549_LATCH;
    if(s->owned_off)p.guard|=P1549_OWN_OFF;
    /* Exact CDP classification has its own stability witness, even when
     * CC is unresolved. It remains a preview; no active raise exists. */
    unsigned key=(unsigned)i->bc|((unsigned)i->host<<8);
    bool cdp=base && safe_cc && (i->ok&0xdcu)==0xdcu && i->bc==0x82 && i->host &&
        i->temp_valid && i->temp>=1000 && i->temp<=3900 && !s->terminal && !s->io_fault &&
        i->uv>=3000000 && i->uv<=4350000 && chg<=4u && epoch!=0;
    if(!cdp)s->stable=0;
    else if(epoch!=s->last_epoch || key!=s->last_key || !s->stable)s->stable=1;
    else if(s->stable<3u)s->stable++;
    s->last_epoch=epoch;s->last_key=key;
    p.source_stable=s->stable;p.bc_candidate_ma=s->stable>=3u?900u:0u;
    if(!base || s->io_fault)return p;
    if(!safe_cc){
        if(p1568_protect_ok(s,i,cc_valid,cc0,cc1,epoch)){
            /* A conservative DOWN action is independent of the unqualified
             * current source. Do not grant a new maintenance lease. */
            if(mode==5u && (s->hot || s->cold || s->expired)){
                p.action=P1549_CHARGE_OFF;p.reg=0xb7;p.want=i->c00&~1u;return p;
            }
            if(p142_input_ma(i->c09)>475u){
                p.action=P1549_INPUT_DOWN;p.reg=0xc0;p.want=(i->c09&128u)|0x12u;return p;
            }
            if((i->c02&63u)>9u){
                p.action=P1549_CHARGE_DOWN;p.reg=0xb9;p.want=(i->c02&192u)|9u;return p;
            }
        }
        if(retained_cc && due_wdt && !s->wdt_block68){
            p.action=P1549_WDT;p.reg=0xbd;p.want=(i->c06&~3u)|1u;
        }
        return p;
    }
    /* Optional USB observer can be absent/stale: do not make the original
     * inherited watchdog maintenance depend on its availability. Require
     * the observer for all new protective configuration transactions. */
    if(epoch==0){
        p.guard|=P1549_OBSERVER;
        unsigned wdt0=s->p1591?p1591_wdt_guard(i,cc_valid,cc0,cc1,false,false):p1548_wdt_guard(i,cc_valid,cc0,cc1,false);
        if(due_wdt && !s->wdt_block68 && !s->terminal && !wdt0){
            p.action=P1549_WDT;p.reg=0xbd;p.want=(i->c06&~3u)|1u;
        }
        return p;
    }
    if(hard_fault)return p;
    /* Only turn off an existing CHG bit. A newly observed thermal alarm
     * may inhibit an existing charge bit; terminal state never permits a
     * keepalive or an increase. No automatic enable after recovery. */
    if(mode==5u && chg<=4u && (!s->terminal || thermal_alarm) && (!i->temp_valid || s->hot || s->cold || s->expired)){
        p.action=P1549_CHARGE_OFF;p.reg=0xb7;p.want=i->c00&~1u;return p;
    }
    if(s->terminal)return p;
    /* Full is a policy witness only; do not turn a healthy full charger
     * off or restart it. Input downshift is independent of charge state. */
    if(chg>4u && !(mode==4u && chg==8u))return p;
    unsigned cap=(p.source==P142_SDP || p.source==P142_UNKNOWN || !(i->ok&128u))?475u:500u;
    if(p1551_lease_matches(s,i,cc_valid,cc0,cc1,epoch))cap=900u;
    if(p142_input_ma(i->c09)>cap){
        p.action=P1549_INPUT_DOWN;p.reg=0xc0;p.want=(i->c09&128u)|(uint8_t)(cap/25u-1u);return p;
    }
    if((i->c02&63u)>9u){
        p.action=P1549_CHARGE_DOWN;p.reg=0xb9;p.want=(i->c02&192u)|9u;return p;
    }
    if(!due_wdt || s->wdt_block68 || (chg==8u && !s->owned_off))return p;
    unsigned wdt=s->p1591?p1591_wdt_guard(i,cc_valid,cc0,cc1,false,owned91):p1548_wdt_guard(i,cc_valid,cc0,cc1,false);
    /* If WE turned off CHG, state8/buck-only is expected. Preserve WDTEN,
     * only with valid 5V, AICL, good battery, nonterminal temp and limits.
     * Never infer ownership from arbitrary state8 or rearm state11. */
    bool off_wdt=s->owned_off && epoch==s->off_epoch && mode==4u && chg==8u &&
        (i->c00&16u) && (i->ok&0xccu)==0xccu && p1548_inherited_limit(i) &&
        i->temp_valid && i->temp>=1000 && i->temp<=3900 &&
        i->uv>=3000000 && i->uv<=4350000;
    if(!wdt || off_wdt){
        p.action=P1549_WDT;p.reg=0xbd;p.want=(i->c06&~3u)|1u;
    }
    return p;
}
#endif
