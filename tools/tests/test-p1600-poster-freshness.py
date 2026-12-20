#!/usr/bin/env python3
"""Offline contract verification for P1600 Option C (PosterBoard StaticDescriptors freshness fix).

Pure static + structural checks (zero device or simulator dependency).
"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import unittest

REPO = Path(__file__).resolve().parents[2]
FRESH_C = REPO / "userland/src/p1600_poster_freshness.c"
INJECT_C = REPO / "userland/src/inject_profiler.c"
BUILD_SH = REPO / "userland/build.sh"


class TestP1600PosterFreshness(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fresh_src = FRESH_C.read_text(encoding="utf-8")
        cls.inject_src = INJECT_C.read_text(encoding="utf-8")
        cls.build_src = BUILD_SH.read_text(encoding="utf-8")

    def test_locked_ios165_posterboard_uuid_address_and_abi(self):
        m = re.search(r"P1600_UUID_POSTERBOARD\[16\]\s*=\s*\{([^}]+)\};", self.fresh_src)
        self.assertIsNotNone(m)
        got = "".join(f"{int(x.strip(), 16):02x}" for x in m.group(1).split(",") if x.strip())
        self.assertEqual(got, "9c2136c2e64031c98b01dee1a4e3926a")
        self.assertIn("#define P1600_DETERMINE_REFRESH_UNSLID      0x1c0a22108UL", self.fresh_src)
        self.assertIn('#define P1600_DETERMINE_REFRESH_ENCODING    "@24@0:8@16"', self.fresh_src)
        self.assertIn('sel_registerName("determineRefreshStateWithContext:")', self.fresh_src)
        self.assertIn("class_copyMethodList(cls_coord, &mcount)", self.fresh_src)

    def test_strict_fail_closed_guards_and_ownership(self):
        self.assertIn('strcmp(name, "PosterBoard") != 0', self.fresh_src)
        self.assertIn('"No persistent identifier; an update is needed!"', self.fresh_src)
        self.assertIn('"PBFDataComponentStaticDescriptors"', self.fresh_src)
        self.assertIn('"Static descriptors are up to date!"', self.fresh_src)
        self.assertIn("if (plist_count != 0)", self.fresh_src)
        self.assertIn("if (store_count != 0)", self.fresh_src)
        # Variadic initWithNeedsRefresh:reason: and +0 autoreleased return contract.
        self.assertIn("(id (*)(id, SEL, BOOL, id, ...))objc_msgSend", self.fresh_src)
        self.assertIn("return objc_autorelease(fixed);", self.fresh_src)
        # Must NOT touch DynamicDescriptors or RefreshIfEmpty.
        self.assertNotIn("PBFDataComponentDynamicDescriptors", self.fresh_src)
        self.assertNotIn("RefreshIfEmpty", self.fresh_src)

    def test_pure_c_zero_arc_and_zero_text_patching(self):
        for forbidden in (
            "objc_storeWeakOrNil", "__weak", "@autoreleasepool", "Foundation/Foundation.h",
            "mprotect(", "vm_protect(", "mach_vm_protect(", "fishhook",
        ):
            self.assertNotIn(forbidden, self.fresh_src)
        self.assertEqual(self.fresh_src.count("{"), self.fresh_src.count("}"))
        self.assertEqual(self.fresh_src.count("("), self.fresh_src.count(")"))

    def test_inject_profiler_and_build_sh_wiring(self):
        self.assertIn("#if defined(P1600_POSTER_FRESHNESS) && !defined(P1589_EMBEDDED)", self.inject_src)
        self.assertIn("p1600_poster_freshness_init();", self.inject_src)
        self.assertIn("-DP1600_POSTER_FRESHNESS=1", self.build_src)
        self.assertIn("src/p1600_poster_freshness.c", self.build_src)
        self.assertIn("grep -aq 'p1600-freshness:' obj/libhakios.profiler.dylib", self.build_src)
        if shutil.which("bash") and sys.platform != "win32":
            r = subprocess.run(["bash", "-n", str(BUILD_SH)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == "__main__":
    unittest.main()
