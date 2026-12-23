/* P1607-v2: read-only compositor frame-type & scene-change telemetry.
 * Pure bounded context-local accumulators; zero GL calls, zero policy changes. */
#ifndef S9_P1607_GL_DIAG_H
#define S9_P1607_GL_DIAG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
	P1607_MAX_TRACKED_DRAWS = 32u,
	P1607_MAX_VID_SIDS = 8u,
	P1607_UPLOAD_SRC_ATTACH = 0u,
	P1607_UPLOAD_SRC_BIND = 1u,
	P1607_UPLOAD_SRC_OTHER = 2u,
	P1607_RT_DEFAULT_FB = 0u,
	P1607_RT_DISPLAY_SWAPCHAIN = 1u,
	P1607_RT_OFFSCREEN_SURF = 2u,
	P1607_RT_RAW_FBO = 3u,
};

struct s9_p1607_draw_meta {
	uint64_t hash;
	uint32_t prog;
	uint32_t tex0;
	uint32_t sid0;
	uint32_t pixfmt0;
	uint16_t w0;
	uint16_t h0;
	uint16_t tris;
	uint8_t valid;
};

struct s9_p1607_gl_diag {
	/* Per-frame scratch (reset at frame_end). */
	uint32_t cur_vid_uploads;
	uint32_t cur_vid_att;
	uint32_t cur_vid_bnd;
	uint32_t cur_vid_sids[P1607_MAX_VID_SIDS];
	uint32_t cur_vid_seeds[P1607_MAX_VID_SIDS];
	uint32_t cur_vid_sid_n;
	uint32_t cur_ui_uploads;
	uint32_t cur_ui_att;
	uint32_t cur_ui_bnd;
	uint64_t cur_ui_bytes;
	uint32_t cur_ui_last_sid;
	uint32_t cur_ui_last_fmt;
	uint16_t cur_ui_last_w;
	uint16_t cur_ui_last_h;
	uint32_t cur_draws_recorded;
	struct s9_p1607_draw_meta cur_draws[P1607_MAX_TRACKED_DRAWS];
	uint64_t cur_extra_draw_hash;

	/* Previous-frame baseline (preserved across 5 s window resets). */
	uint8_t prev_valid;
	uint32_t prev_draws;
	uint32_t prev_tris;
	uint32_t prev_clears;
	uint32_t prev_draws_recorded;
	uint64_t prev_draw_hash[P1607_MAX_TRACKED_DRAWS];
	uint64_t prev_extra_draw_hash;
	uint32_t prev_vid_sids[P1607_MAX_VID_SIDS];
	uint32_t prev_vid_seeds[P1607_MAX_VID_SIDS];
	uint32_t prev_vid_sid_n;

	/* 5 s window accumulators (reset on report). */
	uint32_t frames;
	uint32_t vid_frames;
	uint32_t vid_1sid_frames;
	uint32_t vid_2plus_sid_frames;
	uint32_t vid_sid_max;
	uint32_t vid_dup_upload_frames;
	uint32_t vid_same_prev_sid_frames;
	uint32_t vid_same_prev_seed_frames;
	uint32_t vid_plus_ui_frames;
	uint32_t vid_att_uploads;
	uint32_t vid_bnd_uploads;
	uint32_t ui_only_frames;
	uint32_t ui_att_uploads;
	uint32_t ui_bnd_uploads;
	uint64_t ui_bytes;
	uint32_t zero_repeat_frames;
	uint32_t zero_change_frames;
	uint32_t zero_first_frames;
	uint32_t zero_drawcnt_chg_frames;
	uint32_t draws_min;
	uint32_t draws_max;
	uint32_t draws_eq18;
	uint32_t draws_eq19;
	uint32_t draws_other;
	uint32_t zero_diff_or_mask;
	uint32_t zchg_sample_idx;
	struct s9_p1607_draw_meta zchg_sample;
	struct s9_p1607_draw_meta d19_sample;
	uint32_t ui_last_sid;
	uint32_t ui_last_fmt;
	uint16_t ui_last_w;
	uint16_t ui_last_h;
};

static inline uint64_t
s9_p1607_fnv_init(void)
{
	return 14695981039346656037ull;
}

static inline uint64_t
s9_p1607_fnv_u32(uint64_t h, uint32_t v)
{
	h ^= (uint64_t)(v & 0xffu);
	h *= 1099511628211ull;
	h ^= (uint64_t)((v >> 8) & 0xffu);
	h *= 1099511628211ull;
	h ^= (uint64_t)((v >> 16) & 0xffu);
	h *= 1099511628211ull;
	h ^= (uint64_t)((v >> 24) & 0xffu);
	h *= 1099511628211ull;
	return h;
}

static inline uint64_t
s9_p1607_fnv_bytes(uint64_t h, const void *ptr, size_t len)
{
	const uint8_t *p = (const uint8_t *)ptr;

	for (size_t i = 0; i < len; i++) {
		h ^= (uint64_t)p[i];
		h *= 1099511628211ull;
	}
	return h;
}

/*
 * Canonicalize equivalent display swapchain render targets while preserving
 * distinct offscreen IOSurface targets and raw non-IOSurface FBOs.
 */
static inline uint64_t
s9_p1607_hash_render_target(uint64_t h, uint32_t framebuffer, uint32_t colour,
    bool has_image, bool is_target, uint32_t img_sid, uint32_t img_w, uint32_t img_h,
    bool img_invert)
{
	if (framebuffer == 0u) {
		return s9_p1607_fnv_u32(h, P1607_RT_DEFAULT_FB);
	}
	if (has_image) {
		if (is_target && img_w >= 1000u && img_h >= 2000u) {
			h = s9_p1607_fnv_u32(h, P1607_RT_DISPLAY_SWAPCHAIN);
			h = s9_p1607_fnv_u32(h, img_w);
			h = s9_p1607_fnv_u32(h, img_h);
			h = s9_p1607_fnv_u32(h, img_invert ? 1u : 0u);
			return h;
		}
		h = s9_p1607_fnv_u32(h, P1607_RT_OFFSCREEN_SURF);
		h = s9_p1607_fnv_u32(h, is_target ? 1u : 0u);
		h = s9_p1607_fnv_u32(h, img_sid);
		h = s9_p1607_fnv_u32(h, img_w);
		h = s9_p1607_fnv_u32(h, img_h);
		h = s9_p1607_fnv_u32(h, img_invert ? 1u : 0u);
		return h;
	}
	h = s9_p1607_fnv_u32(h, P1607_RT_RAW_FBO);
	h = s9_p1607_fnv_u32(h, framebuffer);
	h = s9_p1607_fnv_u32(h, colour);
	return h;
}

static inline uint64_t
s9_p1607_hash_bound_tex(uint64_t h, uint32_t tex, bool has_image,
    uint32_t sid, uint32_t seed, uint32_t plane, uint32_t w, uint32_t h_px)
{
	if (has_image) {
		h = s9_p1607_fnv_u32(h, 1u);
		h = s9_p1607_fnv_u32(h, sid);
		h = s9_p1607_fnv_u32(h, seed);
		h = s9_p1607_fnv_u32(h, plane);
		h = s9_p1607_fnv_u32(h, w);
		h = s9_p1607_fnv_u32(h, h_px);
		return h;
	}
	h = s9_p1607_fnv_u32(h, 0u);
	h = s9_p1607_fnv_u32(h, tex);
	return h;
}

static inline bool
s9_p1607_is_video_surface(uint32_t pixfmt, uint32_t plane_count)
{
	return plane_count > 1u ||
	    pixfmt == 0x34323076u || /* '420v' */
	    pixfmt == 0x34323066u || /* '420f' */
	    pixfmt == 0x79343230u || /* 'y420' */
	    pixfmt == 0x78343230u || /* 'x420' */
	    pixfmt == 0x34323078u;   /* '420x' */
}

static inline void
s9_p1607_note_upload(struct s9_p1607_gl_diag *d, uint32_t sid, uint32_t seed,
    uint32_t pixfmt, uint32_t plane_count, uint32_t w, uint32_t h,
    uint64_t bytes, uint32_t src)
{
	if (s9_p1607_is_video_surface(pixfmt, plane_count)) {
		d->cur_vid_uploads++;
		if (src == P1607_UPLOAD_SRC_BIND) {
			d->cur_vid_bnd++;
		} else {
			d->cur_vid_att++;
		}
		bool seen = false;
		for (uint32_t i = 0; i < d->cur_vid_sid_n; i++) {
			if (d->cur_vid_sids[i] == sid) {
				d->cur_vid_seeds[i] = seed;
				seen = true;
				break;
			}
		}
		if (!seen && d->cur_vid_sid_n < P1607_MAX_VID_SIDS) {
			d->cur_vid_sids[d->cur_vid_sid_n] = sid;
			d->cur_vid_seeds[d->cur_vid_sid_n] = seed;
			d->cur_vid_sid_n++;
		}
	} else {
		d->cur_ui_uploads++;
		d->cur_ui_bytes += bytes;
		if (src == P1607_UPLOAD_SRC_BIND) {
			d->cur_ui_bnd++;
		} else {
			d->cur_ui_att++;
		}
		d->cur_ui_last_sid = sid;
		d->cur_ui_last_fmt = pixfmt;
		d->cur_ui_last_w = (uint16_t)(w > 65535u ? 65535u : w);
		d->cur_ui_last_h = (uint16_t)(h > 65535u ? 65535u : h);
	}
}

static inline void
s9_p1607_note_draw(struct s9_p1607_gl_diag *d, uint32_t draw_idx, uint64_t hash,
    uint32_t prog, uint32_t tex0, uint32_t sid0, uint32_t pixfmt0,
    uint32_t w0, uint32_t h0, uint32_t tris)
{
	if (draw_idx < P1607_MAX_TRACKED_DRAWS) {
		struct s9_p1607_draw_meta *m = &d->cur_draws[draw_idx];
		m->hash = hash;
		m->prog = prog;
		m->tex0 = tex0;
		m->sid0 = sid0;
		m->pixfmt0 = pixfmt0;
		m->w0 = (uint16_t)(w0 > 65535u ? 65535u : w0);
		m->h0 = (uint16_t)(h0 > 65535u ? 65535u : h0);
		m->tris = (uint16_t)(tris > 65535u ? 65535u : tris);
		m->valid = 1u;
		if (draw_idx + 1u > d->cur_draws_recorded) {
			d->cur_draws_recorded = draw_idx + 1u;
		}
	} else {
		if (d->cur_extra_draw_hash == 0u) {
			d->cur_extra_draw_hash = s9_p1607_fnv_init();
		}
		d->cur_extra_draw_hash = s9_p1607_fnv_u32(d->cur_extra_draw_hash, (uint32_t)hash);
		d->cur_extra_draw_hash = s9_p1607_fnv_u32(d->cur_extra_draw_hash, (uint32_t)(hash >> 32));
	}
}

static inline void
s9_p1607_finish_frame(struct s9_p1607_gl_diag *d, uint32_t draws, uint32_t tris,
    uint32_t clears, uint32_t total_uploads)
{
	if (d->frames == 0u || draws < d->draws_min) {
		d->draws_min = draws;
	}
	if (draws > d->draws_max) {
		d->draws_max = draws;
	}
	if (draws == 18u) {
		d->draws_eq18++;
	} else if (draws == 19u) {
		d->draws_eq19++;
	} else {
		d->draws_other++;
	}
	d->frames++;

	if (draws >= 19u && !d->d19_sample.valid && d->cur_draws[18].valid) {
		d->d19_sample = d->cur_draws[18];
	}

	uint32_t diff_mask = 0u;
	bool scene_changed = false;
	if (!d->prev_valid) {
		scene_changed = true;
	} else {
		if (draws != d->prev_draws || tris != d->prev_tris || clears != d->prev_clears ||
		    d->cur_draws_recorded != d->prev_draws_recorded ||
		    d->cur_extra_draw_hash != d->prev_extra_draw_hash) {
			scene_changed = true;
		}
		uint32_t n = d->cur_draws_recorded > d->prev_draws_recorded ?
		    d->cur_draws_recorded : d->prev_draws_recorded;
		if (n > P1607_MAX_TRACKED_DRAWS) {
			n = P1607_MAX_TRACKED_DRAWS;
		}
		for (uint32_t i = 0; i < n; i++) {
			bool differ = (i >= d->cur_draws_recorded) ||
			    (i >= d->prev_draws_recorded) ||
			    (d->cur_draws[i].hash != d->prev_draw_hash[i]);
			if (differ) {
				scene_changed = true;
				diff_mask |= (1u << i);
			}
		}
	}

	d->vid_att_uploads += d->cur_vid_att;
	d->vid_bnd_uploads += d->cur_vid_bnd;
	d->ui_att_uploads += d->cur_ui_att;
	d->ui_bnd_uploads += d->cur_ui_bnd;
	d->ui_bytes += d->cur_ui_bytes;
	if (d->cur_ui_uploads > 0u) {
		d->ui_last_sid = d->cur_ui_last_sid;
		d->ui_last_fmt = d->cur_ui_last_fmt;
		d->ui_last_w = d->cur_ui_last_w;
		d->ui_last_h = d->cur_ui_last_h;
	}

	if (d->cur_vid_uploads > 0u) {
		d->vid_frames++;
		if (d->cur_vid_sid_n > d->vid_sid_max) {
			d->vid_sid_max = d->cur_vid_sid_n;
		}
		if (d->cur_vid_sid_n == 1u) {
			d->vid_1sid_frames++;
		} else if (d->cur_vid_sid_n >= 2u) {
			d->vid_2plus_sid_frames++;
		}
		if (d->cur_vid_sid_n > 0u && d->cur_vid_uploads > d->cur_vid_sid_n * 2u) {
			d->vid_dup_upload_frames++;
		}
		if (d->cur_ui_uploads > 0u) {
			d->vid_plus_ui_frames++;
		}
		if (d->prev_vid_sid_n > 0u && d->cur_vid_sid_n > 0u) {
			bool all_sid_in_prev = true;
			bool all_seed_in_prev = true;
			for (uint32_t i = 0; i < d->cur_vid_sid_n; i++) {
				bool hit_sid = false;
				bool hit_seed = false;
				for (uint32_t j = 0; j < d->prev_vid_sid_n; j++) {
					if (d->cur_vid_sids[i] == d->prev_vid_sids[j]) {
						hit_sid = true;
						if (d->cur_vid_seeds[i] == d->prev_vid_seeds[j]) {
							hit_seed = true;
						}
						break;
					}
				}
				if (!hit_sid) {
					all_sid_in_prev = false;
					all_seed_in_prev = false;
					break;
				}
				if (!hit_seed) {
					all_seed_in_prev = false;
				}
			}
			if (all_sid_in_prev) {
				d->vid_same_prev_sid_frames++;
			}
			if (all_seed_in_prev) {
				d->vid_same_prev_seed_frames++;
			}
		}
		d->prev_vid_sid_n = d->cur_vid_sid_n;
		for (uint32_t i = 0; i < d->cur_vid_sid_n; i++) {
			d->prev_vid_sids[i] = d->cur_vid_sids[i];
			d->prev_vid_seeds[i] = d->cur_vid_seeds[i];
		}
	} else if (total_uploads > 0u) {
		d->ui_only_frames++;
	} else if (d->prev_valid && !scene_changed) {
		d->zero_repeat_frames++;
	} else {
		d->zero_change_frames++;
		if (!d->prev_valid) {
			d->zero_first_frames++;
		} else {
			if (draws != d->prev_draws) {
				d->zero_drawcnt_chg_frames++;
			}
			d->zero_diff_or_mask |= diff_mask;
			if (!d->zchg_sample.valid && diff_mask != 0u) {
				for (uint32_t i = 0; i < P1607_MAX_TRACKED_DRAWS; i++) {
					if ((diff_mask & (1u << i)) != 0u && d->cur_draws[i].valid) {
						d->zchg_sample_idx = i;
						d->zchg_sample = d->cur_draws[i];
						break;
					}
				}
			}
		}
	}

	/* Snapshot current frame as baseline for the next frame. */
	d->prev_valid = 1u;
	d->prev_draws = draws;
	d->prev_tris = tris;
	d->prev_clears = clears;
	d->prev_draws_recorded = d->cur_draws_recorded;
	d->prev_extra_draw_hash = d->cur_extra_draw_hash;
	for (uint32_t i = 0; i < d->cur_draws_recorded && i < P1607_MAX_TRACKED_DRAWS; i++) {
		d->prev_draw_hash[i] = d->cur_draws[i].hash;
	}

	/* Clear per-frame scratch. */
	d->cur_vid_uploads = 0u;
	d->cur_vid_att = 0u;
	d->cur_vid_bnd = 0u;
	d->cur_vid_sid_n = 0u;
	d->cur_ui_uploads = 0u;
	d->cur_ui_att = 0u;
	d->cur_ui_bnd = 0u;
	d->cur_ui_bytes = 0u;
	d->cur_ui_last_sid = 0u;
	d->cur_ui_last_fmt = 0u;
	d->cur_ui_last_w = 0u;
	d->cur_ui_last_h = 0u;
	d->cur_draws_recorded = 0u;
	d->cur_extra_draw_hash = 0u;
	memset(d->cur_draws, 0, sizeof(d->cur_draws));
}

static inline void
s9_p1607_reset_window(struct s9_p1607_gl_diag *d)
{
	d->frames = 0u;
	d->vid_frames = 0u;
	d->vid_1sid_frames = 0u;
	d->vid_2plus_sid_frames = 0u;
	d->vid_sid_max = 0u;
	d->vid_dup_upload_frames = 0u;
	d->vid_same_prev_sid_frames = 0u;
	d->vid_same_prev_seed_frames = 0u;
	d->vid_plus_ui_frames = 0u;
	d->vid_att_uploads = 0u;
	d->vid_bnd_uploads = 0u;
	d->ui_only_frames = 0u;
	d->ui_att_uploads = 0u;
	d->ui_bnd_uploads = 0u;
	d->ui_bytes = 0u;
	d->zero_repeat_frames = 0u;
	d->zero_change_frames = 0u;
	d->zero_first_frames = 0u;
	d->zero_drawcnt_chg_frames = 0u;
	d->draws_min = 0u;
	d->draws_max = 0u;
	d->draws_eq18 = 0u;
	d->draws_eq19 = 0u;
	d->draws_other = 0u;
	d->zero_diff_or_mask = 0u;
	d->zchg_sample_idx = 0u;
	memset(&d->zchg_sample, 0, sizeof(d->zchg_sample));
	memset(&d->d19_sample, 0, sizeof(d->d19_sample));
	d->ui_last_sid = 0u;
	d->ui_last_fmt = 0u;
	d->ui_last_w = 0u;
	d->ui_last_h = 0u;
}

#endif
