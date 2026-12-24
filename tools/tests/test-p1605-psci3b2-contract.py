#!/usr/bin/env python3
import pathlib
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
BASE_112A = "112a2d2bd0f7dedd759113c4610f9530580ed973"


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


class TestP1605Psci3b2Big3C2(unittest.TestCase):
    def test_header_and_staging_maps(self):
        hdr = read("drivers/power/exynos/hakios.p1605_psci3b2.h")
        mem = read("socs/exynos9810/include/hakios.exynos9810_mem.h")
        dmap = read("drivers/map")
        fcopy = read("profiles/ios-16.5.copy")
        self.assertIn("power/exynos bsd/dev/hakios.p1605_psci3b2.h", dmap)
        self.assertIn("drivers/power/exynos/hakios.p1605_psci3b2.h osfmk/arm64/hakios.p1605_psci3b2.h", fcopy)
        self.assertIn("EXYNOS9810_MEM_PSCI_TRAMP_PA", mem)
        self.assertIn("EXYNOS9810_MEM_PSCI_TRAMP_END", mem)
        self.assertIn("EXYNOS9810_MEM_BEFORE(DPU_POOL0, PSCI_TRAMP)", mem)
        self.assertIn("EXYNOS9810_MEM_BEFORE(PSCI_TRAMP, CAMERA)", mem)
        self.assertIn("P1605_TARGET_BIG0_PHYS = 0x100u", hdr)
        self.assertIn("P1605_TARGET_BIG3_PHYS = 0x103u", hdr)
        self.assertIn("P1605_BIG_CORES = 4u", hdr)
        self.assertIn("P1605_STATE_CORE_C2 = 0x00010000u", hdr)
        self.assertIn("P1605_CPU_INFORM_C2 = 1u", hdr)
        self.assertIn("P1605_TRAMP_RESERVED_PA = 0xD7FF0000u", hdr)
        self.assertIn("P1605_TRAMP_RESERVED_END = 0xD8000000u", hdr)
        self.assertIn("P1605_TRAMP_SLOT_STRIDE = 0x40u", hdr)
        self.assertIn("P1605_TRAMP_INSN_COUNT = 21u", hdr)
        self.assertIn("p1605_tramp_pa_valid(", hdr)
        self.assertIn("p1605_tramp_reserved_valid(", hdr)
        self.assertIn("p1605_build_trampoline(", hdr)
        self.assertIn("struct hakios_p1605_tramp_data", hdr)
        self.assertIn("struct hakios_p1605_core_state", hdr)
        self.assertIn("P1605_PMU_BASE_PA = 0x14060000u", hdr)
        self.assertIn("P1605_CPU_INFORM_BIG0_OFF = 0x0870u", hdr)
        self.assertIn("P1605_CPU_INFORM_BIG3_OFF = 0x087cu", hdr)
        self.assertIn("P1605_PMU_EVT_PAGE_PA = 0x14067000u", hdr)
        self.assertIn("P1605_INTR_BID_PA = 0x14070000u", hdr)
        self.assertIn("P1605_GRP1_ENABLE_OFF = 0x0100u", hdr)
        self.assertIn("P1605_GICD_PA = 0x10101000u", hdr)
        self.assertIn("P1605_GICC_PA = 0x10102000u", hdr)
        self.assertIn("p1605_big_core_slot(", hdr)
        self.assertIn("p1605_big_slot_bit(", hdr)
        self.assertIn("p1605_big_slot_cpu_inform_off(", hdr)
        self.assertIn("p1605_big_c2_admit(", hdr)
        self.assertIn("p1605_want_big_c2(", hdr)
        self.assertIn("p1605_want_big_c2_mask(", hdr)
        self.assertIn("p1605_p152_c2_ready(", hdr)
        self.assertIn("p1605_smc_rc_action(", hdr)
        self.assertIn("P1605_MAX_CONSEC_ABORTS = 3u", hdr)
        self.assertIn("p1605_record_wake_irq(", hdr)
        self.assertIn("p1605_record_timer_mig(", hdr)
        self.assertIn("P1606_BUS_FSYS0_KHZ = 336000u", hdr)
        self.assertIn("P1606_BUS_QUIET_WINDOWS = 2u", hdr)
        self.assertIn("P1606_BIG_CAP_L2_KHZ = 858000u", hdr)
        self.assertIn("P1606_BIG_CAP_L3_KHZ = 741000u", hdr)
        self.assertIn("P1606_LIT_CAP_L2_KHZ = 715000u", hdr)
        self.assertIn("P1606_LIT_CAP_L3_KHZ = 598000u", hdr)
        self.assertIn("p1606_active_bus_eligible(", hdr)
        self.assertIn("p1606_active_bus_eval(", hdr)
        self.assertIn("p1606_active_big_cap_khz(", hdr)
        self.assertIn("p1606_active_lit_cap_khz(", hdr)
        self.assertIn("p1606_therm_big_core_cap(", hdr)
        self.assertIn("p1606_gpu_dvs_vsel(", hdr)
        self.assertIn("p1605_restore_bit(", hdr)
        self.assertIn("p1605_should_disarm_trace(", hdr)
        self.assertIn("p1605_late_trace_changed(", hdr)
        self.assertIn("p1605_fast_wake_step(", hdr)
        self.assertIn("struct hakios_p1605_wake_watch", hdr)
        self.assertIn("P1605_TRIAL_LIMIT = 0u", hdr)
        self.assertIn("p1605_supervisor_step(", hdr)
        self.assertIn("struct hakios_p1605_resume_trace", hdr)
        self.assertNotIn("PE_parse_boot_argn", hdr)

    def test_xnu_cpu_c2_entry_restore_and_warm_reset_resume(self):
        xcpu = read("xnu/files/cpu.c")
        psci = read("xnu/files/psci_smp.c")
        self.assertIn("#include <arm64/hakios.p1605_psci3b2.h>", xcpu)
        self.assertIn("hakios_p1605_tramp_init(", xcpu)
        self.assertIn("hakios_p1605_tramp_snapshot(", xcpu)
        self.assertIn("p1605_tramp_pa_valid(", xcpu)
        self.assertIn("p1605_tramp_reserved_valid(", xcpu)
        self.assertIn("p1605_tramp_intact(", xcpu)
        self.assertIn("p1605_build_trampoline(", xcpu)
        self.assertIn("p1605_big_core_slot(", xcpu)
        self.assertIn("p1605_big_c2_admit(", xcpu)
        self.assertIn("p1605_bridge_lock_irqsave(", xcpu)
        self.assertIn("p1605_core_off(", xcpu)
        self.assertIn("*ci = P1605_CPU_INFORM_C2;", xcpu)
        self.assertIn("uint32_t ci_want = cs->cpu_inform_before;", xcpu)
        self.assertIn("p1605_c2_smc(P1605_STATE_CORE_C2, epa)", xcpu)
        self.assertIn("p1605_smc_rc_action(", xcpu)
        self.assertIn("P1605_RC_TRANSIENT_ABORT", xcpu)
        self.assertIn("p1605_record_wake_irq(", xcpu)
        self.assertIn("wake_irq_pending", xcpu)
        self.assertIn("timer_queue_migrate(&cpu_data_ptr->rtclock_timer.queue", xcpu)
        self.assertIn("p1605_record_timer_mig(cs, p1605_mig)", xcpu)
        self.assertIn("ClearIdlePop(p1605_exit_now >= cpu_data_ptr->rtcPop ? TRUE : FALSE)", xcpu)
        self.assertIn("hakios_p1605_core_on(", xcpu)
        self.assertIn("p1605_restore_bit(", xcpu)
        self.assertIn("p1605_reg_needs_write(", xcpu)
        self.assertIn("wake_bridge_active", xcpu)
        self.assertIn("gic_target", xcpu)
        self.assertIn("gic_iprio", xcpu)
        self.assertIn("gic_saved", xcpu)
        self.assertIn("c2_deadline", xcpu)
        self.assertIn("wake_natural", xcpu)
        self.assertIn("hakios_p1605_3b2.tripped", xcpu)
        self.assertIn("p1605_gicv2_cpu_resume(", xcpu)
        self.assertIn("CleanPoC_DcacheRegion(", xcpu)
        self.assertIn("hakios_p1605_trace_c_stage(", xcpu)
        self.assertIn("hakios_p1605_trace_snapshot(", xcpu)
        self.assertIn("hakios_p1605_fault_clear()", xcpu)
        self.assertIn("hakios_p1605_fault_clear(void)", psci)
        self.assertIn("hakios_p1605_fault_read(", psci)
        # Bug 2 regression guard: never unconditionally clear wake bits
        self.assertNotIn("*g2_en = (*g2_en & ~P1605_BIG3_BIT)", xcpu)
        self.assertNotIn("*pe_en = (*pe_en & ~P1605_BIG3_BIT)", xcpu)
        # Never touch GICv3 ICC_*_EL1 sysregs (Exynos 9810 is GICv2 / GIC-400)
        for icc in ('"ICC_SRE_EL1"', '"ICC_PMR_EL1"', '"ICC_BPR1_EL1"', '"ICC_IGRPEN1_EL1"'):
            self.assertNotIn(icc, xcpu)
        # Never use legacy forbidden helper name or cluster/system powerdown
        self.assertNotIn("psci_cpu_suspend(", xcpu)
        self.assertNotIn("0x01010000", xcpu)

    def test_cpufreq_supervisor_logging_and_cpu_off_refused(self):
        cpu = read("drivers/power/exynos/hakios.exynos_cpufreq.c")
        mali = read("drivers/gpu/mali/hakios.mali.c")
        mlab = read("drivers/gpu/mali/hakios.mali_lab.h")
        pe = read("xnu/files/GenericARMPE.cpp")
        self.assertIn("#include <sys/hakios.exynos9810_mem.h>", cpu)
        self.assertIn('#include "hakios.p1605_psci3b2.h"', cpu)
        self.assertIn('#include "hakios.p1605_psci3b2.h"', mali)
        self.assertIn("p1606_gpu_dvs_active", mali)
        self.assertIn("p1606_gpu_dvs_start()", mali)
        self.assertIn("p1606-gpu-dvs:", mali)
        self.assertIn("!p1606_gpu_dvs_active", mlab)
        self.assertIn("EXYNOS9810_MEM_PSCI_TRAMP_PA", cpu)
        self.assertIn("EXYNOS9810_MEM_PSCI_TRAMP_END", cpu)
        self.assertIn("p1605_want_big_c2_mask(", cpu)
        self.assertIn("p1605_p152_c2_ready(", cpu)
        self.assertIn("p1606_therm_big_core_cap(", cpu)
        self.assertIn("p1605_big_c2_busy()", cpu)
        self.assertIn("p1605_3b2_pin_little(", cpu)
        self.assertIn("p1605_3b2_tick();", cpu)
        self.assertIn("p1605_3b2_fast_tick(now);", cpu)
        self.assertIn("hakios_p1605_tramp_init(", cpu)
        self.assertIn("hakios_p1605_tramp_snapshot(", cpu)
        self.assertIn("p1605_fast_wake_step(", cpu)
        self.assertNotIn("if (!want || !hakios_p1605_3b2.mmio_ready) return;", cpu)
        self.assertIn("hakios_p8_m3_snapshot(&snap)", cpu)
        self.assertIn("gic_v3_irq_signal(P1605_TARGET_BIG0_PHYS +", cpu)
        self.assertIn("hakios_p1605_gic_v2_target_for_phys(P1605_TARGET_BIG0_PHYS +", cpu)
        self.assertIn("p1605_should_disarm_trace(", cpu)
        self.assertNotIn("hakios_p1605_trace_snapshot(&tr, true)", cpu)
        self.assertIn("p1605_late_trace_changed(", cpu)
        self.assertIn("hakios_p1605_fault_read(", cpu)
        self.assertIn("p1605-3b2-meta:", cpu)
        self.assertIn("p1605-3b2:", cpu)
        self.assertIn("p1605-3b2-obs:", cpu)
        self.assertIn("p1605-3b2-gic:", cpu)
        self.assertIn("p1605-3b2-tramp:", cpu)
        self.assertIn("p1605-3b2-stress:", cpu)
        self.assertIn("p1605-3b2-c2ms:", cpu)
        self.assertIn("p1605-3b2-trace:", cpu)
        self.assertIn("p1605-3b2-late:", cpu)
        self.assertIn("p1605-3b2-abort:", cpu)
        self.assertIn("p1605-3b2-wakeirq:", cpu)
        acpm = read("drivers/soc/exynos/hakios.exynos_acpm.c")
        self.assertIn("p1606-bus:", cpu)
        self.assertIn("p1606_active_bus_eval(", cpu)
        self.assertIn("p1606_active_big_cap_khz(", cpu)
        self.assertIn("p1606_active_lit_cap_khz(", cpu)
        self.assertIn("gic_v3_spi_move(", cpu)
        self.assertIn("p1605_evacuate_big_spis(", cpu)
        self.assertIn("hakios_p1606_mif_set(", cpu)
        self.assertIn("hakios_p1606_int_set(", cpu)
        self.assertIn("int hakios_p1606_mif_set(uint32_t khz)", acpm)
        self.assertIn("int hakios_p1606_int_set(uint32_t khz)", acpm)
        self.assertNotIn("bool wake_p1606 = (source == P96D_SRC_UFS)", cpu)
        self.assertNotIn("if (p1606_bus_st.scaled || __atomic_load_n(&p1606_bus_wake_req", cpu)
        self.assertIn("rc_valid=%u", cpu)
        self.assertIn("off4=%u/%u", cpu)
        self.assertIn("rec=%u", cpu)
        self.assertIn("abt=%u", cpu)
        self.assertIn("version=13", cpu)
        self.assertIn("p1605_psci3b2", cpu)
        self.assertIn("BIG CPU_OFF REFUSED", pe)

    def test_resume_trace_patcher_wired_in_fork(self):
        fork_sh = read("xnu/fork.sh")
        patcher = read("xnu/p1605-resume-trace.py")
        self.assertIn(
            'python3 "$HERE/p1605-resume-trace.py" osfmk/arm64/start.s osfmk/arm/arm_init.c osfmk/arm64/gic_v3_irq.c',
            fork_sh,
        )
        for marker in (
            "P1605_RESUME_TRACE_S1",
            "P1605_RESUME_TRACE_S2",
            "P1605_RESUME_TRACE_S3",
            "P1605_RESUME_TRACE_S4",
            "P1605_RESUME_TRACE_S5",
            "P1605_GIC_V2_TARGET_OBS",
        ):
            self.assertIn(marker, patcher)

    def test_sibling_policies_untouched(self):
        for untouched in (
            "drivers/power/exynos/hakios.p1596_mif676.h",
            "drivers/power/hakios.p1547_policy.h",
            "drivers/power/hakios.thermal_provider.c",
        ):
            diff = subprocess.check_output(
                ["git", "diff", BASE_112A, "--", untouched],
                cwd=ROOT,
                text=True,
            )
            self.assertEqual(diff, "", f"unexpected diff in untouched file {untouched}")
        # P1608-v2 intentionally optimizes MFC frame_out() bulk-plane copyout only;
        # power/QCH/PMU state markers remain intact.
        mfc = read("drivers/media/mfc/hakios.exynos_mfc.c")
        self.assertIn("p1608_mfc_plane_bulk_ok(", mfc)
        self.assertIn("P54_MFC_SET(", mfc)


if __name__ == "__main__":
    unittest.main()
