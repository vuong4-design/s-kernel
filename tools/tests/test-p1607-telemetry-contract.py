#!/usr/bin/env python3
"""Contract test for P1607-v2 telemetry-only build (strictly identical kernel to #57)."""
import pathlib
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CI57_KERNEL_SHA = "51713f2afd3197ae7ed8382a4ef26422a7c1f130"


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


class TestP1607TelemetryContract(unittest.TestCase):
    def test_gl_classifier_markers(self):
        hdr = read("userland/src/s9_p1607_gl_diag.h")
        eagl = read("userland/src/eagl.c")
        for tok in (
            "s9_p1607_hash_render_target(",
            "s9_p1607_hash_bound_tex(",
            "P1607_RT_DISPLAY_SWAPCHAIN",
            "P1607_RT_OFFSCREEN_SURF",
            "s9_p1607_is_video_surface(",
            "s9_p1607_note_upload(",
            "s9_p1607_note_draw(",
            "s9_p1607_finish_frame(",
            "s9_p1607_reset_window(",
        ):
            self.assertIn(tok, hdr)
        for tok in (
            '#include "s9_p1607_gl_diag.h"',
            "p1607_record_draw(",
            "s9_p1607_hash_render_target(",
            "s9_p1607_hash_bound_tex(",
            "s9_p1607_note_upload(",
            "s9_p1607_finish_frame(",
            "p1607-gl-cls:",
            "smax=%u",
            "sseed=%u",
            "p1607-gl-draw:",
        ):
            self.assertIn(tok, eagl)

    def test_cputop_mfc_audio_markers(self):
        cpu = read("userland/src/cputop.c")
        mfc = read("userland/src/mfc_decoder.c")
        aud = read("userland/src/audio_plugin.c")
        for tok in (
            '!strcmp(n,"mediaserverd")', '!strcmp(n,"backboardd")',
            "p1607_proc_threads(", "p1607_media_threads(",
            "p1607-media-thr:", "p1607-bb-thr:", "p1607-wkgpu-thr:", "p1607-wkweb-thr:",
        ):
            self.assertIn(tok, cpu)
        for tok in (
            "p1607_self_tid_and_cpu_us(",
            "p1607_self_cpu_us(",
            "p1607_media_pc_sample(",
            "p1607-mfc:",
            "cp_frm=%u",
            "cp_rows=%llu",
            "cp_kb=%llu",
            "geom=%ux%u:%u/%u",
            "io_w=%llu",
            "io_wait=%llu",
            "io_c=%llu",
            "p1607-media-pc:",
        ):
            self.assertIn(tok, mfc)
        self.assertNotIn("thread_suspend(", mfc)
        for tok in ("p1607_aud_sample_self(", "p1607-audio:"):
            self.assertIn(tok, aud)

    def test_p1608_userland_opt_contract(self):
        hdr = read("userland/src/s9_p1608_opt.h")
        eagl = read("userland/src/eagl.c")
        inj = read("userland/src/inject.c")
        for tok in (
            "P1608_MAG_UNREQUESTED_INTERVAL_US = 1000000u",
            "s9_p1608_should_defer_pre_blit_flush(",
            "s9_p1608_should_emit_fence(",
            "s9_p1608_mag_due(",
        ):
            self.assertIn(tok, hdr)
        for tok in (
            '#include "s9_p1608_opt.h"',
            "eagl_is_panfrost(",
            "eagl_has_drawn_mirror(",
            "s9_p1608_should_defer_pre_blit_flush(",
            "s9_p1608_should_emit_fence(sync_frames, is_panfrost)",
            "p1608-gl:",
        ):
            self.assertIn(tok, eagl)
        for tok in (
            '#include "s9_p1608_opt.h"',
            "s9_p1608_mag_due(",
            "p1608-mag:",
            "p1554_period(us,RATE_BOOT,RATE_OFF)",
        ):
            self.assertIn(tok, inj)

    def test_kernel_unchanged_from_ci57(self):
        # Verify zero policy/kernel changes vs CI #57 (51713f2): C2, bus, clocks, voltage identical.
        for path in ("drivers/", "xnu/", "socs/", "profiles/"):
            diff = subprocess.check_output(
                ["git", "diff", CI57_KERNEL_SHA, "--", path],
                cwd=ROOT,
                text=True,
            )
            self.assertEqual(diff, "", f"unexpected kernel diff in {path} vs CI #57")


if __name__ == "__main__":
    unittest.main()
