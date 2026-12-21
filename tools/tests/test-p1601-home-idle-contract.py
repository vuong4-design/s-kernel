#!/usr/bin/env python3
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


class TestP1601HomeIdleThermal(unittest.TestCase):
    def test_clock_idle_package1_contract(self):
        hdr = read("userland/src/s9_p1601_clock_idle.h")
        inc = read("userland/src/s9_home_idle.inc")
        bsh = read("userland/build.sh")
        self.assertIn("P1601_CLOCK_QUIET_US = 3000000u", hdr)
        self.assertIn("P1601_CLOCK_MAX_GAP_US = 60000000u", hdr)
        self.assertIn("cur_minute != last_forward_minute", hdr)
        self.assertIn('#include "s9_p1601_clock_idle.h"', inc)
        self.assertIn("s9_p1601_clock_should_skip(", inc)
        self.assertIn('target==(id)objc_getClass("SBHClockApplicationIconImageView")', inc)
        self.assertIn("p1601-clock-idle:", inc)
        self.assertIn("p1601_clock_cut=%llu", inc)
        self.assertIn("grep -aq 'p1601-clock-idle:' obj/libhakios.sb.dylib", bsh)
        # Preserve P1599 and P1600 witnesses untouched
        self.assertIn("grep -aq 'p1599-poster-prewarm-v2:' obj/libhakios.sb.dylib", bsh)
        self.assertIn("grep -aq 'p1600-freshness:' obj/libhakios.profiler.dylib", bsh)

    def test_shub_accel_package2a_contract(self):
        hdr = read("drivers/input/ssp/hakios.p1601_shub.h")
        ssp = read("drivers/input/ssp/hakios.ssp.c")
        dmap = read("drivers/map")
        self.assertIn("input/ssp bsd/dev/hakios.p1601_shub.h", dmap)
        self.assertIn('#include "hakios.p1601_shub.h"', ssp)
        self.assertIn("P1601_ACCEL_IDLE_MS = 200u", hdr)
        self.assertIn("p1601_accel_sample(", ssp)
        self.assertIn("p1601_accel_idle_eligible(", ssp)
        self.assertIn("p1601_hub_text_suppress(", ssp)
        self.assertIn("p1601-shub: accel idle=", ssp)
        self.assertIn("p1601-shub: accel restored=", ssp)
        # Preserve existing P1555/P1592/P1593 MAG contracts
        self.assertIn("p1592_mag_idle_eligible(", ssp)
        self.assertIn("p1593_mag_dwell_ready(", ssp)
        self.assertIn("p1555_mag_reason(", ssp)

    def test_gpu_grace_package2b_contract(self):
        hdr = read("drivers/gpu/mali/hakios.p1601_gpu_grace.h")
        mali = read("drivers/gpu/mali/hakios.mali.c")
        dmap = read("drivers/map")
        self.assertIn("gpu/mali bsd/dev/hakios.p1601_gpu_grace.h", dmap)
        self.assertIn('#include "hakios.p1601_gpu_grace.h"', mali)
        self.assertIn("P1601_GPU_QUIET_GRACE_MS = 1500u", hdr)
        self.assertIn("p1601_gpu_grace_trim(next,input_quiet,off_ns,gpu_wake_ns,wake_ns)", mali)
        self.assertIn("p1601-gpu: quiet_grace_ms=", mali)
        for text in (hdr, read("drivers/input/ssp/hakios.p1601_shub.h"), read("userland/src/s9_p1601_clock_idle.h")):
            self.assertNotIn("CPU_OFF", text)
            self.assertNotIn("CPU_SUSPEND", text)
            self.assertNotIn("PE_parse_boot_argn", text)


if __name__ == "__main__":
    unittest.main()
