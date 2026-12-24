#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../userland/src/s9_p1607_gl_diag.h"
#include "../../userland/src/s9_p1608_opt.h"

static void
emit_18_draws_rt(struct s9_p1607_gl_diag *d, uint32_t fb, uint32_t col,
    bool has_img, bool is_tgt, uint32_t rt_sid, uint32_t rt_w, uint32_t rt_h,
    uint32_t tex_salt, uint32_t seed_salt, uint64_t draw5_salt)
{
	for (uint32_t i = 0; i < 18u; i++) {
		uint64_t h = s9_p1607_fnv_init();
		h = s9_p1607_fnv_u32(h, i);
		h = s9_p1607_hash_render_target(h, fb, col, has_img, is_tgt, rt_sid, rt_w, rt_h, false);
		h = s9_p1607_hash_bound_tex(h, 100u + i + tex_salt, true, 500u + i, 10u + seed_salt, 0u, 640u, 360u);
		if (i == 5u) {
			h = s9_p1607_fnv_u32(h, (uint32_t)draw5_salt);
		}
		s9_p1607_note_draw(d, i, h, 3u + i, 100u + i + tex_salt, 500u + i, 0x42475241u, 640u, 360u, 2u);
	}
}

int
main(void)
{
	struct s9_p1607_gl_diag d;
	memset(&d, 0, sizeof(d));

	/* Verify video surface classification. */
	assert(s9_p1607_is_video_surface(0x34323076u, 2u)); /* '420v' */
	assert(s9_p1607_is_video_surface(0x34323066u, 2u)); /* '420f' */
	assert(s9_p1607_is_video_surface(0x00000000u, 2u)); /* multi-plane */
	assert(!s9_p1607_is_video_surface(0x42475241u, 0u)); /* 'BGRA' */
	assert(!s9_p1607_is_video_surface(0x41303038u, 0u)); /* 'A008' */

	/* Frame 1: first frame with 0 uploads -> zero_change (first=1), draws=18 */
	emit_18_draws_rt(&d, 1001u, 201u, true, true, 51u, 1125u, 2436u, 0u, 0u, 0u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.frames == 1u);
	assert(d.zero_change_frames == 1u);
	assert(d.zero_first_frames == 1u);
	assert(d.zero_repeat_frames == 0u);
	assert(d.draws_eq18 == 1u);

	/* Frame 2: rotating display swapchain target (new FBO, colour tex, swapchain sid)
	 * AND rotated GL texture name for same IOSurface (sid, seed) with unchanged scene -> zero_repeat! */
	emit_18_draws_rt(&d, 1002u, 202u, true, true, 52u, 1125u, 2436u, 50u, 0u, 0u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.frames == 2u);
	assert(d.zero_repeat_frames == 1u);
	assert(d.zero_change_frames == 1u);

	/* Frame 3: third rotating display swapchain buffer still unchanged -> zero_repeat! */
	emit_18_draws_rt(&d, 1003u, 203u, true, true, 53u, 1125u, 2436u, 80u, 0u, 0u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_repeat_frames == 2u);
	assert(d.zero_change_frames == 1u);

	/* Frame 4: rotating display target, but draw #5 content changed -> zero_change + diff_mask bit 5 */
	emit_18_draws_rt(&d, 1004u, 201u, true, true, 51u, 1125u, 2436u, 0u, 0u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_change_frames == 2u);
	assert(d.zero_first_frames == 1u);
	assert(d.zero_diff_or_mask == (1u << 5));
	assert(d.zchg_sample.valid == 1u);
	assert(d.zchg_sample_idx == 5u);
	assert(d.zchg_sample.prog == 8u);

	/* Frame 5: offscreen IOSurface target (non-display size 640x360) must NOT collapse to display target -> zero_change */
	emit_18_draws_rt(&d, 1005u, 301u, true, true, 701u, 640u, 360u, 0u, 0u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_change_frames == 3u);

	/* Frame 6: different offscreen IOSurface target (sid 702 != 701) must remain distinct -> zero_change */
	emit_18_draws_rt(&d, 1006u, 302u, true, true, 702u, 640u, 360u, 0u, 0u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_change_frames == 4u);

	/* Frame 7: same offscreen IOSurface target (sid 702) with unchanged content -> zero_repeat */
	emit_18_draws_rt(&d, 1007u, 302u, true, true, 702u, 640u, 360u, 0u, 0u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_repeat_frames == 3u);

	/* Frame 8 & 9: raw non-IOSurface FBO (has_image=false) change -> zero_change */
	emit_18_draws_rt(&d, 50u, 60u, false, false, 0u, 0u, 0u, 0u, 0u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_change_frames == 5u);
	emit_18_draws_rt(&d, 51u, 61u, false, false, 0u, 0u, 0u, 0u, 0u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_change_frames == 6u);

	/* Frame 10 & 11: bound IOSurface seed bump with rotating display target -> zero_change */
	emit_18_draws_rt(&d, 1010u, 201u, true, true, 51u, 1125u, 2436u, 0u, 0u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_change_frames == 7u);
	emit_18_draws_rt(&d, 1011u, 202u, true, true, 52u, 1125u, 2436u, 0u, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_change_frames == 8u);

	/* Frame 12: single video IOSurface (2 planes via attach) + 19 draws -> vid_1sid + d19_sample */
	s9_p1607_note_upload(&d, 901u, 11u, 0x34323076u, 2u, 640u, 360u, 230400u, P1607_UPLOAD_SRC_ATTACH);
	s9_p1607_note_upload(&d, 901u, 11u, 0x34323076u, 2u, 320u, 180u, 115200u, P1607_UPLOAD_SRC_ATTACH);
	emit_18_draws_rt(&d, 1012u, 203u, true, true, 53u, 1125u, 2436u, 0u, 1u, 99u);
	s9_p1607_note_draw(&d, 18u, 0xdeadbeefull, 77u, 888u, 999u, 0x42475241u, 300u, 40u, 2u);
	s9_p1607_finish_frame(&d, 19u, 38u, 1u, 2u);
	assert(d.vid_frames == 1u);
	assert(d.vid_1sid_frames == 1u);
	assert(d.vid_2plus_sid_frames == 0u);
	assert(d.vid_sid_max == 1u);
	assert(d.vid_dup_upload_frames == 0u);
	assert(d.vid_att_uploads == 2u);
	assert(d.vid_bnd_uploads == 0u);
	assert(d.draws_eq19 == 1u);
	assert(d.d19_sample.valid == 1u);
	assert(d.d19_sample.prog == 77u && d.d19_sample.sid0 == 999u && d.d19_sample.w0 == 300u);

	/* Frame 13: three distinct video IOSurfaces -> vid_2plus_sid + vid_sid_max == 3 */
	s9_p1607_note_upload(&d, 902u, 21u, 0x34323076u, 2u, 640u, 360u, 230400u, P1607_UPLOAD_SRC_ATTACH);
	s9_p1607_note_upload(&d, 902u, 21u, 0x34323076u, 2u, 320u, 180u, 115200u, P1607_UPLOAD_SRC_ATTACH);
	s9_p1607_note_upload(&d, 903u, 31u, 0x34323076u, 2u, 640u, 360u, 230400u, P1607_UPLOAD_SRC_BIND);
	s9_p1607_note_upload(&d, 903u, 31u, 0x34323076u, 2u, 320u, 180u, 115200u, P1607_UPLOAD_SRC_BIND);
	s9_p1607_note_upload(&d, 904u, 41u, 0x34323076u, 2u, 640u, 360u, 230400u, P1607_UPLOAD_SRC_ATTACH);
	s9_p1607_note_upload(&d, 904u, 41u, 0x34323076u, 2u, 320u, 180u, 115200u, P1607_UPLOAD_SRC_ATTACH);
	emit_18_draws_rt(&d, 1013u, 201u, true, true, 51u, 1125u, 2436u, 0u, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 6u);
	assert(d.vid_frames == 2u);
	assert(d.vid_2plus_sid_frames == 1u);
	assert(d.vid_sid_max == 3u);
	assert(d.vid_dup_upload_frames == 0u);
	assert(d.vid_att_uploads == 6u);
	assert(d.vid_bnd_uploads == 2u);

	/* Frame 14: same video IOSurface 903 uploaded with NEW seed (32 != 31) -> same_prev_sid=1, same_prev_seed=0 */
	s9_p1607_note_upload(&d, 903u, 32u, 0x34323076u, 2u, 640u, 360u, 230400u, P1607_UPLOAD_SRC_BIND);
	s9_p1607_note_upload(&d, 903u, 32u, 0x34323076u, 2u, 320u, 180u, 115200u, P1607_UPLOAD_SRC_BIND);
	emit_18_draws_rt(&d, 1014u, 202u, true, true, 52u, 1125u, 2436u, 0u, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 2u);
	assert(d.vid_same_prev_sid_frames == 1u);
	assert(d.vid_same_prev_seed_frames == 0u);

	/* Frame 15: same video IOSurface 903 uploaded 4 times with SAME seed (32) -> dup + same_prev_sid + same_prev_seed */
	for (int k = 0; k < 4; k++) {
		s9_p1607_note_upload(&d, 903u, 32u, 0x34323076u, 2u, 640u, 360u, 172800u, P1607_UPLOAD_SRC_BIND);
	}
	emit_18_draws_rt(&d, 1015u, 203u, true, true, 53u, 1125u, 2436u, 0u, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 4u);
	assert(d.vid_frames == 4u);
	assert(d.vid_1sid_frames == 3u);
	assert(d.vid_dup_upload_frames == 1u);
	assert(d.vid_same_prev_sid_frames == 2u);
	assert(d.vid_same_prev_seed_frames == 1u);

	/* Frame 16: UI-only BGRA upload -> ui_only_frames */
	s9_p1607_note_upload(&d, 444u, 7u, 0x42475241u, 0u, 128u, 64u, 32768u, P1607_UPLOAD_SRC_BIND);
	emit_18_draws_rt(&d, 1016u, 201u, true, true, 51u, 1125u, 2436u, 0u, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 1u);
	assert(d.ui_only_frames == 1u);
	assert(d.ui_bnd_uploads == 1u);
	assert(d.ui_last_sid == 444u && d.ui_last_w == 128u && d.ui_last_h == 64u);

	/* Exact partition invariant */
	assert(d.vid_frames + d.ui_only_frames + d.zero_repeat_frames + d.zero_change_frames == d.frames);
	assert(d.frames == 16u);

	/* Window reset preserves prev_valid & prev_draw_hash across 5 s boundary even with rotating display target */
	s9_p1607_reset_window(&d);
	assert(d.frames == 0u);
	assert(d.vid_sid_max == 0u);
	assert(d.vid_same_prev_seed_frames == 0u);
	assert(d.prev_valid == 1u);
	emit_18_draws_rt(&d, 1017u, 202u, true, true, 52u, 1125u, 2436u, 0u, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.frames == 1u);
	assert(d.zero_repeat_frames == 1u);
	assert(d.zero_first_frames == 0u);

	/* P1608-v1 userland optimization helpers */
	assert(s9_p1608_should_defer_pre_blit_flush(true, true));
	assert(!s9_p1608_should_defer_pre_blit_flush(true, false));
	assert(!s9_p1608_should_defer_pre_blit_flush(false, true));
	assert(!s9_p1608_should_defer_pre_blit_flush(false, false));

	assert(!s9_p1608_should_emit_fence(P1608_SYNC_OFF, false));
	assert(!s9_p1608_should_emit_fence(P1608_SYNC_OFF, true));
	assert(s9_p1608_should_emit_fence(P1608_SYNC_AUTO, false));
	assert(!s9_p1608_should_emit_fence(P1608_SYNC_AUTO, true));
	assert(s9_p1608_should_emit_fence(P1608_SYNC_FORCE, true));
	assert(s9_p1608_should_emit_fence(P1608_SYNC_FORCE, false));

	{
		uint64_t sent = 0;
		/* Explicit 0 suppresses dispatch */
		assert(!s9_p1608_mag_due(0, 1000000ull, &sent));
		assert(sent == 0);
		/* Unrequested (-1): first sample fires, then thinned to ~1 Hz (900 ms with 10% tolerance) */
		assert(s9_p1608_mag_due(-1, 1000000ull, &sent));
		assert(sent == 1000000ull);
		assert(!s9_p1608_mag_due(-1, 1020000ull, &sent));
		assert(!s9_p1608_mag_due(-1, 1899999ull, &sent));
		assert(s9_p1608_mag_due(-1, 1900000ull, &sent));
		assert(sent == 1900000ull);
		/* Explicit client request (20 ms = 20000 us) immediately takes effect */
		assert(!s9_p1608_mag_due(20000, 1910000ull, &sent));
		assert(s9_p1608_mag_due(20000, 1918000ull, &sent));
		assert(sent == 1918000ull);
	}

	printf("PASS P1607-v2/P1608-v1 GL classifier & userland optimization unit tests\n");
	return 0;
}
