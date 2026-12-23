/*
 * Copyright (c) 2007-2021 Apple Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 *
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */
/*
 *	File:	arm64/cpu.c
 *
 *	cpu specific routines
 */

#include <pexpert/arm64/board_config.h>
#include <kern/kalloc.h>
#include <kern/machine.h>
#include <kern/cpu_number.h>
#include <kern/percpu.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/timer_queue.h>
#include <arm/cpu_data.h>
#include <arm/cpuid.h>
#include <arm/caches_internal.h>
#include <arm/cpu_data_internal.h>
#include <arm/cpu_internal.h>
#include <arm/misc_protos.h>
#include <arm/machine_cpu.h>
#include <arm/rtclock.h>
#include <arm64/proc_reg.h>
#include <mach/processor_info.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
#include <pexpert/arm/protos.h>
#include <pexpert/device_tree.h>
#include <sys/kdebug.h>
#include <arm/machine_routines.h>

#include <machine/atomic.h>

#include <san/kasan.h>

#if KPC
#include <kern/kpc.h>
#endif

#if MONOTONIC
#include <kern/monotonic.h>
#endif /* MONOTONIC */

#if KPERF
#include <kperf/kptimer.h>
#endif /* KPERF */

#if HIBERNATION
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOHibernatePrivate.h>
#endif /* HIBERNATION */


#include <libkern/section_keywords.h>

extern boolean_t        idle_enable;
extern uint64_t         wake_abstime;
/* P12 scheduler-clock-idle ground truth, strictly observational. This
 * does NOT call PSCI, CPU_OFF, CPU_SUSPEND, CPD, SICD or system suspend.
 * Disabled by default; the governor exposes read-only per-core counters. */
volatile uint32_t hakios_p12_wfi_probe_enable;
volatile uint64_t hakios_p12_wfi_entries[8];
volatile uint64_t hakios_p12_wfi_ticks[8];
/* P12.1: count WHERE the scheduler idle path goes, not just WFI.
 * All counters are passive and disabled unless p12_wfi_probe=1. */
volatile uint64_t hakios_p12_idle_enter[8];
volatile uint64_t hakios_p12_idle_denied[8];
volatile uint64_t hakios_p12_idle_timer[8];
volatile uint64_t hakios_p12_idle_wfe[8];
volatile uint64_t hakios_p12_idle_wfi_path[8];
volatile uint64_t hakios_p12_idle_no_wfi[8];
volatile uint64_t hakios_p12_idle_exit_count[8];
volatile uint64_t hakios_p12_idle_unmapped;
volatile uint32_t hakios_p12_idle_last_unknown;
/* IRQ observations are independent of WFI return counts. A pending IRQ
 * can arrive after a return, or several IRQs can share one return.
 * Count only acknowledged IDs, never touch GIC MMIO in this probe. */
volatile uint32_t hakios_p124_phys[8],hakios_p124_phys_valid[8];
volatile uint64_t hakios_p124_irq[8][1020],hakios_p124_vtimer[8];
volatile uint64_t hakios_p124_wfi_hist[8][5];
volatile uint64_t hakios_p124_wfi_bounds[4];
#include "hakios_p125_impl.h"
#include "hakios_p1588_impl.h"
#include <arm64/hakios.p1605_psci3b2.h>
struct hakios_p1605_3b2_state hakios_p1605_3b2;
static int8_t p1605_cpu_to_slot[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
struct hakios_p1605_resume_trace hakios_p1605_resume_trace = {0};
extern unsigned int LowResetVectorBase;
extern uintptr_t resume_idle_cpu;
#if defined(GENERIC_PSCI_SMP)
extern void hakios_p1605_fault_clear(void);
#endif
void hakios_p1605_get_vectors(uint64_t *low_reset_pa, uint64_t *resume_pa);
bool hakios_p1605_tramp_init(uint64_t target_pa, uint64_t reserved_pa, uint64_t reserved_end,
    uint64_t *tramp_pa_out, uint32_t *tramp_src_out);
void hakios_p1605_tramp_snapshot(uint32_t slot, struct hakios_p1605_tramp_data *out);
void hakios_p1605_core_on(uint32_t slot);
void hakios_p1605_trace_c_stage(uint32_t phys_id, uint32_t stage);
void hakios_p1605_trace_snapshot(struct hakios_p1605_resume_trace *out, bool disarm);
void
hakios_p1605_get_vectors(uint64_t *low_reset_pa, uint64_t *resume_pa)
{
	if (low_reset_pa) *low_reset_pa = (uint64_t)ml_static_vtop((vm_offset_t)&LowResetVectorBase);
	if (resume_pa) *resume_pa = (uint64_t)ml_static_vtop((vm_offset_t)&resume_idle_cpu);
}
bool
hakios_p1605_tramp_init(uint64_t target_pa, uint64_t reserved_pa, uint64_t reserved_end,
    uint64_t *tramp_pa_out, uint32_t *tramp_src_out)
{
	if (target_pa == 0ull || (target_pa & 0xfffu) != 0ull) {
		hakios_p1605_3b2.tramp_err = 1u;
		return false;
	}
	if (hakios_p1605_3b2.tramp_va != 0 && p1605_tramp_pa_valid(hakios_p1605_3b2.entry_pa)) {
		if (tramp_pa_out) *tramp_pa_out = hakios_p1605_3b2.entry_pa;
		if (tramp_src_out) *tramp_src_out = hakios_p1605_3b2.tramp_src;
		return true;
	}
	vm_offset_t va = 0;
	uint64_t pa = 0;
	uint32_t src = 0;
	ppnum_t max_pnum = (ppnum_t)((0x100000000ull >> PAGE_SHIFT) - 1u);
	if (kmem_alloc_contig(kernel_map, &va, PAGE_SIZE, PAGE_MASK, max_pnum, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_OSFMK) == KERN_SUCCESS) {
		pa = (uint64_t)kvtophys(va);
		if (p1605_tramp_pa_valid(pa)) {
			src = 1u;
		} else {
			kmem_free(kernel_map, va, PAGE_SIZE);
			va = 0;
			pa = 0;
		}
	}
	if (src == 0u) {
		/* Fail closed unless caller passed the compile-time-locked
		 * EXYNOS9810_MEM_PSCI_TRAMP slot from hakios.exynos9810_mem.h. */
		if (!p1605_tramp_reserved_valid(reserved_pa, reserved_end)) {
			hakios_p1605_3b2.tramp_err = 5u;
			return false;
		}
		va = ml_io_map_wcomb((vm_offset_t)reserved_pa, 0x1000u);
		if (va != 0) {
			pa = reserved_pa;
			src = 2u;
		}
	}
	if (va == 0 || !p1605_tramp_pa_valid(pa)) {
		hakios_p1605_3b2.tramp_err = 2u;
		return false;
	}
	uint32_t insns[P1605_TRAMP_INSN_COUNT];
	if (!p1605_build_trampoline(insns, target_pa)) {
		if (src == 1u)
			kmem_free(kernel_map, va, PAGE_SIZE);
		hakios_p1605_3b2.tramp_err = 3u;
		return false;
	}
	volatile uint32_t *code = (volatile uint32_t *)va;
	for (uint32_t i = 0; i < 96u; i++) /* 0x00..0x17f covers code + 4x64B slots */
		code[i] = 0u;
	for (uint32_t i = 0; i < P1605_TRAMP_INSN_COUNT; i++)
		code[i] = insns[i];
	for (uint32_t s = 0; s < P1605_BIG_CORES; s++) {
		volatile struct hakios_p1605_tramp_data *td =
		    (volatile struct hakios_p1605_tramp_data *)(va + P1605_TRAMP_DATA_OFF + s * P1605_TRAMP_SLOT_STRIDE);
		td->magic = P1605_TRAMP_MAGIC;
		td->hits = 0ull;
		td->current_el = 0ull;
		td->mpidr = 0ull;
		td->sctlr = 0ull;
		td->x0_in = 0ull;
		td->rsv0 = 0ull;
		td->rsv1 = 0ull;
	}
	if (src == 1u)
		FlushPoC_DcacheRegion(va, 0x1000u);
	__builtin_arm_dsb(DSB_SY);
	__builtin_arm_isb(ISB_SY);
	/* Verify real writable DRAM readback on code + all 4 telemetry slots */
	bool ok = (code[0] == insns[0] &&
	    code[P1605_TRAMP_INSN_COUNT - 1u] == insns[P1605_TRAMP_INSN_COUNT - 1u]);
	for (uint32_t s = 0; s < P1605_BIG_CORES && ok; s++) {
		volatile const struct hakios_p1605_tramp_data *td =
		    (volatile const struct hakios_p1605_tramp_data *)(va + P1605_TRAMP_DATA_OFF + s * P1605_TRAMP_SLOT_STRIDE);
		if (td->magic != P1605_TRAMP_MAGIC)
			ok = false;
	}
	if (!ok) {
		if (src == 1u)
			kmem_free(kernel_map, va, PAGE_SIZE);
		hakios_p1605_3b2.tramp_err = 4u;
		return false;
	}
	hakios_p1605_3b2.tramp_va = (uintptr_t)va;
	hakios_p1605_3b2.tramp_src = src;
	hakios_p1605_3b2.tramp_target_pa = target_pa;
	if (tramp_pa_out) *tramp_pa_out = pa;
	if (tramp_src_out) *tramp_src_out = src;
	return true;
}
static inline bool
p1605_tramp_intact(uint32_t slot)
{
	uintptr_t va = hakios_p1605_3b2.tramp_va;
	if (va == 0 || slot >= P1605_BIG_CORES)
		return false;
	volatile const uint32_t *code = (volatile const uint32_t *)va;
	volatile const struct hakios_p1605_tramp_data *td =
	    (volatile const struct hakios_p1605_tramp_data *)(va + P1605_TRAMP_DATA_OFF + slot * P1605_TRAMP_SLOT_STRIDE);
	return code[0] == 0xd53800abu &&
	    code[P1605_TRAMP_INSN_COUNT - 1u] == 0xd61f0200u &&
	    td->magic == P1605_TRAMP_MAGIC;
}
void
hakios_p1605_tramp_snapshot(uint32_t slot, struct hakios_p1605_tramp_data *out)
{
	if (out == NULL)
		return;
	bzero(out, sizeof(*out));
	if (slot >= P1605_BIG_CORES)
		return;
	uintptr_t tva = hakios_p1605_3b2.tramp_va;
	if (tva == 0)
		return;
	uintptr_t off = P1605_TRAMP_DATA_OFF + slot * P1605_TRAMP_SLOT_STRIDE;
	if (hakios_p1605_3b2.tramp_src == 1u)
		FlushPoC_DcacheRegion((vm_offset_t)(tva + off), sizeof(*out));
	__builtin_arm_dsb(DSB_SY);
	volatile const struct hakios_p1605_tramp_data *td =
	    (volatile const struct hakios_p1605_tramp_data *)(tva + off);
	out->magic = td->magic;
	out->hits = td->hits;
	out->current_el = td->current_el;
	out->mpidr = td->mpidr;
	out->sctlr = td->sctlr;
	out->x0_in = td->x0_in;
}
void
hakios_p1605_trace_c_stage(uint32_t phys_id, uint32_t stage)
{
	if (phys_id != P1605_TARGET_BIG3_PHYS || stage == 0u || stage > 7u)
		return;
	if (__atomic_load_n(&hakios_p1605_resume_trace.armed, __ATOMIC_ACQUIRE) == 0u)
		return;
	__atomic_fetch_or(&hakios_p1605_resume_trace.stage_mask, (1u << stage), __ATOMIC_RELEASE);
	__atomic_store_n(&hakios_p1605_resume_trace.last_stage, stage, __ATOMIC_RELEASE);
	if (stage == P1605_STAGE_ARM_INIT_IDLE) {
		uint64_t cur_sp = 0;
		__asm__ volatile ("mov %0, sp" : "=r" (cur_sp));
		hakios_p1605_resume_trace.sp_el1_entry = cur_sp;
	}
	__builtin_arm_dmb(DMB_SY);
}
void
hakios_p1605_trace_snapshot(struct hakios_p1605_resume_trace *out, bool disarm)
{
	FlushPoC_DcacheRegion((vm_offset_t)&hakios_p1605_resume_trace, sizeof(hakios_p1605_resume_trace));
	__builtin_arm_dsb(DSB_SY);
	if (out != NULL) {
		*out = hakios_p1605_resume_trace;
	}
	if (disarm) {
		__atomic_store_n(&hakios_p1605_resume_trace.armed, 0u, __ATOMIC_RELEASE);
		FlushPoC_DcacheRegion((vm_offset_t)&hakios_p1605_resume_trace, sizeof(hakios_p1605_resume_trace));
		__builtin_arm_dsb(DSB_SY);
	}
}
static inline boolean_t
p1605_bridge_lock_irqsave(void)
{
	boolean_t istate = ml_set_interrupts_enabled(FALSE);
	while (__atomic_exchange_n(&hakios_p1605_3b2.bridge_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
		__asm__ volatile("yield" ::: "memory");
	}
	return istate;
}
static inline void
p1605_bridge_unlock_irqrestore(boolean_t istate)
{
	__atomic_store_n(&hakios_p1605_3b2.bridge_lock, 0u, __ATOMIC_RELEASE);
	ml_set_interrupts_enabled(istate);
}
static inline void
p1605_core_off(uint32_t slot)
{
	if (slot >= P1605_BIG_CORES) return;
	uintptr_t pmu0 = hakios_p1605_3b2.pmu_base_va;
	uintptr_t bid = hakios_p1605_3b2.intr_bid_va;
	uintptr_t evt = hakios_p1605_3b2.pmu_evt_va;
	if (pmu0 == 0 || bid == 0 || evt == 0) return;
	uint32_t bit = p1605_big_slot_bit(slot);
	struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[slot];
	__atomic_store_n(&cs->wake_bridge_active, 1u, __ATOMIC_RELEASE);
	/* Step (a): Samsung pmucal_powermode_hint(CPU_INFORM_C2) for BIG slot 0..3 */
	volatile uint32_t *ci = (volatile uint32_t *)(pmu0 + p1605_big_slot_cpu_inform_off(slot));
	uint32_t ci_cur = *ci;
	if (p1605_reg_needs_write(ci_cur, P1605_CPU_INFORM_C2))
		*ci = P1605_CPU_INFORM_C2;
	__builtin_arm_dsb(DSB_SY);
	/* Step (b): Spinlock-protected shared wake-bridge RMW (core10..13_off) */
	boolean_t istate = p1605_bridge_lock_irqsave();
	volatile uint32_t *g2_en = (volatile uint32_t *)(bid + P1605_GRP2_ENABLE_OFF);
	volatile uint32_t *g1_up = (volatile uint32_t *)(bid + P1605_GRP1_UPEND_OFF);
	volatile uint32_t *g1_cl = (volatile uint32_t *)(bid + P1605_GRP1_CLEAR_OFF);
	volatile uint32_t *pe_en = (volatile uint32_t *)(evt + P1605_PMU_EVT_GRP2_OFF);
	uint32_t g2_cur = *g2_en;
	uint32_t g2_want = g2_cur | bit;
	if (p1605_reg_needs_write(g2_cur, g2_want))
		*g2_en = g2_want;
	if ((*g1_up & bit) != 0u)
		*g1_cl = bit;
	uint32_t pe_cur = *pe_en;
	uint32_t pe_want = pe_cur | bit;
	if (p1605_reg_needs_write(pe_cur, pe_want))
		*pe_en = pe_want;
	__builtin_arm_dsb(DSB_SY);
	p1605_bridge_unlock_irqrestore(istate);
}
void
hakios_p1605_core_on(uint32_t slot)
{
	if (slot >= P1605_BIG_CORES) return;
	uintptr_t pmu0 = hakios_p1605_3b2.pmu_base_va;
	uintptr_t bid = hakios_p1605_3b2.intr_bid_va;
	uintptr_t evt = hakios_p1605_3b2.pmu_evt_va;
	if (pmu0 == 0 || bid == 0 || evt == 0) return;
	struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[slot];
	if (__atomic_exchange_n(&cs->wake_bridge_active, 0u, __ATOMIC_ACQ_REL) == 0u)
		return;
	uint32_t bit = p1605_big_slot_bit(slot);
	/* Step (a): Restore exact saved CPU_INFORM[4+slot] value */
	volatile uint32_t *ci = (volatile uint32_t *)(pmu0 + p1605_big_slot_cpu_inform_off(slot));
	uint32_t ci_cur = *ci;
	uint32_t ci_want = cs->cpu_inform_before;
	if (p1605_reg_needs_write(ci_cur, ci_want))
		*ci = ci_want;
	/* Step (b): Spinlock-protected shared wake-bridge bit restore (core10..13_on) */
	boolean_t istate = p1605_bridge_lock_irqsave();
	volatile uint32_t *g2_en = (volatile uint32_t *)(bid + P1605_GRP2_ENABLE_OFF);
	volatile uint32_t *g2_up = (volatile uint32_t *)(bid + P1605_GRP2_UPEND_OFF);
	volatile uint32_t *g2_cl = (volatile uint32_t *)(bid + P1605_GRP2_CLEAR_OFF);
	volatile uint32_t *pe_en = (volatile uint32_t *)(evt + P1605_PMU_EVT_GRP2_OFF);
	uint32_t g2_cur = *g2_en;
	uint32_t g2_want = p1605_restore_bit(g2_cur, hakios_p1605_3b2.bid_en_before, bit);
	if (p1605_reg_needs_write(g2_cur, g2_want))
		*g2_en = g2_want;
	if ((*g2_up & bit) != 0u)
		*g2_cl = bit;
	uint32_t pe_cur = *pe_en;
	uint32_t pe_want = p1605_restore_bit(pe_cur, hakios_p1605_3b2.pmu_evt_before, bit);
	if (p1605_reg_needs_write(pe_cur, pe_want))
		*pe_en = pe_want;
	__builtin_arm_dsb(DSB_SY);
	cs->cpu_inform_after = *ci;
	hakios_p1605_3b2.bid_en_after = *g2_en;
	hakios_p1605_3b2.pmu_evt_after = *pe_en;
	p1605_bridge_unlock_irqrestore(istate);
}
static inline void
p1605_gicv2_cpu_resume(uint32_t slot)
{
	if (slot >= P1605_BIG_CORES) return;
	uintptr_t gicd = hakios_p1605_3b2.gicd_va;
	uintptr_t gicc = hakios_p1605_3b2.gicc_va;
	if (gicd == 0 || gicc == 0) return;
	struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[slot];
	if (cs->gic_saved) {
		for (uint32_t i = 0; i < 8u; i++)
			*(volatile uint32_t *)(gicd + P1605_GICD_IPRIORITYR_OFF + i * 4u) = cs->gic_iprio[i];
	} else {
		*(volatile uint8_t *)(gicd + P1605_GICD_IPRIORITYR_OFF + P1605_GIC_SGI_SIGNAL) = P1605_GIC_PRIORITY_DEF;
		*(volatile uint8_t *)(gicd + P1605_GICD_IPRIORITYR_OFF + P1605_GIC_SGI_STOP) = P1605_GIC_PRIORITY_DEF;
		*(volatile uint8_t *)(gicd + P1605_GICD_IPRIORITYR_OFF + P1605_GIC_INTID_VTIMER) = P1605_GIC_PRIORITY_DEF;
	}
	uint32_t isen = (cs->gic_saved ? cs->gic_isen0 : 0u) |
	    (1u << P1605_GIC_SGI_SIGNAL) | (1u << P1605_GIC_SGI_STOP) | (1u << P1605_GIC_INTID_VTIMER);
	*(volatile uint32_t *)(gicd + P1605_GICD_ISENABLER0_OFF) = isen;
	uint32_t dctlr = *(volatile uint32_t *)(gicd + P1605_GICD_CTLR_OFF);
	if (!(dctlr & 1u))
		*(volatile uint32_t *)(gicd + P1605_GICD_CTLR_OFF) = dctlr | 1u;
	*(volatile uint32_t *)(gicc + P1605_GICC_APR0_OFF) = 0u;
	*(volatile uint32_t *)(gicc + P1605_GICC_PMR_OFF) =
	    (cs->gic_saved && cs->gicc_pmr != 0u) ? cs->gicc_pmr : 0xf0u;
	*(volatile uint32_t *)(gicc + P1605_GICC_BPR_OFF) =
	    cs->gic_saved ? cs->gicc_bpr : 0u;
	uint32_t cctlr = *(volatile uint32_t *)(gicc + P1605_GICC_CTLR_OFF);
	*(volatile uint32_t *)(gicc + P1605_GICC_CTLR_OFF) = (cctlr & ((1u << 5) | (1u << 6))) | 1u;
	__builtin_arm_dsb(DSB_SY);
}
#if defined(GENERIC_PSCI_SMP)
extern uint32_t psci_smp_hvc;
static int32_t
p1605_c2_smc(uint32_t state, uint64_t entry_pa)
{
	if (!p1605_c2_state_allowed(state) || !p1605_tramp_pa_valid(entry_pa))
		return -2;
	register uint64_t x0 __asm__("x0") = (uint64_t)P1605_PSCI_CPU_SUSPEND64;
	register uint64_t x1 __asm__("x1") = (uint64_t)state;
	register uint64_t x2 __asm__("x2") = entry_pa;
	register uint64_t x3 __asm__("x3") = 0;
	if (psci_smp_hvc) {
		__asm__ volatile ("hvc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
		    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	} else {
		__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3) : :
		    "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	}
	return (int32_t)x0;
}
#endif
/* P12.4.1: classify actual software timer service and deadline requests.
 * Overlapping reasons are counted independently; no callback/deadline changes.
 * 0 calls, 1 idle, 2 queue, 3 running, 4 none, 5 before rtcPop,
 * 6 setPop, 7 requested overdue, 8..12 programmed duration bins. */
volatile uint64_t hakios_p1241_timer[8][13];
void hakios_p1241_timer_observe(unsigned cpu,unsigned reasons);
void hakios_p1241_pop_observe(unsigned cpu,uint64_t deadline,uint64_t now,unsigned ticks);
void
hakios_p1241_timer_observe(unsigned cpu,unsigned reasons)
{
    if(!__atomic_load_n(&hakios_p12_wfi_probe_enable,__ATOMIC_RELAXED) || cpu>=8)return;
    __atomic_fetch_add(&hakios_p1241_timer[cpu][0],1,__ATOMIC_RELAXED);
    for(unsigned i=0;i<3;i++)
        if(reasons&(1u<<i))__atomic_fetch_add(&hakios_p1241_timer[cpu][1+i],1,__ATOMIC_RELAXED);
    if(!(reasons&7u))__atomic_fetch_add(&hakios_p1241_timer[cpu][4],1,__ATOMIC_RELAXED);
    if(reasons&8u)__atomic_fetch_add(&hakios_p1241_timer[cpu][5],1,__ATOMIC_RELAXED);
}
void
hakios_p1241_pop_observe(unsigned cpu,uint64_t deadline,uint64_t now,unsigned ticks)
{
    if(!__atomic_load_n(&hakios_p12_wfi_probe_enable,__ATOMIC_RELAXED) || cpu>=8)return;
    __atomic_fetch_add(&hakios_p1241_timer[cpu][6],1,__ATOMIC_RELAXED);
    if(deadline<=now)__atomic_fetch_add(&hakios_p1241_timer[cpu][7],1,__ATOMIC_RELAXED);
    unsigned b=0;
    while(b<4 && (uint64_t)ticks>=__atomic_load_n(&hakios_p124_wfi_bounds[b],__ATOMIC_RELAXED))b++;
    __atomic_fetch_add(&hakios_p1241_timer[cpu][8+b],1,__ATOMIC_RELAXED);
}
void hakios_p124_irq_observe(int cpu,uint32_t intid,bool timer);
void
hakios_p124_irq_observe(int cpu,uint32_t intid,bool timer)
{
#if defined(GENERIC_PSCI_SMP)
    if (cpu >= 0 && cpu < 8) {
        int8_t p1605_s = __atomic_load_n(&p1605_cpu_to_slot[cpu], __ATOMIC_ACQUIRE);
        if (p1605_s >= 0 && p1605_s < (int8_t)P1605_BIG_CORES) {
            struct hakios_p1605_core_state *p1605_cs = &hakios_p1605_3b2.cores[(uint32_t)p1605_s];
            if (__atomic_load_n(&p1605_cs->wake_irq_pending, __ATOMIC_ACQUIRE) != 0u &&
                __atomic_exchange_n(&p1605_cs->wake_irq_pending, 0u, __ATOMIC_ACQ_REL) != 0u)
                p1605_record_wake_irq(p1605_cs, intid);
        }
    }
#endif
    if(cpu>=0 && cpu<8 && intid<1020 && hakios_p125_active()){
        if(timer)hakios_p125_inc((unsigned)cpu,P125_IRQ27,1);
        if(hakios_p127_mode() || (__atomic_load_n(&hakios_p12753_observe,__ATOMIC_ACQUIRE) && hakios_p125_active()))__atomic_fetch_add(&hakios_p127_irq[cpu][intid<16?0:intid<32?1:2],1,__ATOMIC_RELAXED);
    }
    if(!__atomic_load_n(&hakios_p12_wfi_probe_enable,__ATOMIC_RELAXED) ||
        cpu<0 || cpu>=8 || intid>=1020)return;
    __atomic_fetch_add(&hakios_p124_irq[cpu][intid],1,__ATOMIC_RELAXED);
    if(timer)__atomic_fetch_add(&hakios_p124_vtimer[cpu],1,__ATOMIC_RELAXED);
}

#if WITH_CLASSIC_S2R
void sleep_token_buffer_init(void);
#endif

extern uintptr_t resume_idle_cpu;
extern uintptr_t start_cpu;
vm_address_t   start_cpu_paddr;

#if __ARM_KERNEL_PROTECT__
extern void exc_vectors_table;
#endif /* __ARM_KERNEL_PROTECT__ */

#if APPLEVIRTUALPLATFORM
extern void __attribute__((noreturn)) arm64_prepare_for_sleep(boolean_t deep_sleep, unsigned int cpu, uint64_t entry_pa);
#else
extern void __attribute__((noreturn)) arm64_prepare_for_sleep(boolean_t deep_sleep);
#endif
extern void arm64_force_wfi_clock_gate(void);
#if defined(APPLETYPHOON)
// <rdar://problem/15827409>
extern void typhoon_prepare_for_wfi(void);
extern void typhoon_return_from_wfi(void);
#endif

#if HAS_RETENTION_STATE
extern void arm64_retention_wfi(void);
#endif

sysreg_restore_t sysreg_restore __attribute__((section("__DATA, __const"))) = {
	.tcr_el1 = TCR_EL1_BOOT,
};

// wfi - wfi mode
//  0 : disabled
//  1 : normal
//  2 : overhead simulation (delay & flags)
TUNABLE(unsigned int, wfi, "wfi", 1);
#if DEVELOPMENT || DEBUG

// wfi_flags
//  1 << 0 : flush L1s
//  1 << 1 : flush TLBs
static int wfi_flags = 0;

// wfi_delay - delay ticks after wfi exit
static uint64_t wfi_delay = 0;

#endif /* DEVELOPMENT || DEBUG */

#define CPUPM_IDLE_WFE 0x5310300
#define CPUPM_IDLE_TIMER_WFE 0x5310304

/* When recommended, issue WFE with [FI]IRQ unmasked in the idle
 * loop. The default.
 */
uint32_t idle_proximate_io_wfe_unmasked = 1;
#if DEVELOPMENT || DEBUG
uint32_t idle_proximate_timer_wfe = 1;
uint32_t idle_proximate_io_wfe_masked = 0;
#else
/* Issue WFE in lieu of WFI when awaiting a proximate timer. */
static uint32_t idle_proximate_timer_wfe = 1;
/* When recommended, issue WFE with [FI]IRQ masked in the idle loop.
 * Non-default, retained for experimentation.
 */
static uint32_t idle_proximate_io_wfe_masked = 0;
#endif

#if __ARM_GLOBAL_SLEEP_BIT__
volatile boolean_t arm64_stall_sleep = TRUE;
#endif

#if WITH_CLASSIC_S2R
/*
 * These must be aligned to avoid issues with calling bcopy_phys on them before
 * we are done with pmap initialization.
 */
static const uint8_t __attribute__ ((aligned(8))) suspend_signature[] = {'X', 'S', 'O', 'M', 'P', 'S', 'U', 'S'};
static const uint8_t __attribute__ ((aligned(8))) running_signature[] = {'X', 'S', 'O', 'M', 'N', 'N', 'U', 'R'};
#endif

#if WITH_CLASSIC_S2R
static vm_offset_t sleepTokenBuffer = (vm_offset_t)NULL;
#endif
static boolean_t coresight_debug_enabled = FALSE;

#if defined(CONFIG_XNUPOST)
void arm64_ipi_test_callback(void *);
void arm64_immediate_ipi_test_callback(void *);

void
arm64_ipi_test_callback(void *parm)
{
	volatile uint64_t *ipi_test_data = parm;
	cpu_data_t *cpu_data;

	cpu_data = getCpuDatap();

	*ipi_test_data = cpu_data->cpu_number;
}

void
arm64_immediate_ipi_test_callback(void *parm)
{
	volatile uint64_t *ipi_test_data = parm;
	cpu_data_t *cpu_data;

	cpu_data = getCpuDatap();

	*ipi_test_data = cpu_data->cpu_number + MAX_CPUS;
}

uint64_t arm64_ipi_test_data[MAX_CPUS * 2];

MACHINE_TIMEOUT(arm64_ipi_test_timeout, "arm64-ipi-test", 100, MACHINE_TIMEOUT_UNIT_MSEC, NULL);

void
arm64_ipi_test()
{
	volatile uint64_t *ipi_test_data, *immediate_ipi_test_data;
	uint64_t timeout_ms = os_atomic_load(&arm64_ipi_test_timeout, relaxed);
	uint64_t then, now, delta;
	int current_cpu_number = getCpuDatap()->cpu_number;

	/*
	 * probably the only way to have this on most systems is with the
	 * cpus=1 boot-arg, but nonetheless, if we only have 1 CPU active,
	 * IPI is not available
	 */
	if (real_ncpus == 1) {
		return;
	}

	const unsigned int max_cpu_id = ml_get_max_cpu_number();
	for (unsigned int i = 0; i <= max_cpu_id; ++i) {
		ipi_test_data = &arm64_ipi_test_data[i];
		immediate_ipi_test_data = &arm64_ipi_test_data[i + MAX_CPUS];
		*ipi_test_data = ~i;
		kern_return_t error = cpu_xcall((int)i, (void *)arm64_ipi_test_callback, (void *)(uintptr_t)ipi_test_data);
		if (error != KERN_SUCCESS) {
			panic("CPU %d was unable to IPI CPU %u: error %d", current_cpu_number, i, error);
		}

		while ((error = cpu_immediate_xcall((int)i, (void *)arm64_immediate_ipi_test_callback,
		    (void *)(uintptr_t)immediate_ipi_test_data)) == KERN_ALREADY_WAITING) {
			now = mach_absolute_time();
			absolutetime_to_nanoseconds(now - then, &delta);
			if ((delta / NSEC_PER_MSEC) > timeout_ms) {
				panic("CPU %d was unable to immediate-IPI CPU %u within %lldms", current_cpu_number, i, timeout_ms);
			}
		}

		if (error != KERN_SUCCESS) {
			panic("CPU %d was unable to immediate-IPI CPU %u: error %d", current_cpu_number, i, error);
		}

		then = mach_absolute_time();

		while ((*ipi_test_data != i) || (*immediate_ipi_test_data != (i + MAX_CPUS))) {
			now = mach_absolute_time();
			absolutetime_to_nanoseconds(now - then, &delta);
			if ((delta / NSEC_PER_MSEC) > timeout_ms) {
				panic("CPU %d tried to IPI CPU %d but didn't get correct responses within %lldms, responses: %llx, %llx",
				    current_cpu_number, i, timeout_ms, *ipi_test_data, *immediate_ipi_test_data);
			}
		}
	}
}
#endif /* defined(CONFIG_XNUPOST) */

static void
configure_coresight_registers(cpu_data_t *cdp)
{
	int             i;

	assert(cdp);
	vm_offset_t     coresight_regs = ml_get_topology_info()->cpus[cdp->cpu_number].coresight_regs;

	/*
	 * ARMv8 coresight registers are optional. If the device tree did not
	 * provide either cpu_regmap_paddr (from the legacy "reg-private" EDT property)
	 * or coresight_regs (from the new "coresight-reg" property), assume that
	 * coresight registers are not supported.
	 */
	if (cdp->cpu_regmap_paddr || coresight_regs) {
		for (i = 0; i < CORESIGHT_REGIONS; ++i) {
			if (i == CORESIGHT_CTI) {
				continue;
			}
			/* Skip debug-only registers on production chips */
			if (((i == CORESIGHT_ED) || (i == CORESIGHT_UTT)) && !coresight_debug_enabled) {
				continue;
			}

			if (!cdp->coresight_base[i]) {
				if (coresight_regs) {
					cdp->coresight_base[i] = coresight_regs + CORESIGHT_OFFSET(i);
				} else {
					uint64_t addr = cdp->cpu_regmap_paddr + CORESIGHT_OFFSET(i);
					cdp->coresight_base[i] = (vm_offset_t)ml_io_map(addr, CORESIGHT_SIZE);
				}
			}
			/* Unlock EDLAR, CTILAR, PMLAR */
			if (i != CORESIGHT_UTT) {
				*(volatile uint32_t *)(cdp->coresight_base[i] + ARM_DEBUG_OFFSET_DBGLAR) = ARM_DBG_LOCK_ACCESS_KEY;
			}
		}
	}
}


/*
 *	Routine:	cpu_bootstrap
 *	Function:
 */
void
cpu_bootstrap(void)
{
}

/*
 *	Routine:	cpu_sleep
 *	Function:
 */
void
cpu_sleep(void)
{
	cpu_data_t     *cpu_data_ptr = getCpuDatap();

	cpu_data_ptr->cpu_active_thread = current_thread();
	cpu_data_ptr->cpu_reset_handler = (uintptr_t) start_cpu_paddr;
	cpu_data_ptr->cpu_flags |= SleepState;

	if (cpu_data_ptr->cpu_user_debug != NULL) {
		arm_debug_set(NULL);
	}

#if KPC
	kpc_idle();
#endif /* KPC */
#if MONOTONIC
	mt_cpu_down(cpu_data_ptr);
#endif /* MONOTONIC */
#if KPERF
	kptimer_stop_curcpu();
#endif /* KPERF */

	CleanPoC_Dcache();

#if USE_APPLEARMSMP
	if (ml_is_quiescing()) {
		PE_cpu_machine_quiesce(cpu_data_ptr->cpu_id);
	} else {
		bool deep_sleep = PE_cpu_down(cpu_data_ptr->cpu_id);
		cpu_data_ptr->cpu_sleep_token = ARM_CPU_ON_SLEEP_PATH;
		// hang CPU on spurious wakeup
		cpu_data_ptr->cpu_reset_handler = (uintptr_t)0;
		__builtin_arm_dsb(DSB_ISH);
		CleanPoU_Dcache();
#if APPLEVIRTUALPLATFORM
		arm64_prepare_for_sleep(deep_sleep, cpu_data_ptr->cpu_number, ml_vtophys((vm_offset_t)&LowResetVectorBase));
#else
		arm64_prepare_for_sleep(deep_sleep);
#endif
	}
#else
#if defined(GENERIC_PSCI_SMP)
	/*
	 * Scion (patch 1517): processor_exit() (sleep_cores=, GenericARMPE.cpp) waits in cpu_exit_wait() for this token,
	 * which only the Apple path above sets. The caches are clean; what is left is the firmware's CPU_OFF
	 * (PE_cpu_machine_quiesce() -> GenericARMCPU::quiesceCPU() -> psci_smp_cpu_off()), which cleans this core's own.
	 * A start of this core waits for the firmware to say it is off (psci_smp_start_cpu()).
	 */
	cpu_data_ptr->cpu_sleep_token = ARM_CPU_ON_SLEEP_PATH;
	__builtin_arm_dsb(DSB_ISH);
#endif
	PE_cpu_machine_quiesce(cpu_data_ptr->cpu_id);
#endif
	/*NOTREACHED*/
}

/*
 *	Routine:	cpu_interrupt_is_pending
 *	Function:	Returns a bool signifying a non-zero ISR_EL1,
 *			indicating a pending IRQ, FIQ or external abort.
 */

bool
cpu_interrupt_is_pending(void)
{
	uint64_t isr_value;
	isr_value = __builtin_arm_rsr64("ISR_EL1");
	return isr_value != 0;
}

static bool
cpu_proximate_timer(void)
{
	return !SetIdlePop();
}

#ifdef ARM64_BOARD_CONFIG_T6000
int wfe_allowed = 0;
#else
int wfe_allowed = 1;
#endif /* ARM64_BOARD_CONFIG_T6000 */

#if DEVELOPMENT || DEBUG
#define WFE_STAT(x)     \
	do {            \
	        (x);    \
	} while(0)
#else
#define WFE_STAT(x)     do {} while(0)
#endif /* DEVELOPMENT || DEBUG */

bool
wfe_to_deadline_or_interrupt(uint32_t cid, uint64_t wfe_deadline, cpu_data_t *cdp, bool unmask)
{
	bool ipending = false;
	uint64_t irqc = 0, nirqc = 0;

	/* The ARMv8 architecture permits a processor dwelling in WFE
	 * with F/IRQ masked to ignore a pending interrupt, i.e.
	 * not classify it as an 'event'. This is potentially
	 * problematic with AICv2's IRQ distribution model, as
	 * a transient interrupt masked interval can cause an SIQ
	 * query rejection, possibly routing the interrupt to
	 * another core/cluster in a powergated state.
	 * Hence, optionally unmask IRQs+FIQs across WFE.
	 */
	if (unmask) {
		/* Latch SW IRQ+FIQ counter prior to unmasking
		 * interrupts.
		 */
		irqc = nirqc = os_atomic_load(&cdp->cpu_stat.irq_ex_cnt_wake, relaxed);
		/* Unmask IRQ+FIQ. Mirrors mask used by machine_idle()
		 * with ASYNCF omission. Consider that this could
		 * delay recognition of an async abort, including
		 * those triggered by ISRs
		 */
		__builtin_arm_wsr("DAIFClr", (DAIFSC_IRQF | DAIFSC_FIQF));
	}

	while ((ipending = (cpu_interrupt_is_pending())) == false) {
		if (unmask) {
			/* If WFE was issued with IRQs unmasked, an
			 * interrupt may have been processed.
			 * Consult the SW IRQ counter to determine
			 * whether the 'idle loop' must be
			 * re-evaluated.
			 */
			nirqc = os_atomic_load(&cdp->cpu_stat.irq_ex_cnt_wake, relaxed);
			if (nirqc != irqc) {
				break;
			}
		}

		if (__probable(wfe_allowed)) {
			/*
			 * If IRQs are unmasked, there's a small window
			 * where an 'extra' WFE may be issued after
			 * the consultation of the SW interrupt counter
			 * and new interrupt arrival. Hence this WFE
			 * relies on the [FI]RQ interrupt handler
			 * epilogue issuing a 'SEVL', to post an
			 * event which causes the next WFE on the same
			 * PE to retire immediately.
			 */

			__builtin_arm_wfe();
		}

		WFE_STAT(cdp->wfe_count++);
		if (wfe_deadline != ~0ULL) {
			WFE_STAT(cdp->wfe_deadline_checks++);
			/* Check if the WFE recommendation has expired.
			 * We do not recompute the deadline here.
			 */
			if ((ml_cluster_wfe_timeout(cid) == 0) ||
			    mach_absolute_time() >= wfe_deadline) {
				WFE_STAT(cdp->wfe_terminations++);
				break;
			}
		}
	}

	if (unmask) {
		/* Re-mask IRQ+FIQ
		 * Mirrors mask used by machine_idle(), with ASYNCF
		 * omission
		 */
		__builtin_arm_wsr64("DAIFSet", (DAIFSC_IRQF | DAIFSC_FIQF));
		/* Refetch SW interrupt counter with IRQs masked
		 * It is important that this routine accurately flags
		 * any observed interrupts via its return value,
		 * inaccuracy may lead to an erroneous WFI fallback.
		 */
		nirqc = os_atomic_load(&cdp->cpu_stat.irq_ex_cnt_wake, relaxed);
	}

	return ipending || (nirqc != irqc);
}

/*
 *	Routine:	cpu_idle
 *	Function:
 */
void __attribute__((noreturn))
cpu_idle(void)
{
	cpu_data_t     *cpu_data_ptr = getCpuDatap();
	uint64_t        new_idle_timeout_ticks = 0x0ULL, lastPop;
	bool idle_disallowed = false;
	const bool p12_probe = __atomic_load_n(&hakios_p12_wfi_probe_enable, __ATOMIC_RELAXED) != 0;
	const bool p127_probe = (hakios_p127_mode() || __atomic_load_n(&hakios_p12753_observe,__ATOMIC_ACQUIRE)) && hakios_p125_active();
	const uint64_t p127_start = p127_probe?__atomic_load_n(&hakios_p125_start,__ATOMIC_ACQUIRE):0;
	const unsigned p12_id = (unsigned)cpu_data_ptr->cpu_number; /* cpu_id is an opaque PE object, not an index */
	if (p12_probe) {
		if (p12_id < 8) {
			__atomic_fetch_add(&hakios_p12_idle_enter[p12_id], 1, __ATOMIC_RELAXED);
            if(!__atomic_load_n(&hakios_p124_phys_valid[p12_id],__ATOMIC_RELAXED)){
                __atomic_store_n(&hakios_p124_phys[p12_id],cpu_data_ptr->cpu_phys_id,__ATOMIC_RELAXED);
                __atomic_store_n(&hakios_p124_phys_valid[p12_id],1,__ATOMIC_RELEASE);
            }
		} else {
			__atomic_fetch_add(&hakios_p12_idle_unmapped, 1, __ATOMIC_RELAXED);
			__atomic_store_n(&hakios_p12_idle_last_unknown, p12_id, __ATOMIC_RELAXED);
		}
	}

	if (__improbable((!idle_enable))) {
		idle_disallowed = true;
	} else if (__improbable(cpu_data_ptr->cpu_signal & SIGPdisabled)) {
		idle_disallowed = true;
	}

	if (__improbable(idle_disallowed)) {
		if (p12_probe && p12_id < 8)
			__atomic_fetch_add(&hakios_p12_idle_denied[p12_id], 1, __ATOMIC_RELAXED);
		Idle_load_context();
	}

	bool ipending = false;
	uint32_t cid = cpu_data_ptr->cpu_cluster_id;

	if (idle_proximate_io_wfe_masked == 1) {
		uint64_t wfe_deadline = 0;
		/* Check for an active perf. controller generated
		 * WFE recommendation for this cluster.
		 */
		uint64_t wfe_ttd = 0;
		if ((wfe_ttd = ml_cluster_wfe_timeout(cid)) != 0) {
			wfe_deadline = mach_absolute_time() + wfe_ttd;
		}

		if (wfe_deadline != 0) {
			/* Poll issuing event-bounded WFEs until an interrupt
			 * arrives or the WFE recommendation expires
			 */
			KDBG(CPUPM_IDLE_WFE | DBG_FUNC_START, ipending, cpu_data_ptr->wfe_count, wfe_ttd, cid);
			ipending = wfe_to_deadline_or_interrupt(cid, wfe_deadline, cpu_data_ptr, false);
			KDBG(CPUPM_IDLE_WFE | DBG_FUNC_END, ipending, cpu_data_ptr->wfe_count, wfe_deadline);
			if (ipending == true) {
				/* Back to machine_idle() without reaching architectural WFI. */
				if (p12_probe && p12_id < 8)
					__atomic_fetch_add(&hakios_p12_idle_wfe[p12_id], 1, __ATOMIC_RELAXED);
				Idle_load_context();
			}
		}
	}

	if (__improbable(cpu_proximate_timer())) {
		if (idle_proximate_timer_wfe == 1) {
			/* Poll issuing WFEs until the expected
			 * timer FIQ arrives.
			 */
			KDBG(CPUPM_IDLE_TIMER_WFE | DBG_FUNC_START, ipending, cpu_data_ptr->wfe_count, ~0ULL);
			ipending = wfe_to_deadline_or_interrupt(cid, ~0ULL, cpu_data_ptr, false);
			KDBG(CPUPM_IDLE_TIMER_WFE | DBG_FUNC_END, ipending, cpu_data_ptr->wfe_count, ~0ULL);
			assert(ipending == true);
		}
		if (p12_probe && p12_id < 8)
			__atomic_fetch_add(&hakios_p12_idle_timer[p12_id], 1, __ATOMIC_RELAXED);
		Idle_load_context();
	}

	lastPop = cpu_data_ptr->rtcPop;

	cpu_data_ptr->cpu_active_thread = current_thread();

	if (wfi && (cpu_data_ptr->cpu_idle_notify != NULL)) {
		cpu_data_ptr->cpu_idle_notify(cpu_data_ptr->cpu_id, TRUE, &new_idle_timeout_ticks);
	}

	if (cpu_data_ptr->idle_timer_notify != NULL) {
		if (new_idle_timeout_ticks == 0x0ULL) {
			/* turn off the idle timer */
			cpu_data_ptr->idle_timer_deadline = 0x0ULL;
		} else {
			/* set the new idle timeout */
			clock_absolutetime_interval_to_deadline(new_idle_timeout_ticks, &cpu_data_ptr->idle_timer_deadline);
		}
		timer_resync_deadlines();
		if (cpu_data_ptr->rtcPop != lastPop) {
			SetIdlePop();
		}
	}

#if KPC
	kpc_idle();
#endif
#if MONOTONIC
	mt_cpu_idle(cpu_data_ptr);
#endif /* MONOTONIC */

	if (wfi) {
		if (p12_probe && p12_id < 8)
			__atomic_fetch_add(&hakios_p12_idle_wfi_path[p12_id], 1, __ATOMIC_RELAXED);
#if !defined(APPLE_ARM64_ARCH_FAMILY) && !defined(GENERIC_PSCI_SMP)
		/*
		 * (Not on the generic boards either. There a core keeps its cache while it waits,
		 * and this would empty it by set and way every time: slow, wrong among several
		 * processors, and under a hypervisor every one of those instructions is a trap.)
		 */
		platform_cache_idle_enter();
#endif

#if DEVELOPMENT || DEBUG
		// When simulating wfi overhead,
		// force wfi to clock gating only
		if (wfi == 2) {
			arm64_force_wfi_clock_gate();
		}
#endif /* DEVELOPMENT || DEBUG */

#if defined(APPLETYPHOON)
		// <rdar://problem/15827409> CPU1 Stuck in WFIWT Because of MMU Prefetch
		typhoon_prepare_for_wfi();
#endif
		__builtin_arm_dsb(DSB_SY);
		/* P12: wrap only the already existing architectural idle opcode.
		 * Sampling is opt-in because even two timestamps cost energy. */
		uint64_t p12_began = 0;
        uint64_t p1274_end=__atomic_load_n(&hakios_p1274_deadline,__ATOMIC_ACQUIRE);
		if ((p12_probe || p127_probe || p1274_end) && p12_id < 8)
			p12_began = mach_absolute_time();
		bool p1605_slept = false;
#if defined(GENERIC_PSCI_SMP)
		int p1605_slot = p1605_big_core_slot(cpu_data_ptr->cpu_phys_id);
		if (__improbable(p1605_slot >= 0 &&
		    (__atomic_load_n(&hakios_p1605_3b2.armed, __ATOMIC_ACQUIRE) &
		     p1605_big_slot_bit((uint32_t)p1605_slot)) != 0u &&
		    __atomic_load_n(&hakios_p1605_3b2.done, __ATOMIC_ACQUIRE) == 0u &&
		    __atomic_load_n(&hakios_p1605_3b2.tripped, __ATOMIC_ACQUIRE) == 0u)) {
			uint32_t slot = (uint32_t)p1605_slot;
			struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[slot];
			uint64_t p1605_now = mach_absolute_time();
			uint64_t p1605_min = __atomic_load_n(&hakios_p1605_3b2.min_ticks, __ATOMIC_ACQUIRE);
			uint64_t lpa = (uint64_t)ml_static_vtop((vm_offset_t)&LowResetVectorBase);
			uint64_t rpa = (uint64_t)ml_static_vtop((vm_offset_t)&resume_idle_cpu);
			uint64_t epa = __atomic_load_n(&hakios_p1605_3b2.entry_pa, __ATOMIC_ACQUIRE);
			uint64_t tpa = __atomic_load_n(&hakios_p1605_3b2.tramp_target_pa, __ATOMIC_ACQUIRE);
			uint64_t rh = (uint64_t)cpu_data_ptr->cpu_reset_handler;
			cs->cpu_id = p12_id;
			if (p12_id < 8u)
				__atomic_store_n(&p1605_cpu_to_slot[p12_id], (int8_t)slot, __ATOMIC_RELEASE);
			cs->phys_id = cpu_data_ptr->cpu_phys_id;
			cs->reset_handler = rh;
			cs->reset_match = (rh == rpa) ? 1u : 0u;
			/* P1605-v12: Migrate non-local timers from a soft-parked BIG core
			 * to BootCpuData (LITTLE0) before C2 admission so stale per-CPU
			 * timers (PPI 27) do not repeatedly wake BIG2 out of PSCI C2. */
			if (cpu_data_ptr != &BootCpuData &&
			    cpu_data_ptr->rtclock_timer.deadline != EndOfAllTime &&
			    !cpu_interrupt_is_pending()) {
				int p1605_mig = timer_queue_migrate(&cpu_data_ptr->rtclock_timer.queue,
				    &BootCpuData.rtclock_timer.queue);
				p1605_record_timer_mig(cs, p1605_mig);
				if (p1605_mig > 0) {
					cpu_data_ptr->rtclock_timer.deadline = EndOfAllTime;
					timer_resync_deadlines();
					(void)SetIdlePop();
					p1605_now = mach_absolute_time();
				}
			}
			if (p1605_big_c2_admit(true, p12_id, cpu_data_ptr->cpu_phys_id,
			    false, __atomic_load_n(&hakios_p1605_3b2.mmio_ready, __ATOMIC_ACQUIRE) != 0u,
			    cpu_interrupt_is_pending(), cs->attempts, P1605_TRIAL_LIMIT,
			    cs->smc_err, p1605_now, cpu_data_ptr->rtcPop, p1605_min,
			    epa, tpa, lpa, rh, rpa)) {
				if (!p1605_tramp_intact(slot)) {
					__atomic_fetch_add(&hakios_p1605_3b2.tramp_corrupt, 1u, __ATOMIC_RELAXED);
					hakios_p1605_3b2.trip_slot = slot;
					__atomic_store_n(&hakios_p1605_3b2.tripped, 1u, __ATOMIC_RELEASE);
					__atomic_store_n(&hakios_p1605_3b2.done, 1u, __ATOMIC_RELEASE);
					__atomic_store_n(&hakios_p1605_3b2.armed, 0u, __ATOMIC_RELEASE);
				} else {
				uint32_t cur_seq = __atomic_add_fetch(&cs->attempts, 1u, __ATOMIC_ACQ_REL);
				__atomic_store_n(&cs->c2_deadline, cpu_data_ptr->rtcPop, __ATOMIC_RELEASE);
				cs->rc_valid = 0u;
				cs->c2_enter_ticks = mach_absolute_time();
				if (cur_seq == 1u) {
					uintptr_t gicd = hakios_p1605_3b2.gicd_va;
					uintptr_t gicc = hakios_p1605_3b2.gicc_va;
					if (gicd != 0 && gicc != 0) {
						cs->gic_target = (uint32_t)(*(volatile uint8_t *)(gicd + P1605_GICD_ITARGETSR0_OFF));
						cs->gic_isen0 = *(volatile uint32_t *)(gicd + P1605_GICD_ISENABLER0_OFF);
						cs->gic_spendsgi0 = *(volatile uint32_t *)(gicd + P1605_GICD_SPENDSGIR0_OFF);
						for (uint32_t gi = 0; gi < 8u; gi++)
							cs->gic_iprio[gi] = *(volatile uint32_t *)(gicd + P1605_GICD_IPRIORITYR_OFF + gi * 4u);
						cs->gicc_ctlr = *(volatile uint32_t *)(gicc + P1605_GICC_CTLR_OFF);
						cs->gicc_pmr = *(volatile uint32_t *)(gicc + P1605_GICC_PMR_OFF);
						cs->gicc_bpr = *(volatile uint32_t *)(gicc + P1605_GICC_BPR_OFF);
						cs->gic_saved = 1u;
					}
				}
				if (slot == 3u) {
					hakios_p1605_fault_clear();
					hakios_p1605_resume_trace = (struct hakios_p1605_resume_trace){ .armed = 1u };
					FlushPoC_DcacheRegion((vm_offset_t)&hakios_p1605_resume_trace, sizeof(hakios_p1605_resume_trace));
				}
				if (hakios_p1605_3b2.tramp_va != 0 && cur_seq == 1u) {
					uintptr_t off = P1605_TRAMP_DATA_OFF + slot * P1605_TRAMP_SLOT_STRIDE;
					volatile struct hakios_p1605_tramp_data *td =
					    (volatile struct hakios_p1605_tramp_data *)(hakios_p1605_3b2.tramp_va + off);
					td->hits = 0ull;
					td->current_el = 0ull;
					td->mpidr = 0ull;
					td->sctlr = 0ull;
					td->x0_in = 0ull;
					if (hakios_p1605_3b2.tramp_src == 1u)
						FlushPoC_DcacheRegion((vm_offset_t)(hakios_p1605_3b2.tramp_va + off),
						    sizeof(struct hakios_p1605_tramp_data));
					__builtin_arm_dsb(DSB_SY);
				}
				p1605_core_off(slot);
				__atomic_store_n(&cs->in_c2, 1u, __ATOMIC_RELEASE);
				CleanPoC_DcacheRegion((vm_offset_t)cpu_data_ptr, sizeof(*cpu_data_ptr));
				CleanPoC_DcacheRegion((vm_offset_t)cs, sizeof(*cs));
				__builtin_arm_dsb(DSB_SY);
				int32_t rc = p1605_c2_smc(P1605_STATE_CORE_C2, epa);
				/* Reached only on early wakeup (pending IRQ) or SMC error */
				if (slot == 3u)
					__atomic_store_n(&hakios_p1605_resume_trace.armed, 0u, __ATOMIC_RELEASE);
				hakios_p1605_core_on(slot);
				uint64_t dt = mach_absolute_time() - cs->c2_enter_ticks;
				cs->last_rc = rc;
				cs->rc_valid = 1u;
				__atomic_exchange_n(&cs->in_c2, 0u, __ATOMIC_ACQ_REL);
				if (rc == 0) {
					cs->consec_aborts = 0u;
					__atomic_store_n(&cs->wake_irq_pending, 1u, __ATOMIC_RELEASE);
					cs->resume_inline_ok++;
					if (__atomic_load_n(&cs->sup_woke_seq, __ATOMIC_ACQUIRE) != cur_seq)
						cs->wake_natural++;
					cs->c2_dur_sum += dt;
					if ((cs->resume_reset_ok + cs->resume_inline_ok) == 1u || dt < cs->c2_dur_min)
						cs->c2_dur_min = dt;
					if (dt > cs->c2_dur_max)
						cs->c2_dur_max = dt;
					p1605_slept = true;
					if (P1605_TRIAL_LIMIT != 0u && cur_seq >= P1605_TRIAL_LIMIT)
						__atomic_store_n(&hakios_p1605_3b2.done, 1u, __ATOMIC_RELEASE);
				} else {
					uint32_t next_consec = cs->consec_aborts + 1u;
					cs->consec_aborts = next_consec;
					cs->last_abort_rc = rc;
					if (p1605_smc_rc_action(rc, next_consec) == P1605_RC_TRANSIENT_ABORT) {
						__atomic_fetch_add(&cs->smc_aborts, 1u, __ATOMIC_RELAXED);
					} else {
						cs->smc_err++;
						hakios_p1605_3b2.trip_slot = slot;
						__atomic_store_n(&hakios_p1605_3b2.tripped, 1u, __ATOMIC_RELEASE);
						__atomic_store_n(&hakios_p1605_3b2.done, 1u, __ATOMIC_RELEASE);
						__atomic_store_n(&hakios_p1605_3b2.armed, 0u, __ATOMIC_RELEASE);
					}
				}
				}
			}
		}
#endif
		if (!p1605_slept) {
#if HAS_RETENTION_STATE
			arm64_retention_wfi();
#else
			__builtin_arm_wfi();
#endif
		}
		if (p12_began && p12_id < 8) {
			uint64_t p12_ended = mach_absolute_time();
			if (p12_ended >= p12_began) {
                if(p1274_end && p12_began<p1274_end &&
                    p1274_writer_enter(p12_began)){
                    uint64_t end=p12_ended<p1274_end?p12_ended:p1274_end;
                    __atomic_fetch_add(&hakios_p1274_wfi_n[p12_id],1,__ATOMIC_RELAXED);
                    __atomic_fetch_add(&hakios_p1274_wfi_ticks[p12_id],end-p12_began,__ATOMIC_RELAXED);
                    p1274_writer_leave();
                }
				if(p127_probe && p127_start==__atomic_load_n(&hakios_p125_start,__ATOMIC_ACQUIRE))hakios_p127_wfi(p12_id,p12_ended-p12_began);
				if(p12_probe){
				__atomic_fetch_add(&hakios_p12_wfi_entries[p12_id], 1, __ATOMIC_RELAXED);
				__atomic_fetch_add(&hakios_p12_wfi_ticks[p12_id], p12_ended-p12_began, __ATOMIC_RELAXED);
                unsigned bucket=0;
                while(bucket<4 && p12_ended-p12_began>=
                    __atomic_load_n(&hakios_p124_wfi_bounds[bucket],__ATOMIC_RELAXED))bucket++;
                __atomic_fetch_add(&hakios_p124_wfi_hist[p12_id][bucket],1,__ATOMIC_RELAXED);
                }
			}
		}

#if defined(APPLETYPHOON)
		// <rdar://problem/15827409> CPU1 Stuck in WFIWT Because of MMU Prefetch
		typhoon_return_from_wfi();
#endif

#if DEVELOPMENT || DEBUG
		// Handle wfi overhead simulation
		if (wfi == 2) {
			uint64_t deadline;

			// Calculate wfi delay deadline
			clock_absolutetime_interval_to_deadline(wfi_delay, &deadline);

			// Flush L1 caches
			if ((wfi_flags & 1) != 0) {
				InvalidatePoU_Icache();
				FlushPoC_Dcache();
			}

			// Flush TLBs
			if ((wfi_flags & 2) != 0) {
				flush_core_tlb();
			}

			// Wait for the ballance of the wfi delay
			clock_delay_until(deadline);
		}
#endif /* DEVELOPMENT || DEBUG */
	} else if (p12_probe && p12_id < 8) {
		__atomic_fetch_add(&hakios_p12_idle_no_wfi[p12_id], 1, __ATOMIC_RELAXED);
	}

	ClearIdlePop(TRUE);

	cpu_idle_exit(FALSE);
}

/*
 *	Routine:	cpu_idle_exit
 *	Function:
 */
void
cpu_idle_exit(boolean_t from_reset)
{
	uint64_t        new_idle_timeout_ticks = 0x0ULL;
	cpu_data_t     *cpu_data_ptr = getCpuDatap();
	unsigned p12_id = (unsigned)cpu_data_ptr->cpu_number; /* cpu_id is an opaque PE object, not an index */
	if (p12_id < 8 && __atomic_load_n(&hakios_p12_wfi_probe_enable, __ATOMIC_RELAXED))
		__atomic_fetch_add(&hakios_p12_idle_exit_count[p12_id], 1, __ATOMIC_RELAXED);

#if defined(GENERIC_PSCI_SMP)
	if (from_reset) {
		hakios_p1605_trace_c_stage(cpu_data_ptr->cpu_phys_id, P1605_STAGE_IDLE_EXIT_ENTRY);
	}
#endif
	assert(exception_stack_pointer() != 0);

	/* Back from WFI, unlock OSLAR and EDLAR. */
	if (from_reset) {
#if defined(GENERIC_PSCI_SMP)
		bool p1605_resumed = false;
		int p1605_slot = p1605_big_core_slot(cpu_data_ptr->cpu_phys_id);
		if (p1605_slot >= 0) {
			uint32_t slot = (uint32_t)p1605_slot;
			struct hakios_p1605_core_state *cs = &hakios_p1605_3b2.cores[slot];
			if (__atomic_exchange_n(&cs->in_c2, 0u, __ATOMIC_ACQ_REL) != 0u) {
				uint32_t cur_seq = __atomic_load_n(&cs->attempts, __ATOMIC_ACQUIRE);
				p1605_resumed = true;
				hakios_p1605_core_on(slot);
				p1605_gicv2_cpu_resume(slot);
				uint64_t p1605_exit_now = mach_absolute_time();
				/* P1605-v13: Only treat CNTV as expired on warm-reset resume if
				 * rtcPop has actually elapsed; otherwise ClearIdlePop(FALSE)
				 * reprograms CNTV via setPop(rtcPop) so reset-zeroed CNTV_CVAL
				 * does not fire a spurious PPI 27 ahead of the real wake IRQ. */
				ClearIdlePop(p1605_exit_now >= cpu_data_ptr->rtcPop ? TRUE : FALSE);
				uint64_t dt = p1605_exit_now - cs->c2_enter_ticks;
				cs->consec_aborts = 0u;
				__atomic_store_n(&cs->wake_irq_pending, 1u, __ATOMIC_RELEASE);
				cs->last_rc = 0;
				cs->rc_valid = 1u;
				if (__atomic_load_n(&cs->timed_out, __ATOMIC_ACQUIRE) == 0u &&
				    __atomic_load_n(&hakios_p1605_3b2.tripped, __ATOMIC_ACQUIRE) == 0u) {
					cs->resume_reset_ok++;
					if (__atomic_load_n(&cs->sup_woke_seq, __ATOMIC_ACQUIRE) != cur_seq)
						cs->wake_natural++;
					cs->c2_dur_sum += dt;
					uint32_t ok_n = cs->resume_reset_ok + cs->resume_inline_ok;
					if (ok_n == 1u || dt < cs->c2_dur_min)
						cs->c2_dur_min = dt;
					if (dt > cs->c2_dur_max)
						cs->c2_dur_max = dt;
				} else {
					cs->late_reset_ok++;
				}
				if (P1605_TRIAL_LIMIT != 0u && cur_seq >= P1605_TRIAL_LIMIT)
					__atomic_store_n(&hakios_p1605_3b2.done, 1u, __ATOMIC_RELEASE);
			}
		}
#endif
		configure_coresight_registers(cpu_data_ptr);
#if defined(GENERIC_PSCI_SMP)
		if (p1605_resumed && cpu_data_ptr->cpu_phys_id == P1605_TARGET_BIG3_PHYS) {
			hakios_p1605_trace_c_stage(cpu_data_ptr->cpu_phys_id, P1605_STAGE_IDLE_EXIT_DONE);
			__atomic_store_n(&hakios_p1605_resume_trace.armed, 0u, __ATOMIC_RELEASE);
		}
#endif
	}

#if KPC
	kpc_idle_exit();
#endif

#if MONOTONIC
	mt_cpu_run(cpu_data_ptr);
#endif /* MONOTONIC */

	if (wfi && (cpu_data_ptr->cpu_idle_notify != NULL)) {
		cpu_data_ptr->cpu_idle_notify(cpu_data_ptr->cpu_id, FALSE, &new_idle_timeout_ticks);
	}

	if (cpu_data_ptr->idle_timer_notify != NULL) {
		if (new_idle_timeout_ticks == 0x0ULL) {
			/* turn off the idle timer */
			cpu_data_ptr->idle_timer_deadline = 0x0ULL;
		} else {
			/* set the new idle timeout */
			clock_absolutetime_interval_to_deadline(new_idle_timeout_ticks, &cpu_data_ptr->idle_timer_deadline);
		}
		timer_resync_deadlines();
	}

#if KASAN_TBI
	kasan_unpoison_curstack(false);
#endif /* KASAN_TBI */

	Idle_load_context();
}

/* HakiOS (patch 1503): the boot processor's way through cpu_init() in the loader's log, as "[c51]"... */
extern void loader_checkpoint(uint64_t n);
#define BOOT_CPU_CHECKPOINT(n) do { if (cdp == &BootCpuData) { loader_checkpoint(n); } } while (0)

void
cpu_init(void)
{
	cpu_data_t     *cdp = getCpuDatap();
	arm_cpu_info_t *cpu_info_p;

	assert(exception_stack_pointer() != 0);

	if (cdp->cpu_type != CPU_TYPE_ARM64) {
		cdp->cpu_type = CPU_TYPE_ARM64;

		timer_call_queue_init(&cdp->rtclock_timer.queue);
		cdp->rtclock_timer.deadline = EndOfAllTime;
		BOOT_CPU_CHECKPOINT(51);

		if (cdp == &BootCpuData) {
			do_cpuid();
			loader_checkpoint(52);
			do_mvfpid();
			loader_checkpoint(53);
		} else {
			/*
			 * We initialize non-boot CPUs here; the boot CPU is
			 * dealt with as part of pmap_bootstrap.
			 */
			pmap_cpu_data_init();
		}

		do_cacheid();
		BOOT_CPU_CHECKPOINT(54);

		/* ARM_SMP: Assuming identical cpu */
		do_debugid();
		BOOT_CPU_CHECKPOINT(55);

		cpu_info_p = cpuid_info();

		/* switch based on CPU's reported architecture */
		switch (cpu_info_p->arm_info.arm_arch) {
		case CPU_ARCH_ARMv8:
			cdp->cpu_subtype = CPU_SUBTYPE_ARM64_V8;
			break;
		case CPU_ARCH_ARMv8E:
			cdp->cpu_subtype = CPU_SUBTYPE_ARM64E;
			break;
		default:
			//cdp->cpu_subtype = CPU_SUBTYPE_ARM64_ALL;
			/* this panic doesn't work this early in startup */
			panic("Unknown CPU subtype...");
			break;
		}

		cdp->cpu_threadtype = CPU_THREADTYPE_NONE;
		BOOT_CPU_CHECKPOINT(56);
	}
	cdp->cpu_stat.irq_ex_cnt_wake = 0;
	cdp->cpu_stat.ipi_cnt_wake = 0;
#if MONOTONIC
	cdp->cpu_stat.pmi_cnt_wake = 0;
#endif /* MONOTONIC */
	cdp->cpu_running = TRUE;
	cdp->cpu_sleep_token_last = cdp->cpu_sleep_token;
	cdp->cpu_sleep_token = 0x0UL;
#if KPC
	kpc_idle_exit();
#endif /* KPC */
#if MONOTONIC
	mt_cpu_up(cdp);
#endif /* MONOTONIC */
	BOOT_CPU_CHECKPOINT(57);
}

void
cpu_stack_alloc(cpu_data_t *cpu_data_ptr)
{
	vm_offset_t irq_stack = 0;
	vm_offset_t exc_stack = 0;

	kmem_alloc(kernel_map, &irq_stack,
	    INTSTACK_SIZE + ptoa(2), KMA_NOFAIL | KMA_PERMANENT | KMA_ZERO |
	    KMA_GUARD_FIRST | KMA_GUARD_LAST | KMA_KSTACK | KMA_KOBJECT,
	    VM_KERN_MEMORY_STACK);

	cpu_data_ptr->intstack_top = irq_stack + PAGE_SIZE + INTSTACK_SIZE;
	cpu_data_ptr->istackptr = cpu_data_ptr->intstack_top;

	kmem_alloc(kernel_map, &exc_stack,
	    EXCEPSTACK_SIZE + ptoa(2), KMA_NOFAIL | KMA_PERMANENT | KMA_ZERO |
	    KMA_GUARD_FIRST | KMA_GUARD_LAST | KMA_KSTACK | KMA_KOBJECT,
	    VM_KERN_MEMORY_STACK);

	cpu_data_ptr->excepstack_top = exc_stack + PAGE_SIZE + EXCEPSTACK_SIZE;
	cpu_data_ptr->excepstackptr = cpu_data_ptr->excepstack_top;
}

void
cpu_data_free(cpu_data_t *cpu_data_ptr)
{
	if ((cpu_data_ptr == NULL) || (cpu_data_ptr == &BootCpuData)) {
		return;
	}

	int cpu_number = cpu_data_ptr->cpu_number;

	if (CpuDataEntries[cpu_number].cpu_data_vaddr == cpu_data_ptr) {
		CpuDataEntries[cpu_number].cpu_data_vaddr = NULL;
		CpuDataEntries[cpu_number].cpu_data_paddr = 0;
		__builtin_arm_dmb(DMB_ISH); // Ensure prior stores to cpu array are visible
	}
	kmem_free(kernel_map,
	    cpu_data_ptr->intstack_top - INTSTACK_SIZE - PAGE_SIZE,
	    INTSTACK_SIZE + 2 * PAGE_SIZE);
	kmem_free(kernel_map,
	    cpu_data_ptr->excepstack_top - EXCEPSTACK_SIZE - PAGE_SIZE,
	    EXCEPSTACK_SIZE + 2 * PAGE_SIZE);
}

void
cpu_data_init(cpu_data_t *cpu_data_ptr)
{
	uint32_t i;

	cpu_data_ptr->cpu_flags = 0;
	cpu_data_ptr->cpu_int_state = 0;
	cpu_data_ptr->cpu_pending_ast = AST_NONE;
	cpu_data_ptr->cpu_cache_dispatch = NULL;
	cpu_data_ptr->rtcPop = EndOfAllTime;
	cpu_data_ptr->rtclock_datap = &RTClockData;
	cpu_data_ptr->cpu_user_debug = NULL;


	cpu_data_ptr->cpu_base_timebase = 0;
	cpu_data_ptr->cpu_idle_notify = NULL;
	cpu_data_ptr->cpu_idle_latency = 0x0ULL;
	cpu_data_ptr->cpu_idle_pop = 0x0ULL;
	cpu_data_ptr->cpu_reset_type = 0x0UL;
	cpu_data_ptr->cpu_reset_handler = 0x0UL;
	cpu_data_ptr->cpu_reset_assist = 0x0UL;
	cpu_data_ptr->cpu_regmap_paddr = 0x0ULL;
	cpu_data_ptr->cpu_phys_id = 0x0UL;
	cpu_data_ptr->cpu_l2_access_penalty = 0;
	cpu_data_ptr->cpu_cluster_type = CLUSTER_TYPE_SMP;
	cpu_data_ptr->cpu_cluster_id = 0;
	cpu_data_ptr->cpu_l2_id = 0;
	cpu_data_ptr->cpu_l2_size = 0;
	cpu_data_ptr->cpu_l3_id = 0;
	cpu_data_ptr->cpu_l3_size = 0;

	cpu_data_ptr->cpu_signal = SIGPdisabled;

	cpu_data_ptr->cpu_get_fiq_handler = NULL;
	cpu_data_ptr->cpu_tbd_hardware_addr = NULL;
	cpu_data_ptr->cpu_tbd_hardware_val = NULL;
	cpu_data_ptr->cpu_get_decrementer_func = NULL;
	cpu_data_ptr->cpu_set_decrementer_func = NULL;
	cpu_data_ptr->cpu_sleep_token = ARM_CPU_ON_SLEEP_PATH;
	cpu_data_ptr->cpu_sleep_token_last = 0x00000000UL;
	cpu_data_ptr->cpu_xcall_p0 = NULL;
	cpu_data_ptr->cpu_xcall_p1 = NULL;
	cpu_data_ptr->cpu_imm_xcall_p0 = NULL;
	cpu_data_ptr->cpu_imm_xcall_p1 = NULL;

	for (i = 0; i < CORESIGHT_REGIONS; ++i) {
		cpu_data_ptr->coresight_base[i] = 0;
	}

#if !XNU_MONITOR
	pmap_cpu_data_t * pmap_cpu_data_ptr = &cpu_data_ptr->cpu_pmap_cpu_data;

	pmap_cpu_data_ptr->cpu_number = PMAP_INVALID_CPU_NUM;
	pmap_cpu_data_ptr->pv_free.list = NULL;
	pmap_cpu_data_ptr->pv_free.count = 0;
	pmap_cpu_data_ptr->pv_free_spill_marker = NULL;
	pmap_cpu_data_ptr->cpu_nested_pmap = (struct pmap *) NULL;
	bzero(&(pmap_cpu_data_ptr->cpu_sw_asids[0]), sizeof(pmap_cpu_data_ptr->cpu_sw_asids));
#endif /* !XNU_MONITOR */
	cpu_data_ptr->halt_status = CPU_NOT_HALTED;
#if __ARM_KERNEL_PROTECT__
	cpu_data_ptr->cpu_exc_vectors = (vm_offset_t)&exc_vectors_table;
#endif /* __ARM_KERNEL_PROTECT__ */

#if defined(HAS_APPLE_PAC)
	cpu_data_ptr->rop_key = 0;
	cpu_data_ptr->jop_key = ml_default_jop_pid();
#endif
}

kern_return_t
cpu_data_register(cpu_data_t *cpu_data_ptr)
{
	int     cpu = cpu_data_ptr->cpu_number;

#if KASAN
	for (int i = 0; i < CPUWINDOWS_MAX; i++) {
		kasan_notify_address_nopoison(pmap_cpu_windows_copy_addr(cpu, i), PAGE_SIZE);
	}
#endif

	__builtin_arm_dmb(DMB_ISH); // Ensure prior stores to cpu data are visible
	CpuDataEntries[cpu].cpu_data_vaddr = cpu_data_ptr;
	CpuDataEntries[cpu].cpu_data_paddr = (void *)ml_vtophys((vm_offset_t)cpu_data_ptr);
	return KERN_SUCCESS;
}

#if defined(KERNEL_INTEGRITY_CTRR)
/* Hibernation needs to reset this state, so data and text are in the hib segment;
 * this allows them be accessed and executed early.
 */
LCK_GRP_DECLARE(ctrr_cpu_start_lock_grp, "ctrr_cpu_start_lock");
LCK_SPIN_DECLARE(ctrr_cpu_start_lck, &ctrr_cpu_start_lock_grp);
enum ctrr_cluster_states ctrr_cluster_locked[MAX_CPU_CLUSTERS] MARK_AS_HIBERNATE_DATA;

MARK_AS_HIBERNATE_TEXT
void
init_ctrr_cluster_states(void)
{
	for (int i = 0; i < MAX_CPU_CLUSTERS; i++) {
		ctrr_cluster_locked[i] = CTRR_UNLOCKED;
	}
}
#endif

kern_return_t
cpu_start(int cpu)
{
	cpu_data_t *cpu_data_ptr = CpuDataEntries[cpu].cpu_data_vaddr;
	processor_t processor = PERCPU_GET_RELATIVE(processor, cpu_data, cpu_data_ptr);
	kern_return_t result = KERN_SUCCESS;

	if (processor_should_kprintf(processor, true)) {
		kprintf("cpu_start() cpu: %d\n", cpu);
	}

	if (cpu == cpu_number()) {
		cpu_machine_init();
		configure_coresight_registers(cpu_data_ptr);
	} else {
		thread_t first_thread;
		cpu_data_ptr->cpu_reset_handler = (vm_offset_t) start_cpu_paddr;
#if !XNU_MONITOR
		cpu_data_ptr->cpu_pmap_cpu_data.cpu_nested_pmap = NULL;
#endif

		if (processor->startup_thread != THREAD_NULL) {
			first_thread = processor->startup_thread;
		} else {
			first_thread = processor->idle_thread;
		}
		cpu_data_ptr->cpu_active_thread = first_thread;
		first_thread->machine.CpuDatap = cpu_data_ptr;
		first_thread->machine.pcpu_data_base =
		    (vm_address_t)cpu_data_ptr - __PERCPU_ADDR(cpu_data);

		configure_coresight_registers(cpu_data_ptr);

		flush_dcache((vm_offset_t)&CpuDataEntries[cpu], sizeof(cpu_data_entry_t), FALSE);
		flush_dcache((vm_offset_t)cpu_data_ptr, sizeof(cpu_data_t), FALSE);
#if defined(KERNEL_INTEGRITY_CTRR)

		/* First CPU being started within a cluster goes ahead to lock CTRR for cluster;
		 * other CPUs block until cluster is locked. */
		lck_spin_lock(&ctrr_cpu_start_lck);
		switch (ctrr_cluster_locked[cpu_data_ptr->cpu_cluster_id]) {
		case CTRR_UNLOCKED:
			ctrr_cluster_locked[cpu_data_ptr->cpu_cluster_id] = CTRR_LOCKING;
			lck_spin_unlock(&ctrr_cpu_start_lck);
			break;
		case CTRR_LOCKING:
			assert_wait(&ctrr_cluster_locked[cpu_data_ptr->cpu_cluster_id], THREAD_UNINT);
			lck_spin_unlock(&ctrr_cpu_start_lck);
			thread_block(THREAD_CONTINUE_NULL);
			assert(ctrr_cluster_locked[cpu_data_ptr->cpu_cluster_id] != CTRR_LOCKING);
			break;
		default:         // CTRR_LOCKED
			lck_spin_unlock(&ctrr_cpu_start_lck);
			break;
		}
#endif
		result = PE_cpu_start(cpu_data_ptr->cpu_id, (vm_offset_t)NULL, (vm_offset_t)NULL);
		if (result != KERN_SUCCESS) {
			/*
			 * Scion (patch 1517): the firmware refused, or the core never came (psci_smp_start_cpu()
			 * waits PSCI_SMP_START_SECONDS). Do not report a start that did not happen: the caller
			 * (processor_startup()) puts the processor back off line, and unpark() keeps it parked.
			 */
			kprintf("cpu_start() cpu: %d: PE_cpu_start says 0x%x\n", cpu, (unsigned)result);
			return result;
		}
	}

	return result;
}


void
cpu_timebase_init(boolean_t from_boot)
{
	cpu_data_t *cdp = getCpuDatap();

	if (cdp->cpu_get_fiq_handler == NULL) {
		cdp->cpu_get_fiq_handler = rtclock_timebase_func.tbd_fiq_handler;
		cdp->cpu_get_decrementer_func = rtclock_timebase_func.tbd_get_decrementer;
		cdp->cpu_set_decrementer_func = rtclock_timebase_func.tbd_set_decrementer;
		cdp->cpu_tbd_hardware_addr = (void *)rtclock_timebase_addr;
		cdp->cpu_tbd_hardware_val = (void *)rtclock_timebase_val;
	}

	if (!from_boot && (cdp == &BootCpuData)) {
		/*
		 * When we wake from sleep, we have no guarantee about the state
		 * of the hardware timebase.  It may have kept ticking across sleep, or
		 * it may have reset.
		 *
		 * To deal with this, we calculate an offset to the clock that will
		 * produce a timebase value wake_abstime at the point the boot
		 * CPU calls cpu_timebase_init on wake.
		 *
		 * This ensures that mach_absolute_time() stops ticking across sleep.
		 */
		rtclock_base_abstime = wake_abstime - ml_get_hwclock();
	} else if (from_boot) {
		/* On initial boot, initialize time_since_reset to CNTPCT_EL0. */
		ml_set_reset_time(ml_get_hwclock());
	}

	cdp->cpu_decrementer = 0x7FFFFFFFUL;
	cdp->cpu_timebase = 0x0UL;
	cdp->cpu_base_timebase = rtclock_base_abstime;
}

int
cpu_cluster_id(void)
{
	return getCpuDatap()->cpu_cluster_id;
}

__attribute__((noreturn))
void
ml_arm_sleep(void)
{
	cpu_data_t              *cpu_data_ptr = getCpuDatap();

	if (cpu_data_ptr == &BootCpuData) {
		cpu_data_t      *target_cdp;
		int             cpu;
		int             max_cpu;

		max_cpu = ml_get_max_cpu_number();
		for (cpu = 0; cpu <= max_cpu; cpu++) {
			target_cdp = (cpu_data_t *)CpuDataEntries[cpu].cpu_data_vaddr;

			if ((target_cdp == NULL) || (target_cdp == cpu_data_ptr)) {
				continue;
			}

			while (target_cdp->cpu_sleep_token != ARM_CPU_ON_SLEEP_PATH) {
				;
			}
		}

		/*
		 * Now that the other cores have entered the sleep path, set
		 * the abstime value we'll use when we resume.
		 */
		wake_abstime = ml_get_timebase();
		ml_set_reset_time(UINT64_MAX);
	} else {
		CleanPoU_Dcache();
	}

	cpu_data_ptr->cpu_sleep_token = ARM_CPU_ON_SLEEP_PATH;

	if (cpu_data_ptr == &BootCpuData) {
#if WITH_CLASSIC_S2R
		// Classic suspend to RAM writes the suspend signature into the
		// sleep token buffer so that iBoot knows that it's on the warm
		// boot (wake) path (as opposed to the cold boot path). Newer SoC
		// do not go through SecureROM/iBoot on the warm boot path. The
		// reconfig engine script brings the CPU out of reset at the kernel's
		// reset vector which points to the warm boot initialization code.
		if (sleepTokenBuffer != (vm_offset_t) NULL) {
			platform_cache_shutdown();
			bcopy((const void *)suspend_signature, (void *)sleepTokenBuffer, sizeof(SleepToken));
		} else {
			panic("No sleep token buffer");
		}
#endif

#if __ARM_GLOBAL_SLEEP_BIT__
		/* Allow other CPUs to go to sleep. */
		arm64_stall_sleep = FALSE;
		__builtin_arm_dmb(DMB_ISH);
#endif

		/* Architectural debug state: <rdar://problem/12390433>:
		 *      Grab debug lock EDLAR and clear bit 0 in EDPRCR,
		 *      tell debugger to not prevent power gating .
		 */
		if (cpu_data_ptr->coresight_base[CORESIGHT_ED]) {
			*(volatile uint32_t *)(cpu_data_ptr->coresight_base[CORESIGHT_ED] + ARM_DEBUG_OFFSET_DBGLAR) = ARM_DBG_LOCK_ACCESS_KEY;
			*(volatile uint32_t *)(cpu_data_ptr->coresight_base[CORESIGHT_ED] + ARM_DEBUG_OFFSET_DBGPRCR) = 0;
		}

#if HIBERNATION
		uint32_t mode = hibernate_write_image();
		if (mode == kIOHibernatePostWriteHalt) {
			HIBLOG("powering off after writing hibernation image\n");
			int halt_result = -1;
			if (PE_halt_restart) {
				/**
				 * Drain serial FIFOs now as the normal call further down won't
				 * be hit when the CPU halts here for hibernation. Here, it'll
				 * make sure the preceding HIBLOG is flushed as well.
				 */
				serial_go_to_sleep();
				halt_result = (*PE_halt_restart)(kPEHaltCPU);
			}
			panic("can't shutdown: PE_halt_restart returned %d", halt_result);
		}
#endif /* HIBERNATION */

		serial_go_to_sleep();

#if MONOTONIC
		mt_sleep();
#endif /* MONOTONIC */
		/* ARM64-specific preparation */
#if APPLEVIRTUALPLATFORM
		arm64_prepare_for_sleep(true, cpu_data_ptr->cpu_number, ml_vtophys((vm_offset_t)&LowResetVectorBase));
#else
		arm64_prepare_for_sleep(true);
#endif
	} else {
#if __ARM_GLOBAL_SLEEP_BIT__
		/*
		 * With the exception of the CPU revisions listed above, our ARM64 CPUs have a
		 * global register to manage entering deep sleep, as opposed to a per-CPU
		 * register.  We cannot update this register until all CPUs are ready to enter
		 * deep sleep, because if a CPU executes WFI outside of the deep sleep context
		 * (by idling), it will hang (due to the side effects of enabling deep sleep),
		 * which can hang the sleep process or cause memory corruption on wake.
		 *
		 * To avoid these issues, we'll stall on this global value, which CPU0 will
		 * manage.
		 */
		while (arm64_stall_sleep) {
			__builtin_arm_wfe();
		}
#endif
		CleanPoU_DcacheRegion((vm_offset_t) cpu_data_ptr, sizeof(cpu_data_t));

		/* Architectural debug state: <rdar://problem/12390433>:
		 *      Grab debug lock EDLAR and clear bit 0 in EDPRCR,
		 *      tell debugger to not prevent power gating .
		 */
		if (cpu_data_ptr->coresight_base[CORESIGHT_ED]) {
			*(volatile uint32_t *)(cpu_data_ptr->coresight_base[CORESIGHT_ED] + ARM_DEBUG_OFFSET_DBGLAR) = ARM_DBG_LOCK_ACCESS_KEY;
			*(volatile uint32_t *)(cpu_data_ptr->coresight_base[CORESIGHT_ED] + ARM_DEBUG_OFFSET_DBGPRCR) = 0;
		}

		/* ARM64-specific preparation */
#if APPLEVIRTUALPLATFORM
		arm64_prepare_for_sleep(true, cpu_data_ptr->cpu_number, ml_vtophys((vm_offset_t)&LowResetVectorBase));
#else
		arm64_prepare_for_sleep(true);
#endif
	}
}

void
cpu_machine_idle_init(boolean_t from_boot)
{
	static vm_address_t     resume_idle_cpu_paddr = (vm_address_t)NULL;
	cpu_data_t              *cpu_data_ptr   = getCpuDatap();

	if (from_boot) {
		uint32_t        production = 1;
		DTEntry         entry;

		unsigned long   jtag = 0;

		if (PE_parse_boot_argn("jtag", &jtag, sizeof(jtag))) {
			if (jtag != 0) {
				idle_enable = FALSE;
			} else {
				idle_enable = TRUE;
			}
		} else {
			idle_enable = TRUE;
		}

#if DEVELOPMENT || DEBUG
		uint32_t wfe_mode = 0;
		if (PE_parse_boot_argn("wfe_mode", &wfe_mode, sizeof(wfe_mode))) {
			idle_proximate_timer_wfe = ((wfe_mode & 1) == 1);
			idle_proximate_io_wfe_masked = ((wfe_mode & 2) == 2);
			extern uint32_t idle_proximate_io_wfe_unmasked;
			idle_proximate_io_wfe_unmasked = ((wfe_mode & 4) == 4);
		}
#endif

		// bits 7..0 give the wfi type
		switch (wfi & 0xff) {
		case 0:
			// disable wfi
			wfi = 0;
			break;

#if DEVELOPMENT || DEBUG
		case 2:
			// wfi overhead simulation
			// 31..16 - wfi delay is us
			// 15..8  - flags
			// 7..0   - 2
			wfi = 2;
			wfi_flags = (wfi >> 8) & 0xFF;
			nanoseconds_to_absolutetime(((wfi >> 16) & 0xFFFF) * NSEC_PER_MSEC, &wfi_delay);
			break;
#endif /* DEVELOPMENT || DEBUG */

		case 1:
		default:
			// do nothing
			break;
		}
		ResetHandlerData.assist_reset_handler = 0;
		ResetHandlerData.cpu_data_entries = ml_static_vtop((vm_offset_t)CpuDataEntries);

#ifdef MONITOR
		monitor_call(MONITOR_SET_ENTRY, (uintptr_t)ml_static_vtop((vm_offset_t)&LowResetVectorBase), 0, 0);
#elif !defined(NO_MONITOR)
#error MONITOR undefined, WFI power gating may not operate correctly
#endif /* MONITOR */

		// Determine if we are on production or debug chip
		if (kSuccess == SecureDTLookupEntry(NULL, "/chosen", &entry)) {
			unsigned int    size;
			void const      *prop;

			if (kSuccess == SecureDTGetProperty(entry, "effective-production-status-ap", &prop, &size)) {
				if (size == 4) {
					bcopy(prop, &production, size);
				}
			}
		}
		if (!production) {
#if defined(APPLE_ARM64_ARCH_FAMILY)
			// Enable coresight debug registers on debug-fused chips
			coresight_debug_enabled = TRUE;
#endif
		}
		start_cpu_paddr = ml_static_vtop((vm_offset_t)&start_cpu);
		resume_idle_cpu_paddr = ml_static_vtop((vm_offset_t)&resume_idle_cpu);
	}

#if WITH_CLASSIC_S2R
	if (cpu_data_ptr == &BootCpuData) {
		static addr64_t SleepToken_low_paddr = (addr64_t)NULL;
		if (sleepTokenBuffer != (vm_offset_t) NULL) {
			SleepToken_low_paddr = ml_vtophys(sleepTokenBuffer);
		} else {
			panic("No sleep token buffer");
		}

		bcopy_phys((addr64_t)ml_static_vtop((vm_offset_t)running_signature),
		    SleepToken_low_paddr, sizeof(SleepToken));
		flush_dcache((vm_offset_t)SleepToken, sizeof(SleepToken), TRUE);
	}
	;
#endif
	cpu_data_ptr->cpu_reset_handler = resume_idle_cpu_paddr;
	clean_dcache((vm_offset_t)cpu_data_ptr, sizeof(cpu_data_t), FALSE);
}

_Atomic uint32_t cpu_idle_count = 0;

void
machine_track_platform_idle(boolean_t entry)
{
	if (entry) {
		os_atomic_inc(&cpu_idle_count, relaxed);
	} else {
		os_atomic_dec(&cpu_idle_count, relaxed);
	}
}

#if WITH_CLASSIC_S2R
void
sleep_token_buffer_init(void)
{
	cpu_data_t      *cpu_data_ptr = getCpuDatap();
	DTEntry         entry;
	size_t          size;
	void const * const *prop;

	if ((cpu_data_ptr == &BootCpuData) && (sleepTokenBuffer == (vm_offset_t) NULL)) {
		/* Find the stpage node in the device tree */
		if (kSuccess != SecureDTLookupEntry(0, "stram", &entry)) {
			return;
		}

		if (kSuccess != SecureDTGetProperty(entry, "reg", (const void **)&prop, (unsigned int *)&size)) {
			return;
		}

		/* Map the page into the kernel space */
		sleepTokenBuffer = ml_io_map(((vm_offset_t const *)prop)[0], ((vm_size_t const *)prop)[1]);
	}
}
#endif
