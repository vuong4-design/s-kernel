#!/usr/bin/env python3
import pathlib
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
BASE_112A = "112a2d2bd0f7dedd759113c4610f9530580ed973"


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


class TestP1604Psci3b1Standby(unittest.TestCase):
    def test_header_and_staging_maps(self):
        hdr = read("drivers/power/exynos/hakios.p1604_psci3b1.h")
        dmap = read("drivers/map")
        fcopy = read("profiles/ios-16.5.copy")
        self.assertIn("power/exynos bsd/dev/hakios.p1604_psci3b1.h", dmap)
        self.assertIn("drivers/power/exynos/hakios.p1604_psci3b1.h osfmk/arm64/hakios.p1604_psci3b1.h", fcopy)
        self.assertIn("P1604_TARGET_BIG3_PHYS = 0x103u", hdr)
        self.assertIn("(state & (1u << 16)) != 0u", hdr)
        self.assertNotIn("PE_parse_boot_argn", hdr)

    def test_xnu_cpu_idle_bounded_standby_only(self):
        xcpu = read("xnu/files/cpu.c")
        self.assertIn("#include <arm64/hakios.p1604_psci3b1.h>", xcpu)
        self.assertIn("p1604_standby_state_allowed(state)", xcpu)
        self.assertIn("p1604_big3_standby_admit(", xcpu)
        self.assertIn("p1604_standby_smc(P1604_STATE_CORE_STANDBY)", xcpu)
        self.assertIn("p1604_standby_smc(P1604_STATE_CLUSTER_STANDBY)", xcpu)
        self.assertIn("hakios_p1604_3b1.reset_match", xcpu)
        self.assertIn("ID_AA64PFR0_EL1", xcpu)
        self.assertIn("p1604_has_gic_sysreg(", xcpu)
        # Exynos 9810 is GICv2 (GIC-400): NEVER touch GICv3 ICC_*_EL1 sysregs
        for icc in ('"ICC_SRE_EL1"', '"ICC_PMR_EL1"', '"ICC_BPR1_EL1"', '"ICC_IGRPEN1_EL1"'):
            self.assertNotIn(icc, xcpu)
        # Never call powerdown 0x00010000 or 0x01010000 in Phase 3B-1
        self.assertNotIn("p1604_standby_smc(0x00010000", xcpu)
        self.assertNotIn("p1604_standby_smc(0x01010000", xcpu)
        self.assertNotIn("psci_cpu_suspend(", xcpu)

    def test_cpufreq_arming_logging_and_cpu_off_refused(self):
        cpu = read("drivers/power/exynos/hakios.exynos_cpufreq.c")
        pe = read("xnu/files/GenericARMPE.cpp")
        self.assertIn('#include "hakios.p1604_psci3b1.h"', cpu)
        self.assertIn("p1604_3b1_tick();", cpu)
        self.assertIn("p1604-3b1-meta:", cpu)
        self.assertIn("p1604-3b1:", cpu)
        self.assertIn("powerdown_called=0", cpu)
        self.assertIn("p1604_psci3b1", cpu)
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
