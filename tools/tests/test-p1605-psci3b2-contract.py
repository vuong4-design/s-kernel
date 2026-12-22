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
        dmap = read("drivers/map")
        fcopy = read("profiles/ios-16.5.copy")
        self.assertIn("power/exynos bsd/dev/hakios.p1605_psci3b2.h", dmap)
        self.assertIn("drivers/power/exynos/hakios.p1605_psci3b2.h osfmk/arm64/hakios.p1605_psci3b2.h", fcopy)
        self.assertIn("P1605_TARGET_BIG3_PHYS = 0x103u", hdr)
        self.assertIn("P1605_STATE_CORE_C2 = 0x00010000u", hdr)
        self.assertIn("P1605_PMU_EVT_PAGE_PA = 0x14067000u", hdr)
        self.assertIn("P1605_INTR_BID_PA = 0x14070000u", hdr)
        self.assertIn("P1605_GICD_PA = 0x10101000u", hdr)
        self.assertIn("P1605_GICC_PA = 0x10102000u", hdr)
        self.assertNotIn("PE_parse_boot_argn", hdr)

    def test_xnu_cpu_c2_entry_and_warm_reset_resume(self):
        xcpu = read("xnu/files/cpu.c")
        self.assertIn("#include <arm64/hakios.p1605_psci3b2.h>", xcpu)
        self.assertIn("p1605_big3_c2_admit(", xcpu)
        self.assertIn("p1605_core13_off();", xcpu)
        self.assertIn("p1605_c2_smc(P1605_STATE_CORE_C2, epa)", xcpu)
        self.assertIn("hakios_p1605_core13_on();", xcpu)
        self.assertIn("p1605_gicv2_cpu_resume();", xcpu)
        self.assertIn("CleanPoC_DcacheRegion(", xcpu)
        # Never touch GICv3 ICC_*_EL1 sysregs (Exynos 9810 is GICv2 / GIC-400)
        for icc in ('"ICC_SRE_EL1"', '"ICC_PMR_EL1"', '"ICC_BPR1_EL1"', '"ICC_IGRPEN1_EL1"'):
            self.assertNotIn(icc, xcpu)
        # Never use legacy forbidden helper name or cluster/system powerdown
        self.assertNotIn("psci_cpu_suspend(", xcpu)
        self.assertNotIn("0x01010000", xcpu)

    def test_cpufreq_supervisor_logging_and_cpu_off_refused(self):
        cpu = read("drivers/power/exynos/hakios.exynos_cpufreq.c")
        pe = read("xnu/files/GenericARMPE.cpp")
        self.assertIn('#include "hakios.p1605_psci3b2.h"', cpu)
        self.assertIn("p1605_3b2_tick();", cpu)
        self.assertIn("hakios_p8_m3_snapshot(&snap)", cpu)
        self.assertIn("gic_v3_irq_signal(P1605_TARGET_BIG3_PHYS)", cpu)
        self.assertIn("p1605-3b2-meta:", cpu)
        self.assertIn("p1605-3b2:", cpu)
        self.assertIn("p1605_psci3b2", cpu)
        self.assertIn("BIG CPU_OFF REFUSED", pe)

    def test_sibling_policies_untouched(self):
        for untouched in (
            "drivers/power/exynos/hakios.p1596_mif676.h",
            "drivers/power/hakios.p1547_policy.h",
            "drivers/power/hakios.thermal_provider.c",
            "drivers/media/mfc/hakios.exynos_mfc.c",
        ):
            diff = subprocess.check_output(
                ["git", "diff", BASE_112A, "--", untouched],
                cwd=ROOT,
                text=True,
            )
            self.assertEqual(diff, "", f"unexpected diff in untouched file {untouched}")


if __name__ == "__main__":
    unittest.main()
