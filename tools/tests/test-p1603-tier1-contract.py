#!/usr/bin/env python3
import pathlib
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
BASE_112A = "112a2d2bd0f7dedd759113c4610f9530580ed973"


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


class TestP1603Tier1AndPsciProbe(unittest.TestCase):
    def test_1a_s6sy761_adaptive_idle_poll(self):
        hdr = read("drivers/input/touch/hakios.p1602_touch_quiet.h")
        s6 = read("drivers/input/touch/hakios.s6sy761.c")
        self.assertIn("P1603_TOUCH_ACTIVE_POLL_MS = 4u", hdr)
        self.assertIn("P1603_TOUCH_IDLE_POLL_MS = 20u", hdr)
        self.assertIn("p1603_touch_screen_on_poll_ms(", s6)
        self.assertIn("p1603-touch: idle_poll_ms=%u active_poll_ms=%u", s6)
        self.assertNotIn("irq_mode = true", s6)
        self.assertNotIn("PE_parse_boot_argn", hdr)

    def test_1b_little_455mhz_qualified_floor_and_acpm_isolation(self):
        hdr = read("drivers/power/exynos/hakios.p1603_little_idle.h")
        cpu = read("drivers/power/exynos/hakios.exynos_cpufreq.c")
        acpm = read("drivers/soc/exynos/hakios.exynos_acpm.c")
        dmap = read("drivers/map")
        self.assertIn("power/exynos bsd/dev/hakios.p1603_little_idle.h", dmap)
        self.assertIn('#include "hakios.p1603_little_idle.h"', cpu)
        self.assertIn("P1603_LIT_DEEP_IDLE_KHZ = 455000u", hdr)
        self.assertIn("P1603_LIT_FALLBACK_KHZ = 598000u", hdr)
        self.assertIn("P1603_LIT_LOAD_ENTER_MAX = 40u", hdr)
        self.assertIn("P1603_LIT_LOAD_STAY_MAX = 58u", hdr)
        self.assertIn("p1603_little_idle_floor_khz(", cpu)
        self.assertIn("p1603_little_rate_admitted(", cpu)
        self.assertIn("hakios_p1603_lit455_set(", cpu)
        self.assertIn("p1603-lit455: active floor=455000kHz uv=593750uV", cpu)
        self.assertIn("p1603-lit455: APM err=%d; latched fallback floor=598000kHz", cpu)
        self.assertIn("p1603_lit455_stats", cpu)
        self.assertIn("int hakios_p1603_lit455_set(uint32_t khz, uint32_t answer[4])", acpm)
        self.assertIn("cmd[0] == 0 || (cmd[0] == 2 && cmd[1] == 455000)", acpm)
        self.assertIn("live_verified=0 write_allowed=0", acpm)
        self.assertNotIn("PE_parse_boot_argn", hdr)

    def test_1c_springboard_hi_pump_quiet_cadence(self):
        hdr = read("userland/src/s9_p1601_clock_idle.h")
        inc = read("userland/src/s9_home_idle.inc")
        bsh = read("userland/build.sh")
        self.assertIn("P1603_HI_PUMP_QUIET_US = 10000000u", hdr)
        self.assertIn("P1603_HI_PUMP_IDLE_S = 5u", hdr)
        self.assertIn("s9_p1603_hi_pump_interval_s(", inc)
        self.assertIn("hakios: p1603-hi-quiet:", inc)
        self.assertIn("grep -aq 'p1603-hi-quiet:' obj/libhakios.sb.dylib", bsh)

    def test_phase3a_readonly_psci_probe(self):
        idle = read("drivers/power/exynos/hakios.p1277_idle.h")
        cpu = read("drivers/power/exynos/hakios.exynos_cpufreq.c")
        self.assertIn("p1603_psci_ro_smc(", idle)
        self.assertIn("p1603_psci_ro_allowed(id,arg1,arg2)", idle)
        self.assertIn("p1603_psci_probe_once(", idle)
        self.assertIn("p1603_psci_probe_once(p1568_on);", cpu)
        self.assertIn("p1603-psci: conduit=SMC_EL2_possible", idle)
        self.assertIn("suspend_called=0", idle)
        self.assertIn("p1603_psci_probe", idle)
        self.assertNotIn("p1603_psci_ro_smc(0xc4000001u", idle)
        self.assertNotIn("p1603_psci_ro_smc(0x84000002u", idle)
        self.assertNotIn("p1603_psci_ro_smc(0xc400000eu", idle)
        self.assertNotIn("p1603_psci_ro_smc(P1603_PSCI_Q_CPU_SUSPEND64", idle)
        self.assertNotIn("p1603_psci_ro_smc(P1603_PSCI_Q_CPU_OFF", idle)
        self.assertNotIn("p1603_psci_ro_smc(P1603_PSCI_Q_SYSTEM_SUSPEND64", idle)

    def test_p1597_gpu_idle_preserved_and_sibling_policies_untouched(self):
        mali = read("drivers/gpu/mali/hakios.mali.c")
        lab = read("drivers/gpu/mali/hakios.mali_lab.h")
        self.assertIn("p1597_gpu_grace_next(&p1542_gpu_long_streak,off_ns,gpu_wake_ns,wake_ns)", mali)
        self.assertIn("p1597_gpu_clean(p1537_gpu_result,p1539_gpu_stop,fault_any,p1537_gpu_wake_failed,", lab)
        self.assertIn("p1597_gpu_plan(p1547_gpu_spent_ms,p1547_gpu_gates,p1547_gpu_sessions,p1539_gpu_stop,p1547_gpu_last_clean,since)", lab)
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
