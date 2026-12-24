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

    def test_p1608_phase2_kernel_opt_contract(self):
        dmap = read("drivers/map")
        mali_h = read("drivers/gpu/mali/hakios.p1608_mali_irq.h")
        mali_c = read("drivers/gpu/mali/hakios.mali.c")
        mfc_h = read("drivers/media/mfc/hakios.p1608_mfc_copy.h")
        mfc_c = read("drivers/media/mfc/hakios.exynos_mfc.c")
        self.assertIn("gpu/mali bsd/dev/hakios.p1608_mali_irq.h", dmap)
        self.assertIn("media/mfc bsd/dev/hakios.p1608_mfc_copy.h", dmap)
        for tok in ("P1608_MALI_IRQ_FAST_POLL", "P1608_MALI_IRQ_WAKE", "P1608_MALI_IRQ_LATE", "p1608_mali_irq_classify("):
            self.assertIn(tok, mali_h)
        for tok in (
            '#include "hakios.p1608_mali_irq.h"',
            "p1608-mali-irq:",
            "uint64_t naps0 = mali_naps;",
            "p1608_mali_irq_classify(slept, irq_arrived)",
        ):
            self.assertIn(tok, mali_c)
        self.assertIn("p1608_mfc_plane_bulk_ok(", mfc_h)
        for tok in (
            '#include "hakios.p1608_mfc_copy.h"',
            "p1608-mfc:",
            "p1608_mfc_plane_bulk_ok(I.crop_x, w, h, I.stride, d->y_stride, &bulk_bytes)",
            "p1608_mfc_plane_bulk_ok(I.crop_x & ~1u, w, uv_rows, I.stride, d->uv_stride, &bulk_bytes)",
        ):
            self.assertIn(tok, mfc_c)

    def test_p1609_audio_dsp_and_sys_diag_contract(self):
        hdr = read("userland/src/s9_p1609_audio_opt.h")
        inj = read("userland/src/inject_media.c")
        bsh = read("userland/build.sh")
        cpu = read("userland/src/cputop.c")
        mfc = read("userland/src/mfc_decoder.c")
        for tok in (
            "P1609_AU_SUB_SPP2",
            "P1609_AU_SUB_SPP3",
            "P1609_AU_SUB_ATSP",
            "P1609_AU_SUB_LSMG",
            "P1609_AU_SUB_VBEN",
            "P1609_AU_SUB_MOZS",
            "P1609_AU_SUB_MSTK",
            "P1609_AU_SUB_BUZK",
            "P1609_AU_SUB_NBEQ",
            "P1609_AU_SUB_VOLI",
            "P1609_AU_SUB_VRQ2",
            "P1609_AU_SUB_PLUG",
            "s9_p1609_should_bypass_speaker_au(",
            "s9_p1609_is_active_pc_sample(",
            "s9_p1609_sys_focus(",
        ):
            self.assertIn(tok, hdr)
        for tok in (
            "#include <AudioToolbox/AudioUnit.h>",
            '#include "s9_p1609_audio_opt.h"',
            "p1609-audio-dsp:",
            "targets=13 keep=voli,vrq2,plug,dccb,fxgn,happ,bem2",
            "p1609-au:",
            "p1609_AudioUnitInitialize",
            "p1609_AudioUnitSetProperty",
            "p1609_AudioComponentInstanceNew",
            "p1609_install_au_objc_hooks(",
            'boot_arg("spkdsp=1")',
        ):
            self.assertIn(tok, inj)
        self.assertIn("-framework AudioToolbox -framework CoreFoundation -framework CoreMedia", bsh)
        for tok in ('#include "s9_p1609_audio_opt.h"', "s9_p1609_sys_focus(pname)", "p1609-sys:"):
            self.assertIn(tok, cpu)
        for tok in ('#include "s9_p1609_audio_opt.h"', "s9_p1609_is_active_pc_sample(", "p1609-media-act:"):
            self.assertIn(tok, mfc)
        self.assertNotIn("thread_suspend(", mfc)

    def test_kernel_unchanged_from_ci57(self):
        # Verify C2, bus, clocks, voltage, thermal, charger, input, storage, Wi-Fi/BT policies remain identical to CI #57.
        for path in ("xnu/", "socs/", "profiles/"):
            diff = subprocess.check_output(
                ["git", "diff", CI57_KERNEL_SHA, "--", path],
                cwd=ROOT,
                text=True,
            )
            self.assertEqual(diff, "", f"unexpected kernel diff in {path} vs CI #57")
        changed_drivers = set(
            line.strip()
            for line in subprocess.check_output(
                ["git", "diff", "--name-only", CI57_KERNEL_SHA, "--", "drivers/"],
                cwd=ROOT,
                text=True,
            ).splitlines()
            if line.strip()
        )
        allowed = {
            "drivers/map",
            "drivers/gpu/mali/hakios.mali.c",
            "drivers/gpu/mali/hakios.p1608_mali_irq.h",
            "drivers/media/mfc/hakios.exynos_mfc.c",
            "drivers/media/mfc/hakios.p1608_mfc_copy.h",
        }
        self.assertTrue(
            changed_drivers.issubset(allowed),
            f"unexpected driver files changed vs CI #57: {sorted(changed_drivers - allowed)}",
        )


if __name__ == "__main__":
    unittest.main()
