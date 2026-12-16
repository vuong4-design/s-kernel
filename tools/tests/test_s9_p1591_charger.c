/* Portable strict C11 fixture for P1591 MAX77705 VSAFE0V polarity fix,
 * Sink PD19 WDT decoupling, and safe 900mA input / <=450mA charge + AICL
 * rollback using the real driver headers on a deterministic register bus. */
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../drivers/power/max77705/hakios.p1549_policy.h"
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define MUIC 0x25
#define CHARGER 0x69
#define MUIC_BC_STATUS 0x08
#define MUIC_USBC_STATUS1 0x06
#define CHG_INT_OK 0xb2
#define CHG_DTLS_01 0xb4
#define CHG_CNFG_00 0xb7
#define CHG_CNFG_06 0xbd
struct sysctl_oid {int unused;};
struct sysctl_req {void *newptr;};
static char mock_out[1024];
static int mock_sysctl(struct sysctl_req *r,const void *p,size_t n){(void)r;assert(n<=sizeof(mock_out));memcpy(mock_out,p,n);return 0;}
#define SYSCTL_OUT(req,p,n) mock_sysctl(req,p,n)
#define SYSCTL_PROC(parent,id,name,type,a,b,fn,fmt,desc) static int (*const name##_mock)(struct sysctl_oid *,void *,int,struct sysctl_req *) __unused=fn
static void say(const char *fmt,...) __attribute__((format(printf,1,2)));
static void say(const char *fmt,...){va_list ap;va_start(ap,fmt);vprintf(fmt,ap);va_end(ap);}
struct hakios_battery_state {bool present;int temperature_hundredths,voltage_uv,percent_hundredths,current_ua;};
static struct hakios_battery_state battery={true,3450,4120000,8200,350000};
static uint8_t hw[256],cc[4],bc=0x82,st1=0x2f,sysmsg=5;
static uint64_t clock_ns,p1549_link_word,p1549_link_at,p1552_cc_word,p1552_cc_at,p1553_irq_word,p1553_irq_at,p1553_irq_events,usb_id=3;
static unsigned p1552_watch_cc,p1556_probe_allowed,p1553_irq_identity=1,p1553_irq_block,wdt_writes,raise_writes,down_writes,chg_down_writes,off_writes;
static int last_adc=1,hottest_mc=58000;
static uint64_t hakios_p1551_usb_identity(void){return usb_id;}
static uint64_t p1570_hard_generation(void){return 0;}
static unsigned hakios_p1568_requested(void){return 1;}
static unsigned hakios_p1567_requested(void){return 1;}
static unsigned hakios_p1550_requested(void){return 1;}
static unsigned hakios_p1551_requested(void){return 1;}
static unsigned hakios_p1552_requested(void){return 1;}
static unsigned hakios_p127142_usb_host(void){return (unsigned)(usb_id&1u);}
static unsigned hakios_display_requested_on(void){return 1;}
static int hakios_thermal_max_mc(void){return hottest_mc;}
static unsigned hakios_p152_ready(void){return 1;}
static unsigned hakios_p152_state(void){return 0;}
static uint64_t mach_absolute_time(void){return clock_ns;}
static void absolutetime_to_nanoseconds(uint64_t x,uint64_t *out){*out=x;}
static void nanoseconds_to_absolutetime(uint64_t x,uint64_t *out){*out=x;}
static unsigned read8(uint8_t addr,uint8_t reg,uint8_t *out){
    if(addr==MUIC){if(reg==MUIC_BC_STATUS)*out=bc;else if(reg==MUIC_USBC_STATUS1)*out=st1;else return 1;return 0;}
    assert(addr==CHARGER);*out=hw[reg];return 0;
}
static unsigned locked_read(uint8_t addr,uint8_t reg,uint8_t *out,uint32_t n){
    assert(addr==MUIC);
    if(reg==0x00 && n==2){out[0]=0x13;out[1]=0x32;return 0;}
    if(reg==0x0e && n==4){out[0]=0x04;out[1]=0x20;out[2]=0x1c;out[3]=0xff;return 0;}
    if(reg==0x06 && n==3){out[0]=st1;out[1]=sysmsg;out[2]=bc;return 0;}
    if(reg==0x0a && (n==2 || n==4)){memcpy(out,cc,n);return 0;}
    return 1;
}
static unsigned charger_write(uint8_t reg,uint8_t want){
    if(reg==0xbd){assert((want&~3u)==0x0c && (want&3u)==1u);wdt_writes++;hw[reg]=want&~3u;}
    else if(reg==0xc0){
        if(p142_input_ma(want)==900u){assert(want==0x23u);raise_writes++;}
        else{assert(p142_input_ma(want)<=500u);down_writes++;}
        hw[reg]=want;
    }else if(reg==0xb9){assert((want&63u)<=9u);chg_down_writes++;hw[reg]=want;}
    else if(reg==0xb7){assert(want==0x14u);off_writes++;hw[reg]=want;hw[0xb4]=0x38;}
    else assert(0);
    return 0;
}
#include "../../drivers/power/max77705/hakios.p1549_manager.h"
#include "../../drivers/power/max77705/hakios.p1552_source.h"
#include "../../drivers/power/max77705/hakios.p1551_input.h"

static void publish_usb_observers(uint64_t bc_epoch,uint64_t cc_gen,uint64_t irq_gen){
    p1549_link_at=clock_ns;
    p1549_link_word=(bc_epoch<<9)|256u|bc;
    p1552_cc_at=clock_ns;
    p1552_cc_word=(cc_gen<<33)|(1ull<<32)|bc|((uint64_t)cc[0]<<8)|((uint64_t)cc[1]<<16)|((uint64_t)(cc[3]&0x90u)<<24);
    p1553_irq_at=clock_ns;
    p1553_irq_word=(irq_gen<<25)|(1ull<<24);
}
static void reset_bus(uint8_t c09,uint8_t c02,uint8_t c0,uint8_t c1,uint8_t pd0){
    memset(hw,0,sizeof(hw));
    hw[0xb2]=0xdf;hw[0xb3]=0xe0;hw[0xb4]=0x32;hw[0xb7]=0x15;
    hw[0xb9]=c02;hw[0xbb]=0x13;hw[0xbd]=0x0c;hw[0xc0]=c09;hw[0xc3]=0x60;
    cc[0]=c0;cc[1]=c1;cc[2]=pd0;cc[3]=0x07;bc=0x82;st1=0x2f;sysmsg=5;usb_id=3;
    battery=(struct hakios_battery_state){true,3450,4120000,8200,350000};
    hottest_mc=58000;p1553_irq_identity=1;p1553_irq_block=0;*p1591_irq_block_slot()=0;
    p1549_enabled=1;
    p1549_st=(struct p1549_state){.integrated=true,.protect68=true,.p1591=true};
    p1552_input_profile=p1553_input_profile=p1556_input_profile=p1558_input_profile=p1559_input_profile=p1562_input_profile=p1591_input_profile=true;
    p1553_lifecycle=(struct p1553_lifecycle){0};
    p1549_last_kick=0;p1549_writes=p1549_verified=p1549_errors=p1549_kicks=p1549_downs=p1549_offs=0;
    p1551_used=p1551_active=p1551_raised=p1551_rollback_attempted=p1551_rollback_verified=p1551_fault=false;
    p1551_guard=p1551_stable=p1551_ma=0;
    p1551_candidate_epoch=p1551_candidate_usb=p1551_lease_usb=p1551_deadline_at=p1551_last_monitor=p1551_battery_at=0;
    p1552_candidate_cc_epoch=p1552_lease_cc_epoch=p1553_candidate_irq_epoch=p1553_lease_irq_epoch=0;
    p1592_chg_hyst_st=(struct p1592_chg_hyst){0};
    wdt_writes=raise_writes=down_writes=chg_down_writes=off_writes=0;
}
static void step_s(unsigned s,uint64_t bc_ep,uint64_t cc_gen,uint64_t irq_gen){
    clock_ns=(uint64_t)s*1000000000ull;
    publish_usb_observers(bc_ep,cc_gen,irq_gen);
    p1551_battery_at=clock_ns;
    p1551_monitor(&battery,true);
    p1549_manage(&battery,true);
    p1551_monitor(&battery,true);
    p1551_try(&battery,true);
}

int main(void){
    /* 1. VSAFE0V polarity unit tests */
    assert(p1591_cc1_ok_vbus(0x08));
    assert(!p1591_cc1_ok_vbus(0x00)); /* VBUS < vSafe0V */
    assert(!p1591_cc1_ok_vbus(0x0a)); /* WATER */
    assert(!p1591_cc1_ok_vbus(0x0c)); /* AttachSrcErr */
    assert(!p1591_cc1_ok_vbus(0x18)); /* VCONNSC */
    assert(!p1591_cc1_ok_vbus(0x28)); /* VCONNOCP */
    assert(p1591_rp_ma(0x71,0x08)==3000u);
    assert(p1591_rp_ma(0xb1,0x08)==3000u);
    assert(p1591_rp_ma(0x61,0x08)==1500u);
    assert(p1591_rp_ma(0x91,0x08)==500u);
    assert(p1591_rp_ma(0x71,0x00)==0u);
    assert(p1591_rp_ma(0x71,0x0a)==0u);
    assert(p1591_rp_ma(0x00,0x08)==0u);

    /* 2. Sink PD19 WDT decoupling & IRQ reason */
    assert(!p1591_wdt_pd_block(true,0x71,0x08,0x19,0x07));
    assert(!p1591_wdt_pd_block(true,0x00,0x08,0x19,0x07));
    assert(!p1591_wdt_pd_block(true,0xb1,0x08,0x16,0x07));
    assert(p1591_wdt_pd_block(false,0x71,0x08,0x00,0x07));  /* read fail */
    assert(p1591_wdt_pd_block(true,0x72,0x08,0x19,0x07));   /* cc_SOURCE */
    assert(p1591_wdt_pd_block(true,0x71,0x08,0x19,0x87));   /* DFP */
    assert(p1591_wdt_pd_block(true,0x71,0x0a,0x19,0x07));   /* WATER */
    assert(p1591_irq_reason(true,false,0x84,0x51,0x00,5,0x00,0x00,0x08,0x07)==0u); /* initial DRY */
    assert(p1591_irq_reason(true,true,0x04,0x00,0x80,5,0x19,0x71,0x08,0x07)==0u);  /* Sink PD19 */
    assert(p1591_irq_reason(true,true,0x04,0x10,0x00,5,0x00,0x71,0x0a,0x07)!=0u);  /* WATER blocks */
    assert(p1591_irq_reason(true,true,0x40,0x00,0x00,5,0x00,0x71,0x08,0x07)!=0u);  /* later POR blocks */

    /* 3. Normal boot (BC82, CC00/08, 500/450mA) -> acquires 900mA input lease, keeps 450mA charge,
     *    survives benign CC00/08 -> 71/08 + PD19 with continued WDT kicks, then rolls back on AICL sag. */
    reset_bus(0x13,0x49,0x00,0x08,0x00);
    step_s(10,1,1,1);assert(wdt_writes==1 && !p1551_active && p1551_stable==1);
    step_s(15,1,1,1);assert(!p1551_active && p1551_stable==2);
    step_s(20,1,1,1);assert(p1551_active && p1551_raised && raise_writes==1 && hw[0xc0]==0x23 && hw[0xb9]==0x49);
    /* Benign transition to Sink 71/08 + PD19 on same BC epoch */
    cc[0]=0x71;cc[1]=0x08;cc[2]=0x19;
    clock_ns=20250000000ull;publish_usb_observers(1,2,2);p1551_monitor(&battery,true);
    assert(p1551_active && hw[0xc0]==0x23);
    /* WDT keeps kicking every 20s even under Sink PD19 + 900mA input */
    clock_ns=30000000000ull;p1551_last_monitor=clock_ns-250000000ull;
    step_s(30,1,2,2);
    assert(wdt_writes==2 && p1551_active && hw[0xc0]==0x23 && hw[0xb9]==0x49);
    /* AICL sag (INT_OK bit 7 cleared: 0xdf -> 0x5f) immediately rolls CNFG_09 back to 475mA (0x12) */
    hw[0xb2]=0x5f;
    clock_ns=30250000000ull;publish_usb_observers(1,2,2);p1551_monitor(&battery,true);
    assert(!p1551_active && p1551_rollback_verified && !p1551_fault && hw[0xc0]==0x12 && hw[0xb9]==0x49);

    /* 4. P1567 inherited 900/900mA + CC71/08 + PD19 -> safely caps charge to 450mA, kicks WDT (no state11),
     *    then acquires owned 900/450mA lease. */
    reset_bus(0x23,0x52,0x71,0x08,0x19);
    step_s(15,1,1,1);assert(hw[0xc0]==0x13 && down_writes==1);       /* unowned 900 -> 500 */
    step_s(20,1,1,1);assert(hw[0xb9]==0x49 && chg_down_writes==1);   /* 900 charge -> 450 */
    step_s(25,1,1,1);assert(wdt_writes==1 && p1551_stable==1);       /* WDT kicked under PD19! */
    step_s(30,1,1,1);assert(p1551_stable==2);
    step_s(35,1,1,1);assert(p1551_active && hw[0xc0]==0x23 && hw[0xb9]==0x49);
    /* P1592: 69C stays active; SoC thermal >= 70C immediately rolls 900mA back to 475mA */
    hottest_mc=69000;
    clock_ns=35250000000ull;publish_usb_observers(1,1,1);p1551_monitor(&battery,true);
    assert(p1551_active && hw[0xc0]==0x23);
    hottest_mc=70000;
    clock_ns=35500000000ull;publish_usb_observers(1,1,1);p1551_monitor(&battery,true);
    assert(!p1551_active && p1551_rollback_verified && p1551_guard==64u && hw[0xc0]==0x12);
    /* P1592 thermal hysteresis re-arm: cool <=64C for 15s -> releases used & re-enters 900mA */
    hottest_mc=63000;
    step_s(40,1,1,1);assert(p1551_used && p1592_chg_hyst_st.rearms==0u);
    step_s(50,1,1,1);assert(p1551_used && p1592_chg_hyst_st.rearms==0u);
    step_s(56,1,1,1);assert(!p1551_used && p1592_chg_hyst_st.rearms==1u && p1551_stable==1u);
    step_s(61,1,1,1);assert(p1551_stable==2u);
    step_s(66,1,1,1);assert(p1551_active && hw[0xc0]==0x23 && hw[0xb9]==0x49);

    /* 5. Sysctl output sanity */
    struct sysctl_oid oid={0};struct sysctl_req req={0};
    assert(p1591_charger_stats(&oid,NULL,0,&req)==0);
    assert(strstr(mock_out,"vsafe0v_fix=1") && strstr(mock_out,"sink_pd19_wdt=1") && strstr(mock_out,"rearms=1"));
    puts("PASS P1591 VSAFE0V polarity fix, Sink PD19 WDT decoupling, owned 900/450mA lease and AICL/thermal rollback");
    return 0;
}
