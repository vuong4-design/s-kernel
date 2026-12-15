#ifndef HAKIOS_P1552_SOURCE_H
#define HAKIOS_P1552_SOURCE_H
/* Pinned Samsung 6a9461f9 register map. Status/identity only; never read
 * IRQ latch registers 0x02..05, issue opcodes, reset or change roles.
 * USB worker owns its existing switch, battery worker owns charger writes.
 * A generation is an observed change witness, not cable identity. */
#include "hakios.p1553_lifecycle.h"
static bool p1552_input_profile,p1553_input_profile,p1591_input_profile;
static struct p1553_lifecycle p1553_lifecycle;
static uint64_t p1553_lifecycle_word;
static uint64_t p1553_irq_generation(void){
    uint64_t w=__atomic_load_n(&p1553_irq_word,__ATOMIC_ACQUIRE),at=__atomic_load_n(&p1553_irq_at,__ATOMIC_ACQUIRE),now=mach_absolute_time(),ns=0;
    if(!__atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE) || __atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE) ||
       !(w&(1ull<<24)) || !at || now<at || w!=__atomic_load_n(&p1553_irq_word,__ATOMIC_ACQUIRE))return 0;
    absolutetime_to_nanoseconds(now-at,&ns);
    return ns<=750000000ull?w>>25:0;
}
static uint64_t p1591_irq_generation(void){
    uint64_t w=__atomic_load_n(&p1553_irq_word,__ATOMIC_ACQUIRE),at=__atomic_load_n(&p1553_irq_at,__ATOMIC_ACQUIRE),now=mach_absolute_time(),ns=0;
    if(!__atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE) || __atomic_load_n(p1591_irq_block_slot(),__ATOMIC_ACQUIRE) ||
       !(w&(1ull<<24)) || !at || now<at || w!=__atomic_load_n(&p1553_irq_word,__ATOMIC_ACQUIRE))return 0;
    absolutetime_to_nanoseconds(now-at,&ns);
    return ns<=750000000ull?w>>25:0;
}
static uint64_t p1552_source_word,p1552_version_word,p1552_source_aux;
static unsigned p1552_identity_attempts,p1552_source_logs;
static uint64_t p1552_cc_generation(const struct p1549_snapshot *x){
    uint64_t word=__atomic_load_n(&p1552_cc_word,__ATOMIC_ACQUIRE),
        at=__atomic_load_n(&p1552_cc_at,__ATOMIC_ACQUIRE),now=mach_absolute_time(),ns=0;
    uint64_t expected=(1ull<<32)|x->i.bc|((uint64_t)x->cc0<<8)|((uint64_t)x->cc1<<16);
    if(!at || now<at || word!=__atomic_load_n(&p1552_cc_word,__ATOMIC_ACQUIRE) ||
       (word&((1ull<<33)-1u))!=expected)return 0;
    absolutetime_to_nanoseconds(now-at,&ns);
    return ns<=750000000ull?word>>33:0;
}
static bool p1552_source_sample(const struct p1549_snapshot *x,uint8_t c12,bool c12_ok){
    /* Separate documented adjacent spans; skip reserved 0x09. */
    uint8_t a[3]={0},c[4]={0};
    bool ok=locked_read(MUIC,0x06,a,sizeof(a))==0 &&
        locked_read(MUIC,0x0a,c,sizeof(c))==0;
    bool same=ok && x->i.valid && x->cc_valid && a[0]==x->i.st1 &&
        a[2]==x->i.bc && c[0]==x->cc0 && c[1]==x->cc1;
    unsigned path=same && !(c[3]&0x90u)?(p1591_input_profile?p1591_source_path(&x->i,true,c[0],c[1]):p1552_source_path(&x->i,true,c[0],c[1])):0;
    uint64_t v=(uint64_t)a[0]|((uint64_t)a[1]<<8)|((uint64_t)a[2]<<16)|
        ((uint64_t)c[0]<<24)|((uint64_t)c[1]<<32)|((uint64_t)c[2]<<40)|
        ((uint64_t)c[3]<<48)|((uint64_t)same<<56)|((uint64_t)path<<57)|((uint64_t)ok<<59);
    uint64_t aux=(uint64_t)c12|((uint64_t)x->i.ok<<8)|((uint64_t)x->i.dtls00<<16)|
        ((uint64_t)c12_ok<<24)|((uint64_t)p1552_wired_ok(&x->i,c12_ok,c12)<<25);
    __atomic_store_n(&p1552_source_aux,aux,__ATOMIC_RELEASE);
    uint64_t prev=__atomic_exchange_n(&p1552_source_word,v,__ATOMIC_ACQ_REL);
    if(v!=prev && p1552_source_logs<16u){
        p1552_source_logs++;
        say("p1552-source: st1=%02x sysmsg=%02x bc=%02x cc=%02x/%02x pd=%02x/%02x c12=%02x valid=%u match=%u path=%u scope=raw_status_not_permission\n",
            a[0],a[1],a[2],c[0],c[1],c[2],c[3],c12,ok,same,path);
    }
    if(p1552_identity_attempts<3u && !(__atomic_load_n(&p1552_version_word,__ATOMIC_ACQUIRE)>>48)){
        uint8_t id[2]={0},m[4]={0};
        p1552_identity_attempts++;
        bool good=locked_read(MUIC,0x00,id,sizeof(id))==0 && locked_read(MUIC,0x0e,m,sizeof(m))==0;
        if(good){
            uint64_t w=(uint64_t)id[0]|((uint64_t)id[1]<<8)|((uint64_t)m[0]<<16)|
                ((uint64_t)m[1]<<24)|((uint64_t)m[2]<<32)|((uint64_t)m[3]<<40)|(1ull<<48);
            __atomic_store_n(&p1552_version_word,w,__ATOMIC_RELEASE);
            say("p1552-source: hw=%02x fw=%02x masks=%02x/%02x/%02x/%02x scope=read_only_identity\n",
                id[0],id[1],m[0],m[1],m[2],m[3]);
        }
    }
    /* P1553: track raw message transitions separately from the BC
     * maintenance epoch. Never consume IRQs or interpret a sticky POR
     * as a fresh event. No reset or current grant based on raw status. */
    bool lifecycle_ok=true;
    if(p1553_input_profile){
        bool old_blocked=p1553_lifecycle.blocked;
        lifecycle_ok=p1553_lifecycle_note(&p1553_lifecycle,same,a[1],c[2]);
        uint64_t pub=(uint64_t)p1553_lifecycle.sysmsg|((uint64_t)p1553_lifecycle.pdmsg<<8)|
            ((uint64_t)p1553_lifecycle.seen<<16)|((uint64_t)p1553_lifecycle.blocked<<17)|
            ((uint64_t)(p1553_lifecycle.changes&65535u)<<18)|
            ((uint64_t)(p1553_lifecycle.hardreset_edges&255u)<<34)|
            ((uint64_t)(p1553_lifecycle.por_edges&255u)<<42)|
            ((uint64_t)(p1553_lifecycle.invalid&255u)<<50);
        __atomic_store_n(&p1553_lifecycle_word,pub,__ATOMIC_RELEASE);
        if(!old_blocked && p1553_lifecycle.blocked)say("p1553-lifecycle: blocked sysmsg=%02x pdmsg=%02x changes=%u scope=raw_status_not_irq\n",a[1],c[2],p1553_lifecycle.changes);
    }
    bool p1591_ok=p1591_lifecycle_ok(same,a[1],c[2],c[0],c[1],c[3],p1553_lifecycle.por_edges,p1553_lifecycle.invalid);
    /* No DFP or explicit PD contract on this 5V non-PD input path. */
    return same && !(c[3]&0x90u) && (p1591_input_profile?p1591_ok:lifecycle_ok);
}
static int p1552_source_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v=__atomic_load_n(&p1552_source_word,__ATOMIC_ACQUIRE),w=__atomic_load_n(&p1552_version_word,__ATOMIC_ACQUIRE);
    uint64_t aux=__atomic_load_n(&p1552_source_aux,__ATOMIC_ACQUIRE);
    char out[448];snprintf(out,sizeof(out),"version=1 enabled=%u valid=%u match=%u path=%u st1=%02x sysmsg=%02x bc=%02x cc0=%02x cc1=%02x pd0=%02x pd1=%02x id_valid=%u hw=%02x fw=%02x uic_mask=%02x cc_mask=%02x pd_mask=%02x vdm_mask=%02x watching=%u cnfg12=%02x cnfg12_valid=%u wired_ok=%u int_ok=%02x dtls00=%02x scope=raw_status_not_permission",
        hakios_p1552_requested() && __atomic_load_n(&p1549_enabled,__ATOMIC_ACQUIRE),
        (unsigned)((v>>59)&1),(unsigned)((v>>56)&1),(unsigned)((v>>57)&3),
        (unsigned)(v&255),(unsigned)((v>>8)&255),(unsigned)((v>>16)&255),(unsigned)((v>>24)&255),
        (unsigned)((v>>32)&255),(unsigned)((v>>40)&255),(unsigned)((v>>48)&255),
        (unsigned)((w>>48)&1),(unsigned)(w&255),(unsigned)((w>>8)&255),(unsigned)((w>>16)&255),
        (unsigned)((w>>24)&255),(unsigned)((w>>32)&255),(unsigned)((w>>40)&255),
        __atomic_load_n(&p1552_watch_cc,__ATOMIC_ACQUIRE),(unsigned)(aux&255),(unsigned)((aux>>24)&1),
        (unsigned)((aux>>25)&1),(unsigned)((aux>>8)&255),(unsigned)((aux>>16)&255));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1552_source_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1552_source_stats,"A","Raw non-destructive CCIC status and version evidence");
static int p1553_lifecycle_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    uint64_t v=__atomic_load_n(&p1553_lifecycle_word,__ATOMIC_ACQUIRE);
    uint64_t irq=__atomic_load_n(&p1553_irq_word,__ATOMIC_ACQUIRE),events=__atomic_load_n(&p1553_irq_events,__ATOMIC_ACQUIRE);
    char out[448];snprintf(out,sizeof(out),"version=1 seen=%u blocked=%u sysmsg=%02x pdmsg=%02x changes=%u hardreset_edges=%u por_edges=%u invalid=%u irq_identity=%u irq_block=%u irq_gen=%llu irq_valid=%u irq_uic_or=%02x irq_cc_or=%02x irq_pd_or=%02x irq_por=%u irq_hardreset=%u initial_por=%u scope=raw_status_and_owned_latch",
        (unsigned)((v>>16)&1),(unsigned)((v>>17)&1),(unsigned)(v&255),(unsigned)((v>>8)&255),
        (unsigned)((v>>18)&65535),(unsigned)((v>>34)&255),(unsigned)((v>>42)&255),(unsigned)((v>>50)&255),
        __atomic_load_n(&p1553_irq_identity,__ATOMIC_ACQUIRE),__atomic_load_n(&p1553_irq_block,__ATOMIC_ACQUIRE),
        (unsigned long long)(irq>>25),(unsigned)((irq>>24)&1),(unsigned)(irq&255),(unsigned)((irq>>8)&255),(unsigned)((irq>>16)&255),
        (unsigned)(events&65535u),(unsigned)((events>>16)&65535u),(unsigned)((events>>32)&1u));
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1553_lifecycle_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1553_lifecycle_stats,"A","Observed CCIC message transitions, no reset");
#endif
