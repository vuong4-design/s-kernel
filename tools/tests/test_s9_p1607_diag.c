#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../userland/src/s9_p1607_gl_diag.h"

static void
emit_18_draws(struct s9_p1607_gl_diag *d, uint64_t base_seed, uint64_t draw5_salt)
{
	for (uint32_t i = 0; i < 18u; i++) {
		uint64_t h = s9_p1607_fnv_init();
		h = s9_p1607_fnv_u32(h, i);
		h = s9_p1607_fnv_u32(h, (uint32_t)base_seed);
		if (i == 5u) {
			h = s9_p1607_fnv_u32(h, (uint32_t)draw5_salt);
		}
		s9_p1607_note_draw(d, i, h, 3u + i, 100u + i, 500u + i, 0x42475241u, 640u, 360u, 2u);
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
	emit_18_draws(&d, 1u, 0u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.frames == 1u);
	assert(d.zero_change_frames == 1u);
	assert(d.zero_first_frames == 1u);
	assert(d.zero_repeat_frames == 0u);
	assert(d.draws_eq18 == 1u);

	/* Frame 2: identical 0-upload frame -> zero_repeat */
	emit_18_draws(&d, 1u, 0u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.frames == 2u);
	assert(d.zero_repeat_frames == 1u);
	assert(d.zero_change_frames == 1u);

	/* Frame 3: 0-upload frame with draw #5 changed -> zero_change + diff_mask bit 5 */
	emit_18_draws(&d, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.zero_change_frames == 2u);
	assert(d.zero_first_frames == 1u);
	assert(d.zero_diff_or_mask == (1u << 5));
	assert(d.zchg_sample.valid == 1u);
	assert(d.zchg_sample_idx == 5u);
	assert(d.zchg_sample.prog == 8u);

	/* Frame 4: single video IOSurface (2 planes via attach) + 19 draws -> vid_1sid + d19_sample */
	s9_p1607_note_upload(&d, 901u, 0x34323076u, 2u, 640u, 360u, 230400u, P1607_UPLOAD_SRC_ATTACH);
	s9_p1607_note_upload(&d, 901u, 0x34323076u, 2u, 320u, 180u, 115200u, P1607_UPLOAD_SRC_ATTACH);
	emit_18_draws(&d, 1u, 99u);
	s9_p1607_note_draw(&d, 18u, 0xdeadbeefull, 77u, 888u, 999u, 0x42475241u, 300u, 40u, 2u);
	s9_p1607_finish_frame(&d, 19u, 38u, 1u, 2u);
	assert(d.vid_frames == 1u);
	assert(d.vid_1sid_frames == 1u);
	assert(d.vid_2plus_sid_frames == 0u);
	assert(d.vid_dup_upload_frames == 0u);
	assert(d.vid_att_uploads == 2u);
	assert(d.vid_bnd_uploads == 0u);
	assert(d.draws_eq19 == 1u);
	assert(d.d19_sample.valid == 1u);
	assert(d.d19_sample.prog == 77u && d.d19_sample.sid0 == 999u && d.d19_sample.w0 == 300u);

	/* Frame 5: two distinct video IOSurfaces (4 planes, 2 attach + 2 bind) -> vid_2plus_sid */
	s9_p1607_note_upload(&d, 902u, 0x34323076u, 2u, 640u, 360u, 230400u, P1607_UPLOAD_SRC_ATTACH);
	s9_p1607_note_upload(&d, 902u, 0x34323076u, 2u, 320u, 180u, 115200u, P1607_UPLOAD_SRC_ATTACH);
	s9_p1607_note_upload(&d, 903u, 0x34323076u, 2u, 640u, 360u, 230400u, P1607_UPLOAD_SRC_BIND);
	s9_p1607_note_upload(&d, 903u, 0x34323076u, 2u, 320u, 180u, 115200u, P1607_UPLOAD_SRC_BIND);
	emit_18_draws(&d, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 4u);
	assert(d.vid_frames == 2u);
	assert(d.vid_2plus_sid_frames == 1u);
	assert(d.vid_dup_upload_frames == 0u);
	assert(d.vid_att_uploads == 4u);
	assert(d.vid_bnd_uploads == 2u);

	/* Frame 6: same single video IOSurface uploaded 4 times -> vid_dup_upload + vid_same_prev_sid */
	for (int k = 0; k < 4; k++) {
		s9_p1607_note_upload(&d, 903u, 0x34323076u, 2u, 640u, 360u, 172800u, P1607_UPLOAD_SRC_BIND);
	}
	emit_18_draws(&d, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 4u);
	assert(d.vid_frames == 3u);
	assert(d.vid_1sid_frames == 2u);
	assert(d.vid_dup_upload_frames == 1u);
	assert(d.vid_same_prev_sid_frames == 1u);

	/* Frame 7: UI-only BGRA upload -> ui_only_frames */
	s9_p1607_note_upload(&d, 444u, 0x42475241u, 0u, 128u, 64u, 32768u, P1607_UPLOAD_SRC_BIND);
	emit_18_draws(&d, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 1u);
	assert(d.ui_only_frames == 1u);
	assert(d.ui_bnd_uploads == 1u);
	assert(d.ui_last_sid == 444u && d.ui_last_w == 128u && d.ui_last_h == 64u);

	/* Exact partition invariant */
	assert(d.vid_frames + d.ui_only_frames + d.zero_repeat_frames + d.zero_change_frames == d.frames);
	assert(d.frames == 7u);

	/* Window reset preserves prev_valid & prev_draw_hash across 5 s boundary */
	s9_p1607_reset_window(&d);
	assert(d.frames == 0u);
	assert(d.prev_valid == 1u);
	emit_18_draws(&d, 1u, 99u);
	s9_p1607_finish_frame(&d, 18u, 36u, 1u, 0u);
	assert(d.frames == 1u);
	assert(d.zero_repeat_frames == 1u);
	assert(d.zero_first_frames == 0u);

	printf("PASS P1607 GL frame classifier unit tests (partition, video 1/2/dup sid, ui-only, zero-repeat/change, d19, window-reset)\n");
	return 0;
}
