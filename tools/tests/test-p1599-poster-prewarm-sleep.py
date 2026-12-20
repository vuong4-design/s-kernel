#!/usr/bin/env python3
"""Offline contract verification for P1599 Option A-v2 (PosterBoard boot prewarm full deferral).

Pure static + structural checks (zero device or simulator dependency).
"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import unittest

REPO = Path(__file__).resolve().parents[2]
INJECT_SB = REPO / "userland/src/inject_sb.c"
BUILD_SH = REPO / "userland/build.sh"
TRACE_M = REPO / "userland/src/p1598_poster_trace.m"


class TestP1599PosterPrewarmSleep(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.sb_src = INJECT_SB.read_text(encoding="utf-8")
        cls.build_src = BUILD_SH.read_text(encoding="utf-8")
        cls.trace_src = TRACE_M.read_text(encoding="utf-8")

    def test_locked_ios165_address_and_abi(self):
        self.assertIn("#define P1599_SB_CRITERIA_UNSLID        0x1c4e2bd2cUL", self.sb_src)
        self.assertIn('#define P1599_SB_CRITERIA_ENCODING      "@24@0:8q16"', self.sb_src)
        self.assertIn('#define P1599_XPC_DELAY                 "Delay"', self.sb_src)
        self.assertIn('#define P1599_XPC_GRACE_PERIOD          "GracePeriod"', self.sb_src)
        self.assertIn('#define P1599_XPC_REQUIRE_SCREEN_SLEEP  "RequireScreenSleep"', self.sb_src)
        self.assertIn('#define P1599_XPC_RUN_ON_APP_FG         "RunOnAppForeground"', self.sb_src)
        self.assertIn('#define P1599_XPC_ALLOW_BATTERY         "AllowBattery"', self.sb_src)
        self.assertIn('#define P1599_XPC_PRIORITY              "Priority"', self.sb_src)
        self.assertIn('#define P1599_XPC_PRIORITY_MAINT        "Maintenance"', self.sb_src)
        self.assertIn("#define P1599_PREWARM_DELAY_S           86400LL", self.sb_src)
        self.assertIn("#define P1599_PREWARM_GRACE_S           3600LL", self.sb_src)
        self.assertIn('"SBPosterBoardUpdateManager", "_criteriaForUpdate:", P1599_SB_CRITERIA_UNSLID', self.sb_src)

    def test_strict_update_zero_and_xpc_type_guard(self):
        m = re.search(r"poster_prewarm_criteria\([^)]*\)\s*\{(.*?)\n\}", self.sb_src, re.S)
        self.assertIsNotNone(m, "poster_prewarm_criteria() missing")
        body = m.group(1)
        self.assertIn("original_poster_criteria(self, selector, update)", body)
        self.assertIn("update == 0 && criteria != NULL && xpc_get_type(criteria) == &_xpc_type_dictionary", body)
        self.assertIn("xpc_dictionary_set_int64(criteria, P1599_XPC_DELAY, P1599_PREWARM_DELAY_S)", body)
        self.assertIn("xpc_dictionary_set_int64(criteria, P1599_XPC_GRACE_PERIOD, P1599_PREWARM_GRACE_S)", body)
        self.assertIn("xpc_dictionary_set_bool(criteria, P1599_XPC_REQUIRE_SCREEN_SLEEP, true)", body)
        self.assertIn("xpc_dictionary_set_bool(criteria, P1599_XPC_RUN_ON_APP_FG, false)", body)
        self.assertIn("xpc_dictionary_set_bool(criteria, P1599_XPC_ALLOW_BATTERY, false)", body)
        self.assertIn("xpc_dictionary_set_string(criteria, P1599_XPC_PRIORITY, P1599_XPC_PRIORITY_MAINT)", body)
        self.assertIn("p1599-poster-prewarm-v2: update=0", body)
        # Never touch retain/release ownership.
        self.assertNotIn("xpc_release", body)
        self.assertNotIn("xpc_retain", body)

    def test_springboard_only_and_after_slide(self):
        m = re.search(r"hakios_springboard_init\(void\)\s*\{(.*)", self.sb_src, re.S)
        self.assertIsNotNone(m, "hakios_springboard_init() missing")
        init_body = m.group(1)
        non_sb_ret = init_body.index('if (strcmp(name, "SpringBoard") != 0)')
        slide_pos = init_body.index("slide = (uintptr_t)_dyld_get_shared_cache_range")
        hook_pos = init_body.index("poster_prewarm_sleep_hook();")
        self.assertGreater(slide_pos, non_sb_ret)
        self.assertGreater(hook_pos, slide_pos)

    def test_fail_closed_encoding_check_and_build_witness(self):
        m = re.search(r"poster_prewarm_sleep_hook\(void\)\s*\{(.*?)\n\}", self.sb_src, re.S)
        self.assertIsNotNone(m, "poster_prewarm_sleep_hook() missing")
        body = m.group(1)
        self.assertIn("method_getTypeEncoding(method)", body)
        self.assertIn("strcmp(enc, P1599_SB_CRITERIA_ENCODING) != 0", body)
        self.assertIn("p1599-poster-prewarm-v2: hook %s", body)
        self.assertIn("grep -aq 'p1599-poster-prewarm-v2:' obj/libhakios.sb.dylib", self.build_src)
        if shutil.which("bash") and sys.platform != "win32":
            r = subprocess.run(["bash", "-n", str(BUILD_SH)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_zero_text_patching_and_posterboard_trace_intact(self):
        m1 = re.search(r"poster_prewarm_criteria\([^)]*\)\s*\{(.*?)\n\}", self.sb_src, re.S)
        m2 = re.search(r"poster_prewarm_sleep_hook\(void\)\s*\{(.*?)\n\}", self.sb_src, re.S)
        self.assertIsNotNone(m1)
        self.assertIsNotNone(m2)
        p1599_code = m1.group(1) + "\n" + m2.group(1)
        for forbidden in ("mprotect(", "vm_protect(", "mach_vm_protect(", "fishhook", "rebind_symbols"):
            self.assertNotIn(forbidden, p1599_code)
        self.assertNotIn("objc_storeWeakOrNil", self.sb_src)
        self.assertNotIn("objc_storeWeakOrNil", self.trace_src)


if __name__ == "__main__":
    unittest.main()
