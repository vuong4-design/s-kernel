#!/usr/bin/env python3
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class TestP1602GnssTouchIdle(unittest.TestCase):
    def test_fix1a_gnssd_engine_off_contract(self):
        gch = (ROOT / "userland/src/gnss_chip.h").read_text(encoding="utf-8")
        gcc = (ROOT / "userland/src/gnss_chip.c").read_text(encoding="utf-8")
        gnssd = (ROOT / "userland/src/gnssd.m").read_text(encoding="utf-8")
        bsh = (ROOT / "userland/build.sh").read_text(encoding="utf-8")

        self.assertIn("int gc_engine_off(void);", gch)
        self.assertIn("control(GC_OFF)", gcc)
        self.assertIn("control(GC_RESET)", gcc)
        self.assertIn("p1602-gnss: engine_off", gcc)
        self.assertIn("p1602_chip_touched", gnssd)
        self.assertGreaterEqual(gnssd.count("gc_engine_off()"), 2)
        self.assertIn("p1602-gnss:", bsh)

    def test_fix1b_shub_hub_log_suppression_contract(self):
        shub_h = (ROOT / "drivers/input/ssp/hakios.p1601_shub.h").read_text(encoding="utf-8")
        ssp_c = (ROOT / "drivers/input/ssp/hakios.ssp.c").read_text(encoding="utf-8")
        self.assertIn('p1601_str_eq(what, "log")', shub_h)
        self.assertIn('p1601_str_has(text, "ASSERT")', shub_h)
        # gnss_post must remain BEFORE switch/text_rpc so gnssd still sees every RPC
        self.assertLess(ssp_c.index("gnss_post(GNSS_REC_RPC"), ssp_c.index('text_rpc("log"'))

    def test_fix2_s6sy761_boot_quiet_seed_contract(self):
        s6 = (ROOT / "drivers/input/touch/hakios.s6sy761.c").read_text(encoding="utf-8")
        hdr = (ROOT / "drivers/input/touch/hakios.p1602_touch_quiet.h").read_text(encoding="utf-8")
        dmap = (ROOT / "drivers/map").read_text(encoding="utf-8")
        self.assertIn("input/touch bsd/dev/hakios.p1602_touch_quiet.h", dmap)
        self.assertIn('#include "hakios.p1602_touch_quiet.h"', s6)
        self.assertIn("p1602_touch_boot_seed_eligible(", s6)
        self.assertIn("p1602-touch: boot-quiet seed applied", s6)
        self.assertIn("p1602_touch_boot_seed_eligible", hdr)
        # Must NOT post fake HID events inside p1602_maybe_seed_boot_quiet
        fn = s6[s6.index("p1602_maybe_seed_boot_quiet(void)"):s6.index("touch_thread(void *arg")]
        self.assertNotIn("hakios_touch_post", fn)
        self.assertNotIn("stats.downs++", fn)


if __name__ == "__main__":
    unittest.main()
