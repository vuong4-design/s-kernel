#!/usr/bin/env python3
"""Offline contract verification for P1598 Userland 2C narrowed poster trace.

Pure static + structural checks (zero device or simulator dependency).
"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import unittest

REPO = Path(__file__).resolve().parents[2]
TRACE_M = REPO / "userland/src/p1598_poster_trace.m"
INJECT_C = REPO / "userland/src/inject_profiler.c"
BUILD_SH = REPO / "userland/build.sh"
TRACE_BUDGET = REPO / "userland/src/p1598_trace_contract.h"

EXPECTED_UUIDS = {
    "UUID_SPRINGBOARD": "ea573065f56538ab9adf96f097ce20a5",
    "UUID_SBF": "cefa8ff5f4353a1b875b37dafe4391dd",
    "UUID_POSTERBOARD": "9c2136c2e64031c98b01dee1a4e3926a",
    "UUID_PBS": "6a78ea09ae033d599706e1ff8f70140f",
    "UUID_BOARDSERVICES": "6ffd242a81e03c7a927f7519f919eee4",
    "UUID_BASEBOARD": "79d1974bb8c43291a422e45a0c297b84",
    "UUID_COREFOUNDATION": "14b73572a1bc3c77a58aa64a28663d46",
}

EXPECTED_SWIZZLES = {
    ("SBPosterBoardUpdateManager", "-", "_criteriaForUpdate:"): ("@24@0:8q16", "UUID_SPRINGBOARD"),
    ("SBPosterBoardUpdateManager", "-", "executeUpdate:"): ("v24@0:8q16", "UUID_SPRINGBOARD"),
    ("SBPosterBoardUpdateManager", "-", "_noteApplicationsChanged:"): ("v24@0:8@16", "UUID_SPRINGBOARD"),
    ("SBPosterBoardUpdateManager", "-", "_notifyWillBeginUpdate:"): ("v24@0:8q16", "UUID_SPRINGBOARD"),
    ("SBPosterBoardUpdateManager", "-", "_notifyDidFinishUpdate:error:"): ("v32@0:8q16@24", "UUID_SPRINGBOARD"),
    ("SBFMobileKeyBag", "-", "performAfterFirstUnlockSinceBootUsingBlock:"): ("v24@0:8@?16", "UUID_SBF"),
    ("PRSService", "-", "prewarmWithCompletion:"): ("v24@0:8@?16", "UUID_PBS"),
    ("PRSService", "-", "overnightUpdateWithCompletion:"): ("Vv24@0:8@?16", "UUID_PBS"),
    ("PRSService", "-", "fetchPosterSnapshotsWithRequest:completion:"): ("v32@0:8@16@?24", "UUID_PBS"),
    ("PRSServer", "-", "prewarmWithCompletion:"): ("Vv24@0:8@?16", "UUID_PBS"),
    ("PRSServer", "-", "overnightUpdateWithCompletion:"): ("Vv24@0:8@?16", "UUID_PBS"),
    ("PRSServer", "-", "fetchPosterSnapshotsWithRequest:completion:"): ("Vv32@0:8@16@?24", "UUID_PBS"),
    ("PRSServer", "-", "refreshPosterDescriptorsForExtension:sessionInfo:completion:"): ("Vv40@0:8@16@24@?32", "UUID_PBS"),
    ("PRSServer", "-", "refreshSnapshotForPosterConfigurationMatchUUID:completion:"): ("Vv32@0:8@16@?24", "UUID_PBS"),
    ("PBFPosterExtensionDataStore", "-", "executeUpdate:refreshStrategy:galleryUpdateOptions:powerLogReason:completion:"): ("v56@0:8@16q24Q32q40@?48", "UUID_POSTERBOARD"),
    ("PBFDataFreshnessState", "-", "isFresh"): ("B16@0:8", "UUID_POSTERBOARD"),
    ("PBFDataRefreshState", "-", "initWithNeedsRefresh:reason:"): ("@28@0:8B16@20", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotManager", "-", "isSnapshotRequestFulfilled:"): ("B24@0:8@16", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotManager", "-", "_enqueueSnapshotForRequestIfNeeded:relativePriority:completion:"): ("v40@0:8@16Q24@?32", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotManager", "-", "_lock_buildSnapshotterForRequest:attemptNumber:"): ("@32@0:8@16Q24", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotCoordinator", "-", "snapshotExistsForDefinition:configuredProperties:"): ("B32@0:8@16@24", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotRequest", "-", "loadFromCacheIfAvailable"): ("B16@0:8", "UUID_POSTERBOARD"),
    ("NSURL", "-", "checkResourceIsReachableAndReturnError:"): ("B24@0:8^@16", "UUID_COREFOUNDATION"),
    ("PBFPosterSnapshotReservation", "-", "fetchImageWithError:"): ("@24@0:8o^@16", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotter", "-", "needsToBootupExtension"): ("B16@0:8", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotter", "-", "_lock_populateSnapshotsFromDiskIfPossible"): ("B16@0:8", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotter", "-", "_lock_populateSnapshotsFromAssetCatalogIfPossible"): ("B16@0:8", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotter", "-", "_main_start"): ("v16@0:8", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotter", "-", "sceneContentStateDidChange:"): ("v24@0:8@16", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotter", "-", "_backgroundQueue_createSnapshotsUsingFetchedImagesWithError:"): ("v24@0:8@16", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotter", "-", "_lock_storeImage:definition:error:"): ("B40@0:8@16@24o^@32", "UUID_POSTERBOARD"),
    ("PBFPosterSnapshotter", "-", "_finishWithError:"): ("v24@0:8@16", "UUID_POSTERBOARD"),
}

EXPECTED_GETTERS = {
    ("NSString", "-", "UTF8String"): ("r*16@0:8", "NULL"),
    ("NSError", "-", "domain"): ("@16@0:8", "NULL"),
    ("NSError", "-", "code"): ("q16@0:8", "NULL"),
    ("BSServiceConnection", "+", "currentContext"): ("@16@0:8", "UUID_BOARDSERVICES"),
    ("BSServiceConnection", "-", "remoteProcess"): ("@16@0:8", "UUID_BOARDSERVICES"),
    ("BSProcessHandle", "-", "pid"): ("i16@0:8", "UUID_BASEBOARD"),
    ("BSProcessHandle", "-", "bundleIdentifier"): ("@16@0:8", "UUID_BASEBOARD"),
    ("FBScene", "-", "contentState"): ("q16@0:8", "NULL"),
}


class TestP1598Userland2CContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.trace_src = TRACE_M.read_text(encoding="utf-8")
        cls.inject_src = INJECT_C.read_text(encoding="utf-8")
        cls.build_src = BUILD_SH.read_text(encoding="utf-8")
        cls.budget_src = TRACE_BUDGET.read_text(encoding="utf-8")

    def test_locked_ios165_uuids(self):
        for name, want_hex in EXPECTED_UUIDS.items():
            m = re.search(rf"static const uint8_t {name}\[16\]\s*=\s*\{{([^}}]+)\}};", self.trace_src)
            self.assertIsNotNone(m, f"Missing UUID array {name}")
            vals = [int(x.strip(), 16) for x in m.group(1).split(",") if x.strip()]
            self.assertEqual(len(vals), 16)
            got_hex = "".join(f"{v:02x}" for v in vals)
            self.assertEqual(got_hex, want_hex, f"UUID mismatch for {name}")

    def test_locked_swizzle_and_getter_abi_signatures(self):
        sw_pat = re.compile(
            r'p1598_swizzle\(\s*"([^"]+)"\s*,\s*\'([+-])\'\s*,\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*(UUID_[A-Z]+|NULL)',
            re.S,
        )
        found_sw = {}
        for cls_n, kind, sel_n, enc, uuid_n in sw_pat.findall(self.trace_src):
            found_sw[(cls_n, kind, sel_n)] = (enc, uuid_n)
        self.assertEqual(found_sw, EXPECTED_SWIZZLES)

        gt_pat = re.compile(
            r'p1598_verify_getter_abi\(\s*"([^"]+)"\s*,\s*\'([+-])\'\s*,\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*(UUID_[A-Z]+|NULL)\s*\)',
            re.S,
        )
        found_gt = {}
        for cls_n, kind, sel_n, enc, uuid_n in gt_pat.findall(self.trace_src):
            found_gt[(cls_n, kind, sel_n)] = (enc, uuid_n)
        self.assertEqual(found_gt, EXPECTED_GETTERS)

    def test_slide_normalized_callsites_and_budget(self):
        self.assertIn("#define P1598_SB_CHECKIN_RET_OFF  0x42b1ccULL", self.trace_src)
        self.assertIn("#define P1598_SB_RUN_RET_OFF      0x42b1f0ULL", self.trace_src)
        self.assertIn("#define P1598_BURST_CAP           128u", self.budget_src)
        self.assertIn("#define P1598_GLOBAL_CAP          1024u", self.budget_src)
        self.assertIn("#define P1598_QUIET_GAP_NS        5000000000ULL", self.budget_src)
        self.assertIn("UNVERIFIED_UUID", self.trace_src)
        self.assertIn("EXTERNAL_CALLSITE", self.trace_src)
        self.assertIn("UNKNOWN_CALLSITE(+0x%llx)", self.trace_src)

    def test_read_only_safety_and_state_separation(self):
        # Zero __TEXT patching, zero extra file/image reads, zero conflated proof labels.
        for forbidden in (
            "mprotect(", "vm_protect(", "mach_vm_protect(", "fishhook", "rebind_symbols",
            "CGImageSource", "UIImage", "NSData", "fopen(", "EXECUTION_PROOF", "CACHE_UNREACHABLE",
            "Foundation/Foundation.h", "g_sel_load_cache", "g_sel_res_error",
            "p1598_nserr_extract(*out_err", "&& *out_err",
        ):
            self.assertNotIn(forbidden, self.trace_src, f"Forbidden construct present: {forbidden}")

        for required in (
            "CACHE_DISABLED_BY_REQUEST",
            "EXISTS_YES_NOT_PROVEN_USED",
            "queue_commit=UNOBSERVED",
            "REACHABILITY_FALSE",
            "IMAGE_FETCH_FAILED",
            "UNKNOWN_NO_FETCH",
            "BOOTUP_DECISION",
            "EXTENSION_LAUNCH_REQUESTED",
            "SCENE_OBSERVED",
            "RENDER_CALLBACK_RETURNED",
            "CACHE_WRITE_RESULT",
            "FINISH_ENTER",
            "FINISH_RETURN",
            "UNKNOWN_SENDER",
            "OUT_ERROR_UNOBSERVED",
            "INHERITED_METHOD",
            "p1598_is_kind_of",
            "tls_cache.req_obj == self",
        ):
            self.assertIn(required, self.trace_src, f"Missing required state/guard: {required}")

        # Brace balance sanity check on p1598_poster_trace.m
        self.assertEqual(self.trace_src.count("{"), self.trace_src.count("}"))
        self.assertEqual(self.trace_src.count("("), self.trace_src.count(")"))

    def test_inject_profiler_excludes_backboardd_embedded(self):
        self.assertIn("#if defined(P1598_USERLAND_2C) && !defined(P1589_EMBEDDED)", self.inject_src)
        self.assertIn("p1598_poster_trace_init();", self.inject_src)
        # Must remain gated inside p1589_image_map() AFTER enabled() check.
        en_pos = self.inject_src.index("if(!enabled()")
        call_pos = self.inject_src.index("p1598_poster_trace_init();")
        self.assertGreater(call_pos, en_pos)

    def test_build_sh_links_objc_only_and_checks_witness(self):
        m = re.search(r'if \[ "\$\{P1598_TRACE:-0\}" = 1 \]; then(.*?)else', self.build_src, re.S)
        self.assertIsNotNone(m)
        block = m.group(1)
        self.assertIn("-fobjc-arc -DP1598_USERLAND_2C=1 -c -o obj/p1598_poster_trace.o src/p1598_poster_trace.m", block)
        self.assertIn("-dynamiclib -lobjc -DP1598_USERLAND_2C=1", block)
        self.assertNotIn("-framework Foundation", block)
        self.assertIn("grep -aq 'p1598-cache:' obj/libhakios.profiler.dylib", block)
        if shutil.which("bash") and sys.platform != "win32":
            r = subprocess.run(["bash", "-n", str(BUILD_SH)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == "__main__":
    unittest.main()
