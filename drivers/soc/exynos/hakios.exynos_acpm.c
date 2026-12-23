/*
 * The Exynos 9810's always-on power processor (APM), asked through its ACPM firmware: the S2MPS18 PMIC's registers
 * (over SPEEDY, which the APM owns) and the clocks' DVFS rates. For the Galaxy S9's drivers (the GPU's supply:
 * drivers/gpu/mali/hakios.mali.c; the touch screen's: hakios.s6sy761.c; ABOX's rate); sys/hakios.exynos_acpm.h says how to
 * call it.
 *
 * The boot loader has started the APM with its firmware; nothing is to be done first (Linux's driver maps the two
 * regions, reads the firmware's table and masks the interrupts it polls, nothing more). The AP and the APM share:
 *   the mailbox   0x14100000: INTGR0 0x08 rings the APM (bit 16 + channel), INTCR1 0x20 clears and INTSR1 0x28 shows
 *                 its answer pending for us (bit = channel); INTMR1 0x24 masks that interrupt
 *   the SRAM      0x02039000, 0x30000 bytes, of which the first three pages (below +0x3000) fault when touched: only
 *                 what lies above is mapped, and an offset below it in a table is refused. At +0x7F00 the firmware's
 *                 "initdata" -- +0x08 where the channel table is, +0x0C how many, +0x18 how many are the AP's, +0x60
 *                 two strings, its version and build time -- and every place in it an offset from the SRAM's start.
 *                 Every access 32 bits wide (the S9+ port: anything narrower is a bus error)
 *   a channel     0x48 bytes: +0x00 its id (the low byte; the rest is not ours), +0x08 its owner, +0x0C its type,
 *                 +0x10/+0x14/+0x18 where the index the APM reads at, the index we write at and the queue of our
 *                 requests are (the firmware's "rx": what it receives); +0x28/+0x2C/+0x30 the same for its answers (it
 *                 writes at +0x2C's, we read at +0x28's); +0x34 the queue's length, +0x38 its elements' size (16 or
 *                 more: four words are used), +0x44 whether the AP polls it. The two queues the wrong way round is
 *                 the one mistake the S9+ port warns of: the requests land in the answers' queue, it fills after four,
 *                 and the APM answers nothing more until the next restart
 * A request on a QUEUE (a length of 2 or more): any answer still in our queue first taken out of the way (all of them:
 * one request at a time, under the lock, so none of them is awaited -- left there, they fill the queue, and a full
 * answer queue stops the APM for the rest of the boot); four words written into the request queue at our index, the
 * index moved on, the doorbell rung; bits 21-16 of the first word a number of ours (1 to 63) that its answer carries
 * back, found between the APM's answer index and ours, copied out, and the queue emptied. 600 ms for an answer, three
 * sends (the PMIC is on a slow bus behind the APM; the S9+ port's tool waits 500 ms and has never needed more).
 * A request on a single-slot BUFFER (a length of 0 or 1, the firmware's type 2): the four words written at the request
 * queue's base, the doorbell rung, INTSR1's bit waited for (1 s), the answer read at the answer queue's base and the bit
 * cleared.
 *   the PMIC (channel 2)   word 0 = type << 8 | register (type: the S2MPS18's block, 0 top, 1 PMIC, 2 RTC -- what its
 *                          driver calls the i2c address), word 1 = function (0 read, 1 write, 2 update) | value << 8 |
 *                          mask << 16; the answer's word 1: the value [15:8], the status [31:24] (0 good, else SPEEDY
 *                          failed)
 *   DVFS (channel 0)       word 0 = the domain's index, word 1 = kHz, word 2 = 0 set, 1 get; a get's answer in word 1.
 *                          Channel 0 because that is where Samsung's kernel sends them: its acpm_dvfs client takes its
 *                          channel from the clock node's "acpm-ipc-channel", which the S9's device tree does not have,
 *                          and keeps 0. (The S9+ port's tool asks on 5, the acpm_dvfs node's -- the channel the APM
 *                          announces MIF changes on -- and finds its requests refused.) Not used for the GPU any more.
 * Sources: the phone's device tree (acpm_ipc, the mailbox, the SRAM, s2mps18mfd's acpm-ipc-channel 2) and Linux's
 * drivers/soc/samsung/acpm (acpm_ipc.c, acpm_mfd.c) and cal-if (acpm_dvfs.c, cal-if.c) of the S9's kernel; the mainline
 * Linux port to the S9+ (github.com/SheroAbi/galaxy-s9plus-mainline-linux: src/soc/s9p-acpm.c and extras/debug-tools'
 * s9p-acpm, what was measured on that phone: the faulting pages, 32-bit accesses, the queues' direction, the stale
 * answers, the timeout). All GPL: read for these facts, not one line copied.
 */
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <sys/errno.h>
#include <sys/hakios.exynos_acpm.h>
#include <sys/hakios.exynos_soc.h>
#include <sys/hakios.xnu.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <stdarg.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include "hakios.p127545_cmu.h"
#include "hakios.p1596_diag.h"

#define MBOX_PA         EXYNOS_APM_MBOX_PA
#define MBOX_INTGR0     0x08
#define MBOX_INTCR1     0x20
#define MBOX_INTMR1     0x24
#define MBOX_INTSR1     0x28
#define SRAM_PA         EXYNOS_APM_SRAM_PA
#define SRAM_SIZE       EXYNOS_ACPM_SRAM_SIZE
#define SRAM_FIRST      EXYNOS_ACPM_SRAM_FIRST          /* below: pages that fault; not mapped, never read */
#define INITDATA        EXYNOS_ACPM_INITDATA

#define ID_CHANNELS     0x08
#define ID_NCHANNELS    0x0C
#define ID_AP_MAX       0x18
#define ID_BUILD        0x6C            /* three words more before build_info than the BSP's header has (0x007f0000 0x10 0x40), then "92dbdb1" */

#define CH_SIZE         0x48
#define CH_ID           0x00
#define CH_OWNER        0x08
#define CH_TYPE         0x0C
#define CH_IN_REAR      0x10    /* our requests: where the APM reads */
#define CH_IN_FRONT     0x14    /* ... where we write */
#define CH_IN_BASE      0x18
#define CH_OUT_REAR     0x28    /* its answers: where we read */
#define CH_OUT_FRONT    0x2C    /* ... where it writes */
#define CH_OUT_BASE     0x30
#define CH_QLEN         0x34
#define CH_ELEM         0x38
#define CH_AP_POLL      0x44

#define SEQ_SHIFT       16
#define SEQ_MASK        (0x3Fu << SEQ_SHIFT)
#define ROOM_US         20000   /* for a place in the request queue */
#define ANSWER_US       600000  /* for an answer, each send */
#define SENDS           3
#define BUFFER_US       1000000 /* for a buffer channel's answer */
#define POLL_US         50
#define CHANNELS_MOST   16

static vm_offset_t mbox, sram;          /* sram: SRAM_PA + SRAM_FIRST */
static struct channel {
	bool usable, buffer;
	uint32_t in_rear, in_front, in_base, out_rear, out_front, out_base, len, elem;
	uint32_t seq,owner,type;
} channels[CHANNELS_MOST];
/*
 * One lock for everything here: a request, and the first call's setup, which the touch screen's, ABOX's and Mali's threads
 * may make at the same moment (each calls hakios_acpm_init() from its own thread): the second waits for the first's
 * answer instead of taking an unfinished one (acpm_tried set, acpm_ready not yet) for "no ACPM".
 */
static LCK_GRP_DECLARE(acpm_lock_group, "hakios-acpm");
static LCK_MTX_DECLARE(acpm_lock, &acpm_lock_group);

/* One atomic reader/exclusive state. Closing never waits for a display
 * lock or in-flight MMIO, and an IRQ/scanout reader never takes acpm_lock.
 * A demand is recorded in the same CAS as the denied entry. */
#define P545_DISP_CLOSED (1u<<31)
#define P545_DISP_DEMAND (1u<<30)
#define P545_DISP_READERS (P545_DISP_DEMAND-1u)
static unsigned p545_disp_gate;
static thread_call_t p545_disp_demand_call,p545_disp_expiry_call;
bool hakios_p545_disp_enter(bool demand);
void hakios_p545_disp_leave(void);
bool hakios_p545_disp_enter(bool demand){
    unsigned v=__atomic_load_n(&p545_disp_gate,__ATOMIC_ACQUIRE);
    for(;;){
        if(v&P545_DISP_CLOSED){
            if(!demand || (v&P545_DISP_DEMAND))return false;
            unsigned want=v|P545_DISP_DEMAND;
            if(__atomic_compare_exchange_n(&p545_disp_gate,&v,want,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
                if(p545_disp_demand_call)thread_call_enter(p545_disp_demand_call);
                return false;
            }
        }else{
            if((v&P545_DISP_READERS)==P545_DISP_READERS)return false;
            unsigned want=v+1;
            if(__atomic_compare_exchange_n(&p545_disp_gate,&v,want,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return true;
        }
    }
}
void hakios_p545_disp_leave(void){
    __atomic_fetch_sub(&p545_disp_gate,1,__ATOMIC_RELEASE);
}
static bool p545_disp_close(void){
    unsigned expected=0;
    return __atomic_compare_exchange_n(&p545_disp_gate,&expected,P545_DISP_CLOSED,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
static bool p545_disp_closed(void){return (__atomic_load_n(&p545_disp_gate,__ATOMIC_ACQUIRE)&P545_DISP_CLOSED)!=0;}
static bool p545_disp_demand(void){return (__atomic_load_n(&p545_disp_gate,__ATOMIC_ACQUIRE)&P545_DISP_DEMAND)!=0;}
static void p545_disp_open(void){__atomic_store_n(&p545_disp_gate,0,__ATOMIC_RELEASE);}
static bool acpm_ready, acpm_tried;
/* A timed-out DVFS queue send can be executed later; do not admit a
 * new experimental clock owner in that boot. Protected by acpm_lock. */
static bool p545_dvfs_uncertain;
static uint32_t p149_dvfs_timeouts,p149_dvfs_first[4];
static uint64_t p149_dvfs_first_at;
/* Rev15 channel0 queue lifecycle. Under existing acpm_lock only. */
static uint64_t p150_answers,p150_mismatch,p150_arrivals,p150_retry_ok,p150_retry_fail,p150_full,p150_stale_drained;
static uint32_t p1537_arrival_seq,p1537_arrival_rear,p1537_arrival_front,p1537_arrival_next,p1537_arrival_found,p1537_arrival_head;
/* P1540: classify observational empty-snapshot races only after the
 * exact slot is consumed by the SAME request. No change to queue writes,
 * retry, timeout or DVFS authority. All state under acpm_lock. */
static uint64_t p1540_arrival_matched,p1540_arrival_unclassified;
static uint32_t p1540_arrival_seq,p1540_arrival_slot;
static bool p1540_arrival_pending;
static void p1540_arrival_abandon(void){
    if(p1540_arrival_pending){p1540_arrival_pending=false;p1540_arrival_unclassified++;}
}
static uint32_t p150_first_queue[5],p150_first_attempt,p150_first_screen,p150_first_consumed;
static uint32_t p150_first_outcome,p150_first_reply[4];
static uint64_t p150_first_elapsed;
extern int hakios_display_requested_on(void);
static void p149_dvfs_timeout(const uint32_t cmd[4]){
    if(!p149_dvfs_timeouts++){memcpy(p149_dvfs_first,cmd,sizeof(p149_dvfs_first));p149_dvfs_first_at=mach_absolute_time();}
}

/* a moment `us` microseconds from now, by the clock: a loop bounded by it ends on time, however long delay() takes */
static uint64_t
deadline_us(uint64_t us)
{
	uint64_t interval;

	nanoseconds_to_absolutetime(us * NSEC_PER_USEC, &interval);
	return mach_absolute_time() + interval;
}

static inline uint32_t
rd(vm_offset_t base, uint32_t off)
{
	return *(volatile uint32_t *)(base + off);
}

static inline void
wr(vm_offset_t base, uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(base + off) = v;
}

/* an offset into the SRAM that may be touched: above the faulting pages, inside, 32-bit aligned */
static inline bool
sram_ok(uint32_t off, uint32_t bytes)
{
	return off >= SRAM_FIRST && off <= SRAM_SIZE && bytes <= SRAM_SIZE - off && (off & 3) == 0;
}

static inline uint32_t
srd(uint32_t off)
{
	return rd(sram, off - SRAM_FIRST);
}

static inline void
swr(uint32_t off, uint32_t v)
{
	wr(sram, off - SRAM_FIRST, v);
}

static bool
printable(uint32_t off, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		uint8_t c = (uint8_t)(srd((off + i) & ~3u) >> (8 * ((off + i) & 3)));

		if (c == 0) {
			return i > 0;
		}
		if (c < 0x20 || c > 0x7e) {
			return false;
		}
	}
	return true;
}

static void
copy_string(uint32_t off, char *out, uint32_t len)
{
	uint32_t i;

	for (i = 0; i + 1 < len; i++) {
		char c = (char)(srd((off + i) & ~3u) >> (8 * ((off + i) & 3)));

		if (c == 0) {
			break;
		}
		out[i] = c;
	}
	out[i] = 0;
}

/* every answer in a queue channel's answer queue taken out (none is awaited), and its interrupt cleared */
static void
drain(struct channel *c, uint32_t id)
{
    if(id==HAKIOS_ACPM_CH_DVFS)p1540_arrival_abandon();
	uint32_t front = srd(c->out_front);

    uint32_t rear=srd(c->out_rear);
	if (front < c->len && rear != front) {
        if(id==HAKIOS_ACPM_CH_DVFS && rear<c->len)
            p150_stale_drained+=(front+c->len-rear)%c->len;
		swr(c->out_rear, front);
	}
	wr(mbox, MBOX_INTCR1, 1u << id);
}

static bool
acpm_setup(int (*say)(const char *, ...))
{
	uint32_t table, count, ap_max;
	char version[26], built[26];

	mbox = ml_io_map(MBOX_PA, 0x1000);
	sram = ml_io_map(SRAM_PA + SRAM_FIRST, SRAM_SIZE - SRAM_FIRST);
	if (mbox == 0 || sram == 0) {
		say("acpm: cannot map the mailbox (%#lx) or the APM's SRAM (%#lx)\n", MBOX_PA, SRAM_PA + SRAM_FIRST);
		return false;
	}
	if (!printable(INITDATA + ID_BUILD, 25)) {
		say("acpm: no firmware's table at SRAM +%#x (its version string is not text): not used\n", INITDATA);
		for (uint32_t o = 0; o < 0x80; o += 0x20) {
			say("acpm: SRAM +%#x: %08x %08x %08x %08x %08x %08x %08x %08x\n", INITDATA + o, srd(INITDATA + o),
			    srd(INITDATA + o + 4), srd(INITDATA + o + 8), srd(INITDATA + o + 12), srd(INITDATA + o + 16),
			    srd(INITDATA + o + 20), srd(INITDATA + o + 24), srd(INITDATA + o + 28));
		}
		return false;
	}
	copy_string(INITDATA + ID_BUILD, version, sizeof(version));
	copy_string(INITDATA + ID_BUILD + 25, built, sizeof(built));
	table = srd(INITDATA + ID_CHANNELS);
	count = srd(INITDATA + ID_NCHANNELS);
	ap_max = srd(INITDATA + ID_AP_MAX);
	say("acpm: firmware \"%s\" built \"%s\"; %u channels at SRAM +%#x, %u the AP's; mailbox INTMR1 %#x, INTSR1 %#x\n",
	    version, built, count, table, ap_max, rd(mbox, MBOX_INTMR1), rd(mbox, MBOX_INTSR1));
	if (ap_max > count || count > 64 || !sram_ok(table, count * CH_SIZE)) {
		say("acpm: the table is not where it may be read (above SRAM +%#x, inside): not used\n", SRAM_FIRST);
		return false;
	}
	for (uint32_t i = 0; i < ap_max; i++) {
		uint32_t at = table + i * CH_SIZE, id = srd(at + CH_ID) & 0xff;
		struct channel *c;
		struct channel n = { 0 };

		n.owner=srd(at+CH_OWNER);n.type=srd(at+CH_TYPE);
		n.in_rear = srd(at + CH_IN_REAR);
		n.in_front = srd(at + CH_IN_FRONT);
		n.in_base = srd(at + CH_IN_BASE);
		n.out_rear = srd(at + CH_OUT_REAR);
		n.out_front = srd(at + CH_OUT_FRONT);
		n.out_base = srd(at + CH_OUT_BASE);
		n.len = srd(at + CH_QLEN);
		n.elem = srd(at + CH_ELEM);
		n.buffer = n.len <= 1;
		say("acpm: channel %u: owner %u, type %u, %s of %u x %u bytes, %s; requests at +%#x, answers at +%#x\n", id,
		    srd(at + CH_OWNER), srd(at + CH_TYPE), n.buffer ? "a single-slot buffer" : "a queue", n.len, n.elem,
		    srd(at + CH_AP_POLL) ? "polled" : "by interrupt", n.in_base, n.out_base);
		if (id >= CHANNELS_MOST) {
			continue;
		}
		if (n.buffer) {
			n.usable = sram_ok(n.in_base, 16) && sram_ok(n.out_base, 16);
		} else {
			n.usable = n.len <= 64 && n.elem >= 16 && n.elem <= 256 && sram_ok(n.in_rear, 4) &&
			    sram_ok(n.in_front, 4) && sram_ok(n.out_rear, 4) && sram_ok(n.out_front, 4) &&
			    sram_ok(n.in_base, n.len * n.elem) && sram_ok(n.out_base, n.len * n.elem);
		}
		if (!n.usable) {
			say("acpm: channel %u: a place in it is outside what may be read: not used\n", id);
			continue;
		}
		c = &channels[id];
		*c = n;
		if (!c->buffer) {
			drain(c, id);   /* answers nobody read (a kernel before this one, or none): out of the way */
		}
	}
	say("acpm: the PMIC's channel %s, DVFS's %s\n", channels[HAKIOS_ACPM_CH_PMIC].usable ? "usable" : "NOT usable",
	    channels[HAKIOS_ACPM_CH_DVFS].usable ? "usable" : "NOT usable");
	return channels[HAKIOS_ACPM_CH_PMIC].usable || channels[HAKIOS_ACPM_CH_DVFS].usable;
}

bool
hakios_acpm_init(int (*say)(const char *, ...))
{
	bool ready;

	if (!HAKIOS_SOC_HAS(APM_MBOX_PA)) {
		return false;
	}
	lck_mtx_lock(&acpm_lock);
	if (!acpm_tried) {
		acpm_tried = true;
		acpm_ready = acpm_setup(say);
	}
	ready = acpm_ready;
	lck_mtx_unlock(&acpm_lock);
	return ready;
}

/* Consume exactly the inspected snapshot, not a freshly read front.
 * Firmware can publish another answer between the scan and retirement.
 * The next poll checks indices even if the interrupt was just cleared. */
static void p150_retire_answer(struct channel *c,uint32_t id,uint32_t front){
    __builtin_arm_dsb(15);
    swr(c->out_rear,front);
    __builtin_arm_dsb(15);
    wr(mbox,MBOX_INTCR1,1u<<id);
    if(id==HAKIOS_ACPM_CH_DVFS){
        uint32_t next=srd(c->out_front);
        if(next!=front){p150_arrivals++;p1537_arrival_next=next;}
    }
}
static void p150_timeout_context(struct channel *c,uint32_t attempt,uint32_t next){
    if(p149_dvfs_timeouts!=1)return;
    p150_first_queue[0]=srd(c->in_front);p150_first_queue[1]=srd(c->in_rear);
    p150_first_queue[2]=srd(c->out_front);p150_first_queue[3]=srd(c->out_rear);
    p150_first_queue[4]=rd(mbox,MBOX_INTSR1);
    p150_first_attempt=attempt;p150_first_screen=(uint32_t)hakios_display_requested_on();
    p150_first_consumed=p150_first_queue[1]==next;
}
static void p150_outcome(bool timed_out,bool first,bool ok,uint64_t start,const uint32_t cmd[4]){
    if(!timed_out)return;
    if(ok)p150_retry_ok++;else p150_retry_fail++;
    if(first){
        p150_first_outcome=ok?1u:2u;
        p150_first_elapsed=mach_absolute_time()-start;
        if(ok)memcpy(p150_first_reply,cmd,sizeof(p150_first_reply));
    }
}
/* The answer with our number, if it has come: copied out, and only
 * inspected entries retired. */
static bool
take_answer(struct channel *c, uint32_t id, uint32_t seq, uint32_t cmd[4])
{
	uint32_t rear = srd(c->out_rear), front = srd(c->out_front);
	bool found = false;

	if (rear >= c->len || front >= c->len || (rear == front && !(rd(mbox, MBOX_INTSR1) & (1u << id)))) {
		return false;
	}
    __builtin_arm_dsb(15); /* published front before reading response words */
	for (uint32_t i = rear; i != front; i = (i + 1) % c->len) {
		uint32_t slot = c->out_base + i * c->elem;

        uint32_t seen=(srd(slot)&SEQ_MASK)>>SEQ_SHIFT;
		if (seen==seq) {
			for (uint32_t w = 0; w < 4; w++) {
				cmd[w] = srd(slot + 4 * w);
			}
			found = true;
            if(id==HAKIOS_ACPM_CH_DVFS)p150_answers++;
		}else if(id==HAKIOS_ACPM_CH_DVFS)p150_mismatch++;
	}
    uint64_t arrivals=p150_arrivals;
    p150_retire_answer(c,id,front);
    if(id==HAKIOS_ACPM_CH_DVFS && p1540_arrival_pending && rear!=front){
        if(found && seq==p1540_arrival_seq && rear==p1540_arrival_slot &&
           front==(rear+1u)%c->len){
            p1540_arrival_pending=false;p1540_arrival_matched++;
        }else p1540_arrival_abandon();
    }
    if(id==HAKIOS_ACPM_CH_DVFS && arrivals!=p150_arrivals){
        p1537_arrival_seq=seq;p1537_arrival_rear=rear;p1537_arrival_front=front;
        p1537_arrival_found=found;p1537_arrival_head=UINT32_MAX;
        if(p1537_arrival_next<c->len){__builtin_arm_dsb(15);p1537_arrival_head=(srd(c->out_base+front*c->elem)&SEQ_MASK)>>SEQ_SHIFT;}
        p1540_arrival_abandon();
        if(!found && rear==front && p1537_arrival_next==(front+1u)%c->len &&
           p1537_arrival_head==seq && seq>=1u && seq<=63u){
            p1540_arrival_pending=true;p1540_arrival_seq=seq;p1540_arrival_slot=front;
        }else p1540_arrival_unclassified++;
    }
	return found;
}

static int
request_queue(struct channel *c, uint32_t id, uint32_t cmd[4])
{
	uint32_t sent[4], front, next;
	uint64_t deadline;
    uint64_t started=mach_absolute_time();
    bool timed_out=false,first=false;

	for (uint32_t w = 0; w < 4; w++) {
		sent[w] = cmd[w];
	}
	for (int send = 0; send < SENDS; send++) {
		drain(c, id);                   /* never into a queue with stale answers in it */
		front = srd(c->in_front);
		if (front >= c->len) {
            p150_outcome(timed_out,first,false,started,cmd);
			return EIO;
		}
		next = (front + 1) % c->len;
		for (deadline = deadline_us(ROOM_US); srd(c->in_rear) == next && mach_absolute_time() < deadline;) {
			delay(POLL_US);         /* the queue is full: the APM has not read our last requests yet */
		}
		if (srd(c->in_rear) == next) {
            if(id==HAKIOS_ACPM_CH_DVFS)p150_full++;
			continue;
		}
		c->seq = c->seq % 63 + 1;
		sent[0] = (sent[0] & ~SEQ_MASK) | c->seq << SEQ_SHIFT;
		for (uint32_t w = 0; w < 4; w++) {
			swr(c->in_base + front * c->elem + 4 * w, sent[w]);
		}
		__builtin_arm_dsb(0xf);         /* DSB SY: the words before the index, the index before the doorbell */
		swr(c->in_front, next);
		__builtin_arm_dsb(0xf);
		wr(mbox, MBOX_INTGR0, 1u << (16 + id));
		for (deadline = deadline_us(ANSWER_US); mach_absolute_time() < deadline;) {
			if (take_answer(c, id, c->seq, cmd)) {
                p150_outcome(timed_out,first,true,started,cmd);
				return 0;
			}
			delay(POLL_US);
		}
		if (take_answer(c, id, c->seq, cmd)) {
            p150_outcome(timed_out,first,true,started,cmd);
			return 0;
		}
        if(id==HAKIOS_ACPM_CH_DVFS){
            if(!p149_dvfs_timeouts)first=true;
            timed_out=true;p545_dvfs_uncertain=true;p149_dvfs_timeout(sent);
            p150_timeout_context(c,(uint32_t)send+1,next);
        }
	}
    p150_outcome(timed_out,first,false,started,cmd);
	return ETIMEDOUT;
}

/* Experimental DISP owner: one FIFO send, no retry of a lowering SET.
 * Input consumption plus sequence-matched answer is necessary, but not
 * sufficient: the caller checks the live clock path separately. */
static bool p545_dvfs_once(uint32_t cmd[4],bool *submitted){
    const uint32_t id=HAKIOS_ACPM_CH_DVFS;
    struct channel *c=&channels[id];
    *submitted=false;
    if(!c->usable || c->buffer)return false;
    uint32_t front=srd(c->in_front),rear=srd(c->in_rear);
    if(front>=c->len || rear!=front)return false;
    drain(c,id);
    uint32_t next=(front+1)%c->len;
    c->seq=c->seq%63+1;
    cmd[0]=(cmd[0]&~SEQ_MASK)|(c->seq<<SEQ_SHIFT);
    uint32_t sent_cmd[4];memcpy(sent_cmd,cmd,sizeof(sent_cmd));
    for(uint32_t w=0;w<4;w++)swr(c->in_base+front*c->elem+4*w,cmd[w]);
    __builtin_arm_dsb(15);swr(c->in_front,next);__builtin_arm_dsb(15);
    *submitted=true;
    wr(mbox,MBOX_INTGR0,1u<<(16+id));
    uint64_t started=mach_absolute_time(),until=deadline_us(ANSWER_US);
    bool answer=false;
    do{
        if(!answer)answer=take_answer(c,id,c->seq,cmd);
        if(answer && srd(c->in_rear)==next && srd(c->in_front)==next)return true;
        delay(POLL_US);
    }while(mach_absolute_time()<until);
    bool first=p149_dvfs_timeouts==0;
    p545_dvfs_uncertain=true;p149_dvfs_timeout(sent_cmd);
    p150_timeout_context(c,1,next);
    if(first){p150_first_outcome=2;p150_first_elapsed=mach_absolute_time()-started;}
    return false;
}

static int
request_buffer(struct channel *c, uint32_t id, uint32_t cmd[4])
{
	uint64_t deadline;

	c->seq = c->seq % 63 + 1;
	cmd[0] = (cmd[0] & ~SEQ_MASK) | c->seq << SEQ_SHIFT;
	wr(mbox, MBOX_INTCR1, 1u << id);
	for (uint32_t w = 0; w < 4; w++) {
		swr(c->in_base + 4 * w, cmd[w]);
	}
	__builtin_arm_dsb(0xf);
	wr(mbox, MBOX_INTGR0, 1u << (16 + id));
	for (deadline = deadline_us(BUFFER_US); !(rd(mbox, MBOX_INTSR1) & (1u << id));) {
		if (mach_absolute_time() >= deadline) {
			return ETIMEDOUT;
		}
		delay(POLL_US);
	}
	for (uint32_t w = 0; w < 4; w++) {
		cmd[w] = srd(c->out_base + 4 * w);
	}
	wr(mbox, MBOX_INTCR1, 1u << id);
	return 0;
}

int
hakios_acpm_request(uint32_t id, uint32_t cmd[4])
{
	int error;

	/* P127544: refuse experimental MIF writes and the unqualified A55 OPP
	 * at the common transport, including legacy callers. GET is unchanged. */
	if (id == HAKIOS_ACPM_CH_DVFS && cmd[2] != 1 &&
	    (cmd[0] == 0 || (cmd[0] == 2 && cmd[1] == 455000))) {
		uint32_t paired = 0;
		if (PE_parse_boot_argn("p12754", &paired, sizeof(paired)) && paired == 1){
            extern void hakios_p12714_denied_set(void);
            if(cmd[0]==2)hakios_p12714_denied_set();
			return EPERM;
        }
	}
	if (!acpm_ready || id >= CHANNELS_MOST || !channels[id].usable) {
		return ENXIO;
	}
	lck_mtx_lock(&acpm_lock);
	/* No legacy/parallel DISP writer while the exclusive trial owns it. */
	if(id==HAKIOS_ACPM_CH_DVFS && cmd[0]==8 && cmd[2]!=1 && p545_disp_closed())error=EBUSY;
	else error = channels[id].buffer ? request_buffer(&channels[id], id, cmd) : request_queue(&channels[id], id, cmd);
	lck_mtx_unlock(&acpm_lock);
	return error;
}

int
hakios_acpm_pmic_read(uint32_t type, uint32_t reg, uint8_t *value)
{
	uint32_t cmd[4] = { (type & 0xf) << 8 | (reg & 0xff), 0, 0, 0 };
	int error = hakios_acpm_request(HAKIOS_ACPM_CH_PMIC, cmd);

	if (error == 0 && (cmd[1] >> 24) != 0) {
		error = EIO;
	}
	if (error == 0) {
		*value = (uint8_t)(cmd[1] >> 8);
	}
	return error;
}

int
hakios_acpm_pmic_write(uint32_t type, uint32_t reg, uint8_t value)
{
	uint32_t cmd[4] = { (type & 0xf) << 8 | (reg & 0xff), 1u | (uint32_t)value << 8, 0, 0 };
	int error = hakios_acpm_request(HAKIOS_ACPM_CH_PMIC, cmd);

	return error == 0 && (cmd[1] >> 24) != 0 ? EIO : error;
}

int
hakios_acpm_pmic_update(uint32_t type, uint32_t reg, uint8_t value, uint8_t mask)
{
	uint32_t cmd[4] = { (type & 0xf) << 8 | (reg & 0xff), 2u | (uint32_t)value << 8 | (uint32_t)mask << 16, 0, 0 };
	int error = hakios_acpm_request(HAKIOS_ACPM_CH_PMIC, cmd);

	return error == 0 && (cmd[1] >> 24) != 0 ? EIO : error;
}

int
hakios_acpm_dvfs_get(uint32_t index, uint32_t *khz)
{
	uint32_t cmd[4] = { index, 0, 1, 0 };
	int error = hakios_acpm_request(HAKIOS_ACPM_CH_DVFS, cmd);

	if (error == 0) {
		*khz = cmd[1];
	}
	return error;
}

int
hakios_acpm_dvfs_set(uint32_t index, uint32_t khz)
{
	uint32_t cmd[4] = { index, khz, 0, 0 };

	return hakios_acpm_request(HAKIOS_ACPM_CH_DVFS, cmd);
}

/*
 * A DVFS domain's levels as the APM holds them, read only: its rate and voltage per level, the fastest first. Samsung's
 * kernel reads the same "fvmap" once at start (cal-if/fvmap.c fvmap_copy_from_sram, from acpm/acpm.c plugins_init) and
 * only reads it: the voltages in it are the ones the APM itself applies with each rate (ASV already applied by the boot;
 * Linux adds a margin to them only when its command line asks). A DVFS request names a rate, never a voltage.
 *   initdata +0x00   where the APM's plugins are (an offset into the SRAM), +0x04 how many (acpm_framework, framework.h)
 *   a plugin         0x30 bytes (struct plugin, fw_header/common.h, as the 32-bit APM lays it out): +0x04 its base (bit 0
 *                    a flag), +0x20 attached (a byte), +0x24 its size, +0x28 stays attached (a byte), +0x2C its name
 *   the DVFS plugin  the one whose name has "dvfs" in it; its map at base + the acpm node's fvmap_offset (0x6700 in the
 *                    phone's device tree) when the boot left it attached, at base + size when Linux loads it itself
 *   the map          a 24-byte header per domain, in the order of the DVFS indexes (struct fvmap_header, fvmap.h): +0x01
 *                    how many levels, +0x14 (16 bits) where they are from the map's start; a level is two words, the
 *                    rate (kHz) and the voltage (uV)
 * Returns how many levels it read into khz[] and uv[] (at most `most`), 0 when the map is not found or does not look
 * like one (each step said with `say`).
 */
#define ID_PLUGINS      0x00
#define ID_NPLUGINS     0x04
#define PL_SIZE         0x30
#define PL_BASE         0x04
#define PL_ATTACHED     0x20
#define PL_FWSIZE       0x24
#define PL_STAYS        0x28
#define PL_NAME         0x2C
#define FVMAP_OFFSET    EXYNOS_ACPM_FVMAP_OFFSET          /* the device tree's acpm { fvmap_offset = <26368>; } */
#define FV_HEADER       24
#define FV_NUM_LV       0x01
#define FV_O_RATEVOLT   0x14

static uint32_t
srd8(uint32_t off)
{
	return (srd(off & ~3u) >> (8 * (off & 3))) & 0xff;
}

static uint32_t
srd16(uint32_t off)
{
	return (srd(off & ~3u) >> (8 * (off & 2))) & 0xffff;
}

static bool
names_dvfs(const char *name)
{
	for (const char *p = name; p[0] && p[1] && p[2] && p[3]; p++) {
		if ((p[0] | 0x20) == 'd' && (p[1] | 0x20) == 'v' && (p[2] | 0x20) == 'f' && (p[3] | 0x20) == 's') {
			return true;
		}
	}
	return false;
}

/* where the DVFS plugin's map is in the SRAM; 0 when it is not found (said with `say`) */
static uint32_t
fvmap_at(int (*say)(const char *, ...))
{
	uint32_t plugins, count, map = 0;
	char name[24];

	plugins = srd(INITDATA + ID_PLUGINS);
	count = srd(INITDATA + ID_NPLUGINS);
	if (count == 0 || count > 32 || !sram_ok(plugins, count * PL_SIZE)) {
		say("acpm: fvmap: the plugins' table (+%#x, %u of them) is not where it may be read\n", plugins, count);
		return 0;
	}
	for (uint32_t i = 0; i < count && map == 0; i++) {
		uint32_t p = plugins + i * PL_SIZE, at_name = srd(p + PL_NAME), base = srd(p + PL_BASE) & ~1u;
		uint32_t attached = srd8(p + PL_ATTACHED), stays = srd8(p + PL_STAYS), size = srd(p + PL_FWSIZE);

		if (at_name == 0 || !sram_ok(at_name & ~3u, sizeof(name) + 4) || !printable(at_name, sizeof(name) - 1)) {
			continue;
		}
		copy_string(at_name, name, sizeof(name));
		if (!names_dvfs(name)) {
			continue;
		}
		map = base + (attached ? FVMAP_OFFSET : size);
		say("acpm: fvmap: plugin %u \"%s\": base +%#x, attached %u, stays %u, size %#x: the map at +%#x\n", i, name,
		    base, attached, stays, size, map);
	}
	if (map == 0) {
		say("acpm: fvmap: no plugin named for DVFS among %u\n", count);
	}
	return map;
}

uint32_t
hakios_acpm_dvfs_table(uint32_t index, uint32_t *khz, uint32_t *uv, uint32_t most, int (*say)(const char *, ...))
{
	uint32_t map, header, levels, at;

	if (!acpm_ready || (map = fvmap_at(say)) == 0) {
		return 0;
	}
	header = map + index * FV_HEADER;
	if (!sram_ok(header & ~3u, FV_HEADER + 4)) {
		say("acpm: fvmap: domain %u's header (+%#x) is not where it may be read\n", index, header);
		return 0;
	}
	levels = srd8(header + FV_NUM_LV);
	at = map + srd16(header + FV_O_RATEVOLT);
	if (levels == 0 || levels > most || !sram_ok(at, levels * 8)) {
		say("acpm: fvmap: domain %u: %u levels at +%#x: not a table (at most %u, inside the SRAM)\n", index, levels, at,
		    most);
		return 0;
	}
	for (uint32_t l = 0; l < levels; l++) {
		khz[l] = srd(at + 8 * l);
		uv[l] = srd(at + 8 * l + 4);
		if (khz[l] < 100000 || khz[l] > 4000000 || uv[l] < 300000 || uv[l] > 1500000 || (l > 0 && khz[l] >= khz[l - 1])) {
			say("acpm: fvmap: domain %u: level %u reads %u kHz %u uV: not a table (the fastest first, kHz and uV)\n",
			    index, l, khz[l], uv[l]);
			return 0;
		}
	}
	return levels;
}

/*
 * The APM asked to stop, as Samsung's kernel does before every power-off and restart (exynos_acpm_reboot() ->
 * acpm_enter_wfi(), drivers/soc/samsung/acpm/acpm.c:250-292): one request, word 0 the protocol's STOP bit (bit 22,
 * ACPM_IPC_PROTOCOL_STOP in include/soc/samsung/acpm_ipc_ctrl.h), on the channel of the acpm node itself (4 in the S9's
 * device tree; acpm_dvfs's is 5, s2mps18's 2). Samsung skips it on the 9810's first revision (EVT0) only. Its answer is
 * waited for as any other's; after it the APM answers nothing more, so nothing may come after it but PS_HOLD or a restart.
 */
#define ACPM_STOP       (1u << 22)

int
hakios_acpm_stop(void)
{
	uint32_t cmd[4] = { ACPM_STOP, 0, 0, 0 };

	return hakios_acpm_request(HAKIOS_ACPM_CH_ACPM, cmd);
}

/*
 * The other DVFS domains: the memory bus (MIF), the internal bus (INT, which also clocks the video codec's CLKCMU_MFC_BUS),
 * the display (DISP) and the rest. Their indexes are Samsung's (Apollo drivers/soc/samsung/cal-if/exynos9810/
 * acpm_dvfs_exynos9810.h:2-16: mif 0, int 1, cpucl0 2, cpucl1 3, g3d 4, intcam 5, fsys0 6, cam 7, disp 8, aud 9, iva 10,
 * score 11, cp 12; the devfreq nodes' dfs_id 0xb04000N carry the same N). Samsung's devfreq sets each with
 * cal_dfs_set_rate(dfs_id, kHz) -> exynos_acpm_set_rate(N, kHz) (exynos9810_bus_mif.c:216-224, cal-if.c:49-66), the
 * request hakios_acpm_dvfs_set() sends; the APM applies the level's voltage itself.
 * Samsung's limits, star2lte_kor_26.dts devfreq_* freq_info = <initial default_qos suspend min MAX reboot> (exynos-devfreq.c:
 * 959-970) and boot_info = <seconds kHz>: MIF max 2093000, boot 1794000 for 40 s (:9489-9490); INT max 667000, boot 667000
 * (:9511-9512); DISP max 640000, boot 640000 (:9553-9554). A rate asked here is never above Samsung's max nor the APM's top.
 *
 * Boot-args:
 *   bus_log=0   do not log the APM's tables at boot (default: one line per domain, read only)
 *   bus_max=1   MIF, INT and DISP to their top at boot, kept there (re-asked every 10 s, cheap)
 *   bus_max=2   MIF, INT and DISP at their top while frames are shown or video decoded (hakios_exynos_bus_busy()), back
 *               to Samsung's boot rates (1794000 / 667000 / 640000) after 5 s of neither
 *   bus_mask=N  which of the pinned domains bus_max moves, a bit per DVFS index (default 0x1a2: INT 1, INTCAM 5, CAM 7,
 *               DISP 8; MIF is bit 0). S-Boot leaves DISP at 400 MHz, INTCAM and CAM at their slowest (630 / 590 MHz) and MIF
 *               at 1794 MHz; Samsung's devfreq starts them at initial_freq (DISP 640000, INTCAM and CAM 690000 --
 *               star2lte_kor_26.dts devfreq_intcam/_cam freq_info). bus_max=1 with all of them hung the S9+ at once
 *               (build 17, a purple screen, nothing logged): bus_mask=0x1a2 leaves MIF where S-Boot put it.
 *   bus_mif_delay=S  MIF is moved only S seconds after the others (default 45: the console is up by then, so a hang
 *               says where), one APM level at a time (2002000, then 2093000), a line and a second between steps.
 *               It hangs the S9+ at the first step (build 20: green screen right after "asking for 2002000 kHz"): the
 *               bare request is not enough. Samsung's devfreq first sends the APM the MIF table and its INT min-lock
 *               pairs from the ECT (exynos9810_mif_constraint_parse: DATA_INIT per level, SET_CONST) -- not done here.
 */
#define BUS_DOMAINS_MOST        13
#define BUS_LEVELS_MOST         32
#define BUS_POLL_US             250000u
#define BUS_HOLD_MS             1000u   /* bus_max=2: busy if a frame or a decode came within this */
#define BUS_IDLE_MS             5000u   /* ... and back to the boot rates after this much without */
#define BUS_REASK_MS            10000u  /* bus_max=1: asked again this often (the APM may have been asked otherwise) */
#define CMU_MIF_PA              0x1B800000u     /* Apollo cal-if exynos9810 cmucal-sfr.c: CMU_MIF; PLL_CON0_PLL_MIF +0x120 */
#define CMU_MIF_PLL_CON0        0x120

static const char *const bus_names[BUS_DOMAINS_MOST] = {
	"MIF", "INT", "CPUCL0", "CPUCL1", "G3D", "INTCAM", "FSYS0", "CAM", "DISP", "AUD", "IVA", "SCORE", "CP",
};
static const struct bus_pin { uint32_t index, samsung_max, samsung_boot; } bus_pins[] = {
	{ 0, 2093000, 1794000 },        /* MIF  star2lte_kor_26.dts:9489-9490 */
	{ 1, 667000, 667000 },          /* INT  :9511-9512 */
	{ 8, 640000, 640000 },          /* DISP :9553-9554 */
	{ 5, 690000, 640000 },          /* INTCAM devfreq_intcam: freq_info initial/max 690000, boot_info 640000 */
	{ 7, 690000, 630000 },          /* CAM devfreq_cam: initial/max 690000, boot_info 630000 */
};
#define BUS_PINS        (sizeof(bus_pins) / sizeof(bus_pins[0]))
static uint32_t bus_top[BUS_DOMAINS_MOST];      /* the APM's fastest level of each domain, kHz (0: not read) */
static uint32_t bus_max, bus_log = 1, bus_level, bus_mask = 0x1a2, bus_mif_delay = 45;
static bool bus_mif_ready;              /* MIF stepped up already (bus_mif_step()): bus_set() may ask it */  /* bus_level: 0 not set, 1 the boot rates, 2 the top */
static uint64_t bus_busy_at,p143_bus_events;
static uint32_t p143_bus_init[BUS_DOMAINS_MOST],p143_bus_min[BUS_DOMAINS_MOST],p143_bus_next[BUS_DOMAINS_MOST],p143_bus_valid[BUS_DOMAINS_MOST];

static void
bus_say(const char *format, ...)
{
	char line[480];
	va_list ap;

	va_start(ap, format);
	vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	printf("%s", line);
	loader_log_line(line);
}

/* a frame shown (hakios.mali.c hakios_mali_frame) or a picture decoded (hakios.exynos_mfc.c): any context, a stamp only */
void hakios_exynos_bus_busy(void);
void
hakios_exynos_bus_busy(void)
{
	__atomic_store_n(&bus_busy_at, mach_absolute_time(), __ATOMIC_RELAXED);
    __atomic_fetch_add(&p143_bus_events,1,__ATOMIC_RELAXED);
}

/* PLL_MIF as the CMU has it, MHz (the DRAM's bus at about half); 0 when it cannot be read */
static uint32_t
bus_mif_pll_mhz(void)
{
	static vm_offset_t cmu_mif;
	uint32_t con0, m, p, s;

	if (cmu_mif == 0 && (cmu_mif = ml_io_map(CMU_MIF_PA, 0x1000)) == 0) {
		return 0;
	}
	con0 = rd(cmu_mif, CMU_MIF_PLL_CON0);
	m = (con0 >> 16) & 0x3ff;
	p = (con0 >> 8) & 0x3f;
	s = con0 & 7;
	return p != 0 && (con0 & (1u << 31)) ? (uint32_t)(26ull * m / p >> s) : 0;
}

#include "hakios.p127545_disp.h"
#include "hakios.p127545_ect.h"

/* P127545: read only; no ACPM GET/SET, no PD-local accesses. Serializes
 * mappings and AP requests; the second snapshot detects asynchronous APM
 * changes but does not freeze the APM. A virtual INT OPP is NOT one leaf. */
static int
p127545_cmu_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req)
{
 static vm_offset_t top,mif;
 uint32_t r[P545_NREG]={0},r2[P545_NREG]={0};
 struct p545_cmu_rates rates={0};
 char out[640];
 unsigned stable=0;
 uint32_t paired=0;
 if(!PE_parse_boot_argn("p12754",&paired,sizeof(paired)) || paired!=1)return ENODEV;
 lck_mtx_lock(&acpm_lock);
 if(!acpm_ready){lck_mtx_unlock(&acpm_lock);return ENXIO;}
 if(!top)top=ml_io_map(EXYNOS_CMU_TOP_PA,0x4000);
 if(!mif)mif=ml_io_map(CMU_MIF_PA,0x2000);
 if(top && mif){
  for(unsigned i=0;i<P545_NREG;i++)r[i]=rd(i>=P545_MIF_PLL?mif:top,p545_offsets[i]);
  __builtin_arm_dsb(15);
  for(unsigned i=0;i<P545_NREG;i++)r2[i]=rd(i>=P545_MIF_PLL?mif:top,p545_offsets[i]);
  stable=memcmp(r,r2,sizeof(r))==0;
  if(stable)rates=p545_decode(r);
 }
 lck_mtx_unlock(&acpm_lock);
 snprintf(out,sizeof(out),"version=1 stable=%u busc_khz=%u bus1_khz=%u disp_khz=%u mif_pll_khz=%u ddrphy2x_khz=%u mif_mux=%u fsys0_khz=%u int_opp_verified=0 mif_opp_verified=0 write_allowed=0 at_ticks=%llu frame_decode_events=%llu last_busy_ticks=%llu",
  stable,rates.busc,rates.bus1,rates.disp,rates.mif_pll,rates.ddrphy2x,r[P545_MIF_M]&1,rates.fsys0,(unsigned long long)mach_absolute_time(),
  (unsigned long long)__atomic_load_n(&p143_bus_events,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&bus_busy_at,__ATOMIC_RELAXED));
 return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127545_cmu,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127545_cmu_sysctl,"A","P127545 selected CMU clock calculation; not DVFS domain proof");
extern int hakios_display_requested_on(void);
static int p127143_bus_plan(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[400];unsigned n=0;
    const unsigned ids[]={0,1,8};
    n=(unsigned)snprintf(out,sizeof(out),"version=1 at=%llu display=%d fields=valid:boot:min:next:write_allowed traffic_proxy=%llu",
        (unsigned long long)mach_absolute_time(),hakios_display_requested_on(),(unsigned long long)__atomic_load_n(&p143_bus_events,__ATOMIC_RELAXED));
    for(unsigned j=0;j<3;j++){unsigned d=ids[j];
        unsigned valid=__atomic_load_n(&p143_bus_valid[d],__ATOMIC_ACQUIRE);
        unsigned init=__atomic_load_n(&p143_bus_init[d],__ATOMIC_RELAXED),min=__atomic_load_n(&p143_bus_min[d],__ATOMIC_RELAXED),next=__atomic_load_n(&p143_bus_next[d],__ATOMIC_RELAXED);
        n+=(unsigned)snprintf(out+n,sizeof(out)-n," d%u=%u:%u:%u:%u:0",d,valid,init,min,next);
    }
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127143_bus_plan,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p127143_bus_plan,"A","FVMAP metadata and workload proxy; INT/MIF writes not qualified");

#include "hakios.p127149_bounds.h"
/* Rev14.9 separates hypothetical capped feasibility from live proof.
 * Report the exact missing rows, never alias 2094 MHz to 2093 MHz. */
static int p149_bus_plan(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    struct p545_ect_snapshot ect;
    struct p545_int_fv f={0},again={0};
    bool valid=p545_ect_get(&ect),stable=false;
    lck_mtx_lock(&acpm_lock);
    if(acpm_ready && p545_int_fv_snapshot(&f)){
        __builtin_arm_dsb(15);
        stable=p545_int_fv_snapshot(&again) && !memcmp(&f,&again,sizeof(f));
    }
    lck_mtx_unlock(&acpm_lock);
    char out[1536];
    unsigned held=336000; /* exact FVMAP candidate, NOT measured FSYS */
    unsigned missing=0,first=0;
    if(valid && stable)for(unsigned i=0;i<f.nm;i++){
        uint32_t v=0;
        if(!p545_int_lookup(ect.mif,ect.mif_n,f.mif[i],&v) || !p545_int_has(f.intr,f.ni,v)){
            if(!missing)first=f.mif[i];
            missing++;
        }
    }
    /* Pinned starlte_eur_open_26 DTS freq_info[4]=2093000;
     * Samsung exynos-devfreq.c parses that as max_freq and bus_mif
     * filters before MINLOCK lookup. A reference cap, not runtime proof. */
    struct p149_bound stock={0};
    if(valid && stable)stock=p149_bound_cap(&ect,f.mif,f.nm,f.intr,f.ni,f.fsys,f.nf,2093000u,held);
    int used=snprintf(out,sizeof(out),"version=1 ect=%u fv_stable=%u missing=%u first_missing=%u assumed_fsys=%u stock_ref_cap=2093000 stock_ref_valid=%u stock_ref_floor=%u stock_ref_mask=%x cap_enforced=0 live_verified=0 ownership_verified=0 fvp_writes=0 write_allowed=0 rows=",
        valid,stable,missing,first,held,stock.valid,stock.floor,stock.mask);
    if(used<0 || (size_t)used>=sizeof(out))return EOVERFLOW;
    if(!valid || !stable){out[used++]='-';out[used]=0;}
    else for(unsigned i=0;i<f.nm;i++){
        struct p149_bound r=p149_bound_cap(&ect,f.mif,f.nm,f.intr,f.ni,f.fsys,f.nf,f.mif[i],held);
        int n=snprintf(out+used,sizeof(out)-(size_t)used,"%s%u:%u:%x:%u:%u",i?",":"",f.mif[i],r.floor,r.mask,r.valid,r.missing);
        if(n<0 || (size_t)n>=sizeof(out)-(size_t)used)return EOVERFLOW;
        used+=n;
    }
    return SYSCTL_OUT(req,out,(size_t)used+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127149_bus_plan,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p149_bus_plan,"A","Hypothetical cap:INT floor:mask:valid:missing; no live or write authority");

static int p149_transport_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[320];
    lck_mtx_lock(&acpm_lock);
    const struct channel *c=&channels[HAKIOS_ACPM_CH_DVFS];
    snprintf(out,sizeof(out),"version=1 ready=%u usable=%u buffer=%u owner=%u type=%u len=%u uncertain=%u timeouts=%u first_at=%llu first_cmd=%x/%x/%x/%x write_allowed=0",
        acpm_ready,c->usable,c->buffer,c->owner,c->type,c->len,p545_dvfs_uncertain,p149_dvfs_timeouts,
        (unsigned long long)p149_dvfs_first_at,p149_dvfs_first[0],p149_dvfs_first[1],p149_dvfs_first[2],p149_dvfs_first[3]);
    lck_mtx_unlock(&acpm_lock);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127149_transport_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p149_transport_stats,"A","First DVFS transport timeout raw command; no new transaction");

static int p150_transport_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    char out[600];uint64_t ns=0;
    lck_mtx_lock(&acpm_lock);
    absolutetime_to_nanoseconds(p150_first_elapsed,&ns);
    snprintf(out,sizeof(out),"version=1 channel=0 uncertain=%u answers=%llu mismatch=%llu arrivals_after_snapshot=%llu stale_drained=%llu queue_full=%llu retry_ok=%llu retry_fail=%llu first_attempt=%u first_screen=%u first_consumed=%u first_queue=%u/%u/%u/%u/%x first_outcome=%u first_elapsed_ms=%llu first_reply=%x/%x/%x/%x write_allowed=0",
        p545_dvfs_uncertain,(unsigned long long)p150_answers,(unsigned long long)p150_mismatch,(unsigned long long)p150_arrivals,
        (unsigned long long)p150_stale_drained,(unsigned long long)p150_full,(unsigned long long)p150_retry_ok,(unsigned long long)p150_retry_fail,p150_first_attempt,p150_first_screen,p150_first_consumed,
        p150_first_queue[0],p150_first_queue[1],p150_first_queue[2],p150_first_queue[3],p150_first_queue[4],p150_first_outcome,
        (unsigned long long)(ns/NSEC_PER_MSEC),p150_first_reply[0],p150_first_reply[1],p150_first_reply[2],p150_first_reply[3]);
    lck_mtx_unlock(&acpm_lock);
    return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p150_transport_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p150_transport_stats,"A","DVFS snapshot retirement, timeout queue and final request outcome; no write authority");

static int p1537_acpm_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(req->newptr)return EPERM;
    if(!lck_mtx_try_lock(&acpm_lock))return EBUSY;
    struct channel *c=&channels[HAKIOS_ACPM_CH_DVFS];
    bool valid=c->usable && !c->buffer;
    uint32_t f=valid?srd(c->out_front):UINT32_MAX,r=valid?srd(c->out_rear):UINT32_MAX;
    char out[320];snprintf(out,sizeof(out),"version=1 arrivals=%llu seq=%u rear=%u front=%u next=%u found=%u head_seq=%u live_front=%u live_rear=%u len=%u valid=%u scope=observed_not_retired",
        (unsigned long long)p150_arrivals,p1537_arrival_seq,p1537_arrival_rear,p1537_arrival_front,p1537_arrival_next,p1537_arrival_found,p1537_arrival_head,f,r,c->len,(unsigned)valid);
    lck_mtx_unlock(&acpm_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1537_acpm_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1537_acpm_stats,"A","Latest publication race snapshot; no drain or write authority");
static int p1540_acpm_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    lck_mtx_lock(&acpm_lock);
    struct channel *c=&channels[HAKIOS_ACPM_CH_DVFS];
    bool valid=acpm_ready && c->usable && !c->buffer && c->len>=2;
    uint32_t front=valid?srd(c->out_front):UINT32_MAX,rear=valid?srd(c->out_rear):UINT32_MAX;
    valid=valid && front<c->len && rear<c->len;
    char out[300];
    snprintf(out,sizeof(out),"version=1 arrivals=%llu matched=%llu unclassified=%llu pending=%u seq=%u slot=%u live_front=%u live_rear=%u len=%u valid=%u scope=exact_retired_publication",
        (unsigned long long)p150_arrivals,(unsigned long long)p1540_arrival_matched,
        (unsigned long long)p1540_arrival_unclassified,(unsigned)p1540_arrival_pending,
        p1540_arrival_seq,p1540_arrival_slot,front,rear,c->len,(unsigned)valid);
    lck_mtx_unlock(&acpm_lock);return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1540_acpm_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1540_acpm_stats,"A","Exact consumed publication events; observational only");

/* Rev14.8 Stage0: build the exact FVP candidate from the loader's
 * validated ECT MINLOCK and two matching FVMAP snapshots. No channel1
 * message, no DVFS SET, no assumed boot rate. Metadata != ownership.
 * The existing common transport MIF interlock remains authoritative. */
static int p148_fvp_plan(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    struct p545_ect_snapshot ect;
    struct p545_int_fv f={0},again={0};
    struct p545_int_bounds bound={0};
    bool valid=p545_ect_get(&ect),stable=false,usable=false;
    unsigned owner=0,type=0,len=0;
    lck_mtx_lock(&acpm_lock);
    if(acpm_ready){
        usable=channels[1].usable;owner=channels[1].owner;type=channels[1].type;len=channels[1].len;
        if(p545_int_fv_snapshot(&f)){
            __builtin_arm_dsb(15);
            stable=p545_int_fv_snapshot(&again) && !memcmp(&f,&again,sizeof(f));
        }
    }
    lck_mtx_unlock(&acpm_lock);
    if(valid && stable)bound=p545_int_bound(&ect,f.mif,f.nm,f.intr,f.ni,f.fsys,f.nf);
    char out[1024];
    int used=snprintf(out,sizeof(out),"version=1 stage=0 ect=%u fv_stable=%u complete=%u fingerprint=%u channel1=%u owner=%u type=%u len=%u mif_floor=%u fsys_floor=%u int_stage_mask=%x live_verified=0 ownership_verified=0 fvp_writes=0 write_allowed=0 rows=",
        valid,stable,bound.complete,valid?ect.fingerprint:0,usable,owner,type,len,bound.mif_floor,bound.fsys0_floor,bound.stage_mask);
    if(used<0 || (size_t)used>=sizeof(out))return EOVERFLOW;
    if(!bound.complete){out[used++]='-';out[used]=0;}
    else for(uint32_t i=0;i<f.nm;i++){
        uint32_t v=0;
        if(!p545_int_lookup(ect.mif,ect.mif_n,f.mif[i],&v))return EINVAL;
        int n=snprintf(out+used,sizeof(out)-(size_t)used,"%s%u:%u",i?",":"",f.mif[i],v);
        if(n<0 || (size_t)n>=sizeof(out)-(size_t)used)return EOVERFLOW;
        used+=n;
    }
    return SYSCTL_OUT(req,out,(size_t)used+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_fvp_plan,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p148_fvp_plan,"A","Read-only ECT/FVMAP FVP candidate; no firmware mutation");

/* PMU ALIVE status words only, no PD-local MMIO or SMC.
 * Offsets from stock exynos9810 pmucal_pd_list and Note9 bc887f4.
 * Never interpret a powered domain as unused. VTS is protected. */
static int p148_pd_stats(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req){
    if(EXYNOS_PMU_PA!=0x14060000UL)return ENOTSUP;
    static vm_offset_t pm;
    static const struct {const char *name;unsigned off;} pd[]={
        {"AUD",4},{"DCF",12},{"DCPOST",20},{"DCRD",28},{"DPU",36},{"DSPM",44},
        {"DSPS",52},{"G2D",60},{"G3D",68},{"ISPPRE",76},{"ISPHQ",84},{"ISPLP",92},
        {"IVA",100},{"MFC",108},{"VTS",124},{"CHUB",132}};
    char out[512];unsigned used=0;
    lck_mtx_lock(&acpm_lock);
    if(!acpm_ready){lck_mtx_unlock(&acpm_lock);return ENXIO;}
    if(!pm)pm=ml_io_map(EXYNOS_PMU_PA+0x4000u,0x1000);
    if(!pm){lck_mtx_unlock(&acpm_lock);return ENXIO;}
    used=(unsigned)snprintf(out,sizeof(out),"version=1 writes=0 ownership_verified=0 vts_protected=1");
    for(unsigned i=0;i<sizeof(pd)/sizeof(pd[0]);i++){
        int n=snprintf(out+used,sizeof(out)-used," %s=%x",pd[i].name,rd(pm,pd[i].off)&15u);
        if(n<0 || (size_t)n>=sizeof(out)-used){lck_mtx_unlock(&acpm_lock);return EOVERFLOW;}
        used+=(unsigned)n;
    }
    lck_mtx_unlock(&acpm_lock);return SYSCTL_OUT(req,out,used+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p127148_pd_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p148_pd_stats,"A","Passive Exynos9810 PMU domain status; never power authority");

/* every domain's levels, one line each, read only; bus_top[] filled */
static void
bus_report(void)
{
	uint32_t map = fvmap_at(printf);

	if (map == 0) {
		return;
	}
	for (uint32_t d = 0; d < BUS_DOMAINS_MOST; d++) {
		uint32_t header = map + d * FV_HEADER, levels, init_lv, at, n = 0;
		char line[400];

		if (!sram_ok(header & ~3u, FV_HEADER + 4)) {
			break;
		}
		levels = srd8(header + FV_NUM_LV);
		init_lv = srd8(header + 0x08);  /* fvmap.h struct fvmap_header: init_lv, the level the boot left */
		at = map + srd16(header + 0x14);
		if (levels == 0 || levels > BUS_LEVELS_MOST || !sram_ok(at, levels * 8)) {
			bus_say("bus: DVFS %u (%s): %u levels at +%#x: not a table\n", d, bus_names[d], levels, at);
			continue;
		}
		/* Boot metadata, not live readback. Do not propose a change if the
		 * init index is invalid or the table is not strictly descending. */
		if (d == 0 || d == 1 || d == 5 || d == 7 || d == 8) {
			bool valid = init_lv < levels;
			uint32_t prev = 4000001u;
			for (uint32_t l = 0; l < levels; l++) {
				uint32_t f = srd(at + 8 * l), uv = srd(at + 8 * l + 4);
				if (f < 1000 || f >= prev || uv < 300000 || uv > 1500000) valid = false;
				prev = f;
			}
			if(d==0 || d==1 || d==8){
                __atomic_store_n(&p143_bus_valid[d],0,__ATOMIC_RELEASE);
                if(valid){__atomic_store_n(&p143_bus_init[d],srd(at+8*init_lv),__ATOMIC_RELAXED);
                    __atomic_store_n(&p143_bus_min[d],prev,__ATOMIC_RELAXED);
                    __atomic_store_n(&p143_bus_next[d],srd(at+8*(init_lv+1<levels?init_lv+1:init_lv)),__ATOMIC_RELAXED);
                    __atomic_store_n(&p143_bus_valid[d],1,__ATOMIC_RELEASE);}
            }
            if (valid) bus_say("p127544-bus: domain=%u init=%u min=%u next=%u at_min=%u live_verified=0 write_allowed=0\n",
			    d, srd(at + 8 * init_lv), prev, srd(at + 8 * (init_lv + 1 < levels ? init_lv + 1 : init_lv)), init_lv + 1 == levels);
			else bus_say("p127544-bus: domain=%u invalid table or init index; write_allowed=0\n", d);
		}
		n = (uint32_t)snprintf(line, sizeof(line), "bus: DVFS %u (%s): %u levels, the boot's level %u; kHz/uV:", d,
		    bus_names[d], levels, init_lv);
		for (uint32_t l = 0; l < levels && n < sizeof(line) - 24; l++) {
			uint32_t khz = srd(at + 8 * l), uv = srd(at + 8 * l + 4);

			if (l == 0 && khz >= 1000 && khz <= 4000000) {
				bus_top[d] = khz;
			}
			n += (uint32_t)snprintf(line + n, sizeof(line) - n, " %u/%u", khz, uv);
		}
		if (n < sizeof(line) - 2) {
			line[n] = '\n';
			line[n + 1] = 0;
		}
		if (bus_log) {
			bus_say("%s", line);
		}
	}
}

/* the pinned domains to their top (top true) or to Samsung's boot rates */
static void
bus_set(bool top, bool quiet)
{
	uint32_t before = bus_mif_pll_mhz();

	for (uint32_t i = 0; i < BUS_PINS; i++) {
		const struct bus_pin *b = &bus_pins[i];
		uint32_t want = b->samsung_boot;
		int e;

		if ((bus_mask & (1u << b->index)) == 0 || (b->index == 0 && !bus_mif_ready)) {
			continue;
		}
		if (top) {
			want = bus_top[b->index] != 0 && bus_top[b->index] < b->samsung_max ? bus_top[b->index] : b->samsung_max;
		}
		e = hakios_acpm_dvfs_set(b->index, want);
		if (!quiet || e != 0) {
			bus_say("bus: %s (DVFS %u) asked for %u kHz (%s; the APM's top %u, Samsung's max %u): %d\n",
			    bus_names[b->index], b->index, want, top ? "the top" : "Samsung's boot rate", bus_top[b->index],
			    b->samsung_max, e);
		}
	}
	if (!quiet) {
		bus_say("bus: PLL_MIF %u MHz before, %u MHz after (the memory bus at about half)\n", before, bus_mif_pll_mhz());
	}
	bus_level = top ? 2 : 1;
}

/* MIF from where it is to its top a level at a time, each step said before it is asked (a hang names its step) */
static void
bus_mif_step(void)
{
	static const uint32_t steps[] = { 2002000, 2093000 };
	uint32_t top = bus_top[0] != 0 && bus_top[0] < bus_pins[0].samsung_max ? bus_top[0] : bus_pins[0].samsung_max;

	for (uint32_t i = 0; i < sizeof(steps) / sizeof(steps[0]) && steps[i] <= top; i++) {
		int e;

		bus_say("bus: MIF: asking for %u kHz (PLL_MIF %u MHz now)\n", steps[i], bus_mif_pll_mhz());
		delay(100000);
		e = hakios_acpm_dvfs_set(0, steps[i]);
		bus_say("bus: MIF: %u kHz asked: %d; PLL_MIF %u MHz\n", steps[i], e, bus_mif_pll_mhz());
		if (e != 0) {
			return;
		}
		delay(1000000);
	}
	bus_mif_ready = true;
}

static void
bus_thread(__unused void *arg, __unused wait_result_t wr)
{
	uint64_t hold, idle, reask, last_ask = 0;

	for (int tries = 0; !hakios_acpm_init(printf); tries++) {
		if (tries >= 40) {
			bus_say("bus: no ACPM: the DVFS domains are left as they are\n");
			return;
		}
		delay(BUS_POLL_US);
	}
	bus_report();
	if (bus_max == 0) {
		return;
	}
	nanoseconds_to_absolutetime((uint64_t)BUS_HOLD_MS * NSEC_PER_MSEC, &hold);
	nanoseconds_to_absolutetime((uint64_t)BUS_IDLE_MS * NSEC_PER_MSEC, &idle);
	nanoseconds_to_absolutetime((uint64_t)BUS_REASK_MS * NSEC_PER_MSEC, &reask);
	bus_say("bus: bus_max=%u, bus_mask %#x: the pinned domains (MIF, INT, INTCAM, CAM, DISP) %s\n", bus_max, bus_mask, bus_max == 1 ? "at their top from now on" :
	    "at their top while frames are shown or video decoded, Samsung's boot rates after 5 s of neither");
	uint64_t mif_at = mach_absolute_time(), mif_wait;

	nanoseconds_to_absolutetime((uint64_t)bus_mif_delay * NSEC_PER_SEC, &mif_wait);
	for (;;) {
		uint64_t now = mach_absolute_time(), busy = __atomic_load_n(&bus_busy_at, __ATOMIC_RELAXED);

		if ((bus_mask & 1u) != 0 && !bus_mif_ready && mif_at != 0 && now - mif_at >= mif_wait) {
			mif_at = 0;     /* (once: a step refused leaves MIF where it got to) */
			bus_mif_step();
		}

		if (bus_max == 1) {
			if (bus_level == 0 || now - last_ask >= reask) {
				bus_set(true, bus_level != 0);
				last_ask = now;
			}
		} else if (busy != 0 && now - busy < hold) {
			if (bus_level != 2) {
				bus_set(true, bus_level != 0);
			}
		} else if (bus_level == 2 && (busy == 0 || now - busy >= idle)) {
			bus_set(false, true);
		}
		delay(BUS_POLL_US);
	}
}

static void
hakios_exynos_bus_start(void)
{
	thread_t thread;

	if (!HAKIOS_SOC_HAS(APM_MBOX_PA)) {
		return;
	}
	(void)PE_parse_boot_argn("bus_max", &bus_max, sizeof(bus_max));
	(void)PE_parse_boot_argn("bus_log", &bus_log, sizeof(bus_log));
	(void)PE_parse_boot_argn("bus_mask", &bus_mask, sizeof(bus_mask));
	(void)PE_parse_boot_argn("bus_mif_delay", &bus_mif_delay, sizeof(bus_mif_delay));
	if ((bus_max == 0 && bus_log == 0) || bus_max > 2) {
		return;
	}
	if (kernel_thread_start(bus_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}

/*
 * The Galaxy S9's CPU clocks through ACPM's DVFS (Samsung's cal_dfs_set_rate -> exynos_acpm_set_rate: domain index,
 * kHz, FREQ_REQ). acpm_dvfs_exynos9810.h: dvfs_cpucl0 (the A55s) is index 2, dvfs_cpucl1 (the M3s) index 3.
 * boot-args cpufreq_lit=kHz, cpufreq_big=kHz; nothing without them. With cpufreq_gov=1 the governor
 * (drivers/power/exynos/hakios.exynos_cpufreq.c) sets both clusters' rates instead, and these two are not used.
 */
void hakios_exynos_dvfs_start(void);
void
hakios_exynos_dvfs_start(void)
{
	static const struct { const char *arg, *name; uint32_t index; } doms[] = {
		{ "cpufreq_lit", "the A55s (cpucl0)", 2 }, { "cpufreq_big", "the M3s (cpucl1)", 3 },
	};

	hakios_exynos_bus_start();
	if (hakios_exynos_cpufreq_gov_start()) {
		return;
	}
	for (uint32_t i = 0; i < sizeof(doms) / sizeof(doms[0]); i++) {
		uint32_t want = 0, before = 0, after = 0;
		int e1, e2, e3;

		if (!PE_parse_boot_argn(doms[i].arg, &want, sizeof(want)) || want == 0) {
			continue;
		}
		if (!hakios_acpm_init(printf)) {
			printf("dvfs: no ACPM: %s left as they are\n", doms[i].name);
			return;
		}
		e1 = hakios_acpm_dvfs_get(doms[i].index, &before);
		e2 = hakios_acpm_dvfs_set(doms[i].index, want);
		e3 = hakios_acpm_dvfs_get(doms[i].index, &after);
		{
			char line[160];

			snprintf(line, sizeof(line), "dvfs: %s: %u kHz (%d) -> asked %u kHz (%d) -> now %u kHz (%d)\n", doms[i].name,
			    before, e1, want, e2, after, e3);
			printf("%s", line);
			loader_log_line(line);
		}
	}
}

bool hakios_p1594_acpm_clean(void);
bool hakios_p1594_acpm_clean(void)
{
	bool ok;
	lck_mtx_lock(&acpm_lock);
	ok = acpm_ready && channels[HAKIOS_ACPM_CH_DVFS].usable &&
	    !p545_dvfs_uncertain && p149_dvfs_timeouts == 0 &&
	    bus_max == 0 && !p545_disp_closed();
	lck_mtx_unlock(&acpm_lock);
	return ok;
}

bool hakios_p1594_cmu_live_khz(uint32_t *int_khz, uint32_t *disp_khz, uint32_t *fsys0_khz);
bool hakios_p1594_cmu_live_khz(uint32_t *int_khz, uint32_t *disp_khz, uint32_t *fsys0_khz)
{
	static vm_offset_t p94_top, p94_mif;
	uint32_t r[P545_NREG], r2[P545_NREG];
	struct p545_cmu_rates rates = { 0 };
	bool ok = false;

	if (!HAKIOS_SOC_HAS(APM_MBOX_PA))
		return false;
	lck_mtx_lock(&acpm_lock);
	if (!p94_top) p94_top = ml_io_map(EXYNOS_CMU_TOP_PA, 0x4000);
	if (!p94_mif) p94_mif = ml_io_map(CMU_MIF_PA, 0x2000);
	if (p94_top && p94_mif) {
		for (unsigned i = 0; i < P545_NREG; i++)
			r[i] = rd(i >= P545_MIF_PLL ? p94_mif : p94_top, p545_offsets[i]);
		__builtin_arm_dsb(15);
		for (unsigned i = 0; i < P545_NREG; i++)
			r2[i] = rd(i >= P545_MIF_PLL ? p94_mif : p94_top, p545_offsets[i]);
		if (memcmp(r, r2, sizeof(r)) == 0) {
			rates = p545_decode(r);
			ok = rates.busc != 0 && rates.fsys0 != 0;
		}
	}
	lck_mtx_unlock(&acpm_lock);
	if (int_khz) *int_khz = ok ? rates.busc : 0u;
	if (disp_khz) *disp_khz = ok ? rates.disp : 0u;
	if (fsys0_khz) *fsys0_khz = ok ? rates.fsys0 : 0u;
	return ok;
}

/* P1595: conservative static-screen MIF DVFS helpers. The legacy P127544
 * transport interlock inside hakios_acpm_request() remains authoritative for
 * all external/legacy callers. These helpers require a validated ECT MINLOCK
 * table, matching FVMAP snapshots, FVP channel-1 DATA_INIT + SET_CONST commit,
 * and restrict targets strictly to the 4 intermediate levels [1014..1794 MHz]. */
static bool p1595_mif_fvp_ready, p1595_mif_fvp_failed;
static int p1595_mif_fvp_last_err;

int hakios_p1595_mif_init_fvp(void);
int hakios_p1595_mif_init_fvp(void)
{
	struct p545_ect_snapshot ect;
	struct p545_int_fv fv = { 0 }, again = { 0 };
	static const uint32_t req_opps[6] = { 1794000u, 1539000u, 1352000u, 1014000u, 845000u, 676000u };
	uint32_t use_level = 0u;
	int err = 0;

	if (__atomic_load_n(&p1595_mif_fvp_ready, __ATOMIC_ACQUIRE))
		return 0;
	if (__atomic_load_n(&p1595_mif_fvp_failed, __ATOMIC_ACQUIRE))
		return p1595_mif_fvp_last_err ? p1595_mif_fvp_last_err : EIO;
	if (!p545_ect_get(&ect)) {
		p1595_mif_fvp_last_err = ENOENT;
		__atomic_store_n(&p1595_mif_fvp_failed, true, __ATOMIC_RELEASE);
		return ENOENT;
	}
	lck_mtx_lock(&acpm_lock);
	if (p1595_mif_fvp_ready) {
		lck_mtx_unlock(&acpm_lock);
		return 0;
	}
	if (!acpm_ready || !channels[HAKIOS_ACPM_CH_DVFS].usable ||
	    !channels[1].usable || channels[1].buffer ||
	    p545_dvfs_uncertain || p149_dvfs_timeouts != 0 || bus_max != 0) {
		err = ENXIO;
		goto fail_locked;
	}
	if (!p545_int_fv_snapshot(&fv)) {
		err = ENOENT;
		goto fail_locked;
	}
	__builtin_arm_dsb(15);
	if (!p545_int_fv_snapshot(&again) || memcmp(&fv, &again, sizeof(fv)) != 0) {
		err = EAGAIN;
		goto fail_locked;
	}
	for (unsigned k = 0u; k < 6u; k++) {
		uint32_t min_int = 0u;
		if (!p545_int_has(fv.mif, fv.nm, req_opps[k]) ||
		    !p545_int_lookup(ect.mif, ect.mif_n, req_opps[k], &min_int) ||
		    !p545_int_has(fv.intr, fv.ni, min_int)) {
			err = EINVAL;
			goto fail_locked;
		}
		if (req_opps[k] <= 1014000u && min_int > 178000u) {
			err = ERANGE;
			goto fail_locked;
		}
		if (req_opps[k] == 1794000u && min_int > 534000u) {
			err = ERANGE;
			goto fail_locked;
		}
	}
	/* Samsung exynos9810_bus_mif.c: send filtered MIF OPP <= 2093 MHz and its
	 * exact ECT INT MINLOCK pair on FVP channel 1 with DATA_INIT (5), then
	 * commit nr_constraint + boot initial_freq (1794 MHz) with SET_CONST (1). */
	for (uint32_t i = 0u; i < fv.nm; i++) {
		uint32_t min_int = 0u;
		uint32_t cmd[4];
		if (fv.mif[i] > 2093000u)
			continue;
		if (!p545_int_lookup(ect.mif, ect.mif_n, fv.mif[i], &min_int)) {
			err = EINVAL;
			goto fail_locked;
		}
		cmd[0] = use_level;
		cmd[1] = fv.mif[i];
		cmd[2] = 5u; /* DATA_INIT */
		cmd[3] = min_int;
		err = request_queue(&channels[1], 1u, cmd);
		if (err != 0)
			goto fail_locked;
		use_level++;
	}
	if (use_level < 4u) {
		err = EINVAL;
		goto fail_locked;
	}
	{
		uint32_t commit[4] = { use_level, 1794000u, 5u /* DATA_INIT */, 1u /* SET_CONST */ };
		err = request_queue(&channels[1], 1u, commit);
		if (err != 0)
			goto fail_locked;
	}
	__atomic_store_n(&p1595_mif_fvp_ready, true, __ATOMIC_RELEASE);
	p1595_mif_fvp_last_err = 0;
	lck_mtx_unlock(&acpm_lock);
	printf("p1595-mif: FVP channel 1 initialized (%u levels, init=1794000 kHz)\n", use_level);
	return 0;

fail_locked:
	p1595_mif_fvp_last_err = err;
	__atomic_store_n(&p1595_mif_fvp_failed, true, __ATOMIC_RELEASE);
	lck_mtx_unlock(&acpm_lock);
	printf("p1595-mif: FVP init failed err=%d levels=%u (falling back to INT/DISP/FSYS0 only)\n", err, use_level);
	return err;
}

int hakios_p1595_mif_set(uint32_t khz);
int hakios_p1595_mif_set(uint32_t khz)
{
	uint32_t cmd[4] = { 0u, khz, 0u, 0u };
	int err;

	if (khz != 1794000u && khz != 1539000u && khz != 1352000u &&
	    khz != 1014000u && khz != 845000u && khz != 676000u)
		return EINVAL;
	if (!__atomic_load_n(&p1595_mif_fvp_ready, __ATOMIC_ACQUIRE) ||
	    __atomic_load_n(&p1595_mif_fvp_failed, __ATOMIC_ACQUIRE))
		return EPERM;
	lck_mtx_lock(&acpm_lock);
	if (!acpm_ready || !channels[HAKIOS_ACPM_CH_DVFS].usable ||
	    p545_dvfs_uncertain || p149_dvfs_timeouts != 0 || bus_max != 0) {
		lck_mtx_unlock(&acpm_lock);
		return ENXIO;
	}
	err = channels[HAKIOS_ACPM_CH_DVFS].buffer
	    ? request_buffer(&channels[HAKIOS_ACPM_CH_DVFS], HAKIOS_ACPM_CH_DVFS, cmd)
	    : request_queue(&channels[HAKIOS_ACPM_CH_DVFS], HAKIOS_ACPM_CH_DVFS, cmd);
	lck_mtx_unlock(&acpm_lock);
	return err;
}

/* P1603 1B: Dedicated ACPM transport for qualified LITTLE CPUCL0 455 MHz
 * deep-idle level (593.75 mV FVMAP). Preserves legacy hakios_acpm_request()
 * P127544 interlock verbatim for all other callers. */
int hakios_p1603_lit455_set(uint32_t khz, uint32_t answer[4]);
int hakios_p1603_lit455_set(uint32_t khz, uint32_t answer[4])
{
	uint32_t cmd[4] = { 2u, khz, 0u, 0u };
	int err;

	if (khz != 455000u)
		return EINVAL;
	lck_mtx_lock(&acpm_lock);
	if (!acpm_ready || !channels[HAKIOS_ACPM_CH_DVFS].usable ||
	    p545_dvfs_uncertain || p149_dvfs_timeouts != 0) {
		lck_mtx_unlock(&acpm_lock);
		return ENXIO;
	}
	err = channels[HAKIOS_ACPM_CH_DVFS].buffer
	    ? request_buffer(&channels[HAKIOS_ACPM_CH_DVFS], HAKIOS_ACPM_CH_DVFS, cmd)
	    : request_queue(&channels[HAKIOS_ACPM_CH_DVFS], HAKIOS_ACPM_CH_DVFS, cmd);
	lck_mtx_unlock(&acpm_lock);
	if (answer) {
		answer[0] = cmd[0];
		answer[1] = cmd[1];
		answer[2] = cmd[2];
		answer[3] = cmd[3];
	}
	return err;
}

/* P1606-B: Dedicated ACPM transport for active thermal bus relief
 * (MIF 1794 <-> 1014 MHz, INT 534 <-> 336 MHz; FSYS0=336 & DISP=400 untouched).
 * Preserves P1596 static-screen write-call contract verbatim in cpufreq.c. */
int hakios_p1606_mif_set(uint32_t khz);
int hakios_p1606_mif_set(uint32_t khz)
{
	if (khz != 1794000u && khz != 1539000u && khz != 1352000u && khz != 1014000u)
		return EINVAL;
	return hakios_p1595_mif_set(khz);
}

int hakios_p1606_int_set(uint32_t khz);
int hakios_p1606_int_set(uint32_t khz)
{
	if (khz != 534000u && khz != 336000u)
		return EINVAL;
	return hakios_acpm_dvfs_set(1u, khz);
}

/* Diagnostic snapshot only. Caller is governor on a settled tick, never
 * inserted into the ACPM DVFS ladder or called from interrupt context.
 * Preserve both MIF reads even when the existing decoder returns zero. */
bool hakios_p1596_diag_clock_read(struct p96d_clock *dst)
{
 static vm_offset_t diag_top, diag_mif;
 uint32_t first[P545_NREG], second[P545_NREG];
 struct p545_cmu_rates rates = { 0 };
 if (!dst || !HAKIOS_SOC_HAS(APM_MBOX_PA)) return false;
 memset(dst, 0, sizeof(*dst));
 lck_mtx_lock(&acpm_lock);
 if (!diag_top) diag_top=ml_io_map(EXYNOS_CMU_TOP_PA, 0x4000);
 if (!diag_mif) diag_mif=ml_io_map(CMU_MIF_PA, 0x2000);
 if (!diag_top || !diag_mif) {
  lck_mtx_unlock(&acpm_lock);
  dst->quality = P96D_CLOCK_MAP_FAIL;
  return false;
 }
 for(unsigned i=0;i<P545_NREG;i++)
  first[i]=rd(i>=P545_MIF_PLL?diag_mif:diag_top,p545_offsets[i]);
 __builtin_arm_dsb(15);
 for(unsigned i=0;i<P545_NREG;i++)
  second[i]=rd(i>=P545_MIF_PLL?diag_mif:diag_top,p545_offsets[i]);
 lck_mtx_unlock(&acpm_lock);
 dst->pll_a=first[P545_MIF_PLL];
 dst->pll_b=second[P545_MIF_PLL];
 dst->mux_a=first[P545_MIF_M];
 dst->mux_b=second[P545_MIF_M];
 if (dst->pll_a != dst->pll_b || dst->mux_a != dst->mux_b)
  dst->quality |= P96D_CLOCK_MIF_UNSTABLE;
 if (memcmp(first, second, sizeof(first)) != 0)
  dst->quality |= P96D_CLOCK_TOP_UNSTABLE;
 if (!p545_pll(dst->pll_b)) dst->quality |= P96D_CLOCK_PLL_INVALID;
 if (dst->mux_b & P545_BUSY) dst->quality |= P96D_CLOCK_MUX_BUSY;
 if (dst->mux_b & 1u) dst->quality |= P96D_CLOCK_ALT_PARENT;
 /* A different TOP register may change while the MIF pair is stable.
  * Report TOP_UNSTABLE independently; do not make MIF evidence vanish. */
 if (!(dst->quality & (P96D_CLOCK_MIF_UNSTABLE | P96D_CLOCK_PLL_INVALID |
                       P96D_CLOCK_MUX_BUSY | P96D_CLOCK_ALT_PARENT))) {
  rates=p545_decode(second);
  dst->pll_khz=rates.mif_pll;
  dst->ddrphy2x_khz=rates.ddrphy2x;
  dst->quality |= P96D_CLOCK_DECODED;
 }
 return true;
}
bool hakios_p1595_cmu_mif_live(uint32_t *mif_pll_khz, uint32_t *ddrphy2x_khz, uint32_t *mif_mux);
bool hakios_p1595_cmu_mif_live(uint32_t *mif_pll_khz, uint32_t *ddrphy2x_khz, uint32_t *mif_mux)
{
	static vm_offset_t p95_top, p95_mif;
	uint32_t r[P545_NREG], r2[P545_NREG];
	struct p545_cmu_rates rates = { 0 };
	uint32_t mux = 0u;
	bool ok = false;

	if (!HAKIOS_SOC_HAS(APM_MBOX_PA))
		return false;
	lck_mtx_lock(&acpm_lock);
	if (!p95_top) p95_top = ml_io_map(EXYNOS_CMU_TOP_PA, 0x4000);
	if (!p95_mif) p95_mif = ml_io_map(CMU_MIF_PA, 0x2000);
	if (p95_top && p95_mif) {
		for (unsigned i = 0; i < P545_NREG; i++)
			r[i] = rd(i >= P545_MIF_PLL ? p95_mif : p95_top, p545_offsets[i]);
		__builtin_arm_dsb(15);
		for (unsigned i = 0; i < P545_NREG; i++)
			r2[i] = rd(i >= P545_MIF_PLL ? p95_mif : p95_top, p545_offsets[i]);
		if (memcmp(r, r2, sizeof(r)) == 0) {
			rates = p545_decode(r);
			mux = r[P545_MIF_M] & 1u;
			ok = rates.mif_pll != 0u || rates.ddrphy2x != 0u;
		}
	}
	lck_mtx_unlock(&acpm_lock);
	if (mif_pll_khz) *mif_pll_khz = ok ? rates.mif_pll : 0u;
	if (ddrphy2x_khz) *ddrphy2x_khz = ok ? rates.ddrphy2x : 0u;
	if (mif_mux) *mif_mux = ok ? mux : 0u;
	return ok;
}

/* Independent read-only endpoint. Never reached by the governor or IRQ path.
 * Read only the path selected by each snapshot; do not touch APM/OPP state. */
#include "hakios.p1596_mif_switch_v2.h"

static void
mifs_snapshot(vm_offset_t top, vm_offset_t mif, struct mifs_snap *s)
{
 s->ddr_mux=rd(mif,MIFS_DDR_MUX_OFF);
 if (s->ddr_mux & P545_BUSY) return;
 if (s->ddr_mux & 1u) {
  s->top_mux=rd(top,MIFS_TOP_MUX_OFF);
  s->top_gate=rd(top,MIFS_TOP_GATE_OFF);
  if(s->top_mux & P545_BUSY) return;
 }
 const struct mifs_path *p=&mifs_paths[mifs_parent_for(s)];
 if(p->source) s->source=rd(s->ddr_mux & 1u ? top : mif,p->source);
 if(p->div) s->div=rd(top,p->div);
 if(p->div2) s->div2=rd(top,p->div2);
}

static int
p1596_mif_switch_v2_sysctl(__unused struct sysctl_oid *o,__unused void *a,__unused int b,struct sysctl_req *req)
{
 static vm_offset_t top,mif;
 struct mifs_snap first={0},second={0};
 struct mifs_rate rate={MIFS_MAP_FAIL,MIFS_UNKNOWN,0};
 char out[640];
 uint64_t at;
 if (!HAKIOS_SOC_HAS(APM_MBOX_PA)) return ENODEV;
 lck_mtx_lock(&acpm_lock);
 if (!acpm_ready) {
  lck_mtx_unlock(&acpm_lock);
  return ENXIO;
 }
 if (!top) top=ml_io_map(EXYNOS_CMU_TOP_PA,0x4000);
 if (!mif) mif=ml_io_map(CMU_MIF_PA,0x2000);
 if(top && mif) {
  mifs_snapshot(top,mif,&first);
  __builtin_arm_dsb(15);
  mifs_snapshot(top,mif,&second);
  rate=mifs_decode(&first,&second);
 }
 at=mach_absolute_time();
 lck_mtx_unlock(&acpm_lock);
 snprintf(out,sizeof(out),
   "version=2 quality=%s ddrphy2x_khz=%u ddr_mux_a=0x%x ddr_mux_b=0x%x "
   "top_mux_a=0x%x top_mux_b=0x%x top_gate_a=0x%x top_gate_b=0x%x "
   "source_a=0x%x source_b=0x%x div_a=0x%x div_b=0x%x div2_a=0x%x div2_b=0x%x "
   "parent=%s gate=raw_only scope=selected_leaf_not_dram at=%llu",
   mifs_quality_names[rate.quality],rate.khz,first.ddr_mux,second.ddr_mux,
   first.top_mux,second.top_mux,first.top_gate,second.top_gate,
   first.source,second.source,first.div,second.div,first.div2,second.div2,
   mifs_parent_names[rate.parent],(unsigned long long)at);
 return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1596_mif_switch_v2,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p1596_mif_switch_v2_sysctl,"A","P1596 v2 selected DDRPHY2X clock, diagnostic only");
