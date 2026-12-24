/*
 * libhakios.gl.dylib: an OpenGL ES implementation behind Darwin's EAGLContext, inside the window
 * server (backboardd; libhakios.dylib loads this when the image has it: build.sh GL=1).
 *
 * CoreAnimation's render server draws with Metal, or else with OpenGL ES, or else with its own
 * software rasterizer (CA::WindowServer::EAGLServer::renderer()). For OpenGL ES it makes an
 * EAGLContext of API 3 and asks six things of it, all of which are replaced here:
 *
 *   -initWithAPI:properties:   ours makes a context of the OpenGL ES library behind us
 *   -API                       3
 *   -setParameter:to:          noted
 *   -getMacroContextPrivate    a table of functions, called as entry(table[0], arguments...) at
 *                              the offsets of Darwin's own OpenGLES (src/eagl_slots.txt); ours is
 *                              made by mkeagl.py: each entry counts the call and passes it on,
 *                              except the ones written by hand below (my_gl...)
 *   -texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:
 *                              the texture bound to `target` is to show what the IOSurface holds
 *   -attachImage:toCoreSurface:invertedRender:
 *                              the texture bound to the target ("image") is to BE the IOSurface:
 *                              what is drawn into it (it becomes a framebuffer's colour
 *                              attachment) is the screen; or it is a picture to be shown
 *
 * A GPU's driver does the last two by using the IOSurface's memory as the texture's, and so it
 * is done here where the library can (hakios_gl_surface_texture(); surface_shared()): nothing
 * is copied, and a frame's end waits for the GPU. Where it cannot (a software driver, a surface
 * the GPU cannot address, a picture to be turned over) the texture is an ordinary one, filled
 * from the IOSurface when that has changed (its seed) and read back into it when a frame ends
 * (glFlush, glFinish), with nothing but OpenGL ES calls. Either way this file does not know
 * what draws: the library is reached through its gl* functions and the functions of hakios.gl.h.
 *
 * Where CoreAnimation relies on Darwin's library being what it is, this stands in between:
 * blue-first pixels into a texture called GL_RGBA (internal_format()), shaders that read
 * textures at coordinates in pixels (my_glShaderSource()), and draws made with no program
 * (plain_draw_begin()).
 *
 * What CoreAnimation asks of OpenGL ES is written down as it goes (the log lines "hakios-gl:"):
 * strings and limits it reads, texture formats and sizes, calls and triangles per frame. More
 * with the kernel's boot-args: gltrace=FIRST-LAST writes down every call of those frames (lines
 * "gl:"; with each draw what it is made of -- the texture, the first corners -- and after it a
 * pixel or two of the framebuffer; gltrace_lit=1: and how much of the framebuffer is not black);
 * gltrace_at=SECONDS does so for the first frame that long after the window server started,
 * gltrace_draws=N for the first frame after one of N draws, gltrace_function=N[,K] for the frame
 * after the Kth draw CoreAnimation makes of its function N with no program, gltrace_frames=N for
 * N frames from any of them on; gltrace_place=X0,Y0,X1,Y1 writes down, of those frames, only the draws whose corners
 * reach into that rectangle, a line each (lines "gl-at:"; writing everything down is slow, and a
 * window server that is slow draws other frames), gltrace_look=1 adds the pixel each of them
 * left in the middle of itself; gltrace_shaders=1 writes down the text of the shaders of every
 * program a traced draw uses, the first time it draws, gltrace_uniforms=1 what every traced draw
 * gave its program, by the names the shaders use, gltrace_corners=N how many of a draw's corners
 * to write down (twelve by default); glcensus=1 keeps count of the draws CoreAnimation makes with no
 * program and of the functions it asks for in vain (see census_draw()); glshaders=1 writes down
 * the text of every shader, glshow=TEXTURE (or WxH, with glshow_part=W,H and glshow_zoom=N) puts that texture over the corner of the picture, glplain=0 leaves the
 * draws without a program alone, glskip=N[,N...] leaves out the draws of those programs (see skip_draw()), glcopy=1 copies every IOSurface as if the library could not
 * share one, glsurfaces=N and glsurfaces_mb=N bound the table of textures that stand for IOSurfaces
 * (4096 of them, 512 MB of surfaces held, by default: see image_room()), glwait=1 waits for the GPU at the end of every frame and glwait=0 never (see
 * wait_for_frames), glfetch=0 keeps EXT_shader_framebuffer_fetch from CoreAnimation (see
 * fetch_offered), glgroup=0 leaves vibrant layers inside groups as they were (see group_draw_begin()), glprecision=0 leaves the shaders' "lowp" and "mediump" as they are (see all_highp), glenv=NAME=VALUE puts that into the environment for the library to find
 * (its own switches: FD_MESA_DEBUG=sysmem, say), vblur=0 blurs nothing whose radius varies and
 * vblur=2 paints such blurs by their masks instead (see vblur_on), glframes=1 writes a line for
 * every frame (see frame_end()), glpace=0 waits for every frame the host shows itself (see
 * pace_frames), glerrors=1 asks for an error after every call for the first 600 frames and
 * glerrors=2 for as long as the window server runs (see check_errors).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <pthread.h>
#include <IOSurface/IOSurfaceRef.h>
#include <libkern/OSByteOrder.h>
#include <mach/mach_time.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "hakios.gl.h"
#include "p1564_upload.h"
#include "gl_stage_stats.h"   /* opt-in glstage=1: host-side GLES/scanout timing buckets */
#include "s9_p4_frame_stats.h" /* runtime P4: passive frame/input evidence, no frame skipping */
#include "s9_p5_frame_lab.h"  /* P5: bounded frame origin/proxy + wake burst (no new GL calls) */
#include "s9_p66_frame_bucket.h" /* P6.6 non-invasive target/damage-candidate classification */
#include "s9_p611_hash_diag.h"   /* P6.11 existing surface_changed() path attribution */
#include "s9_p612_output_diag.h" /* P6.12 EAGL vs display fps telemetry */
#include "s9_gl_cost.h"       /* opt-in glcost=1: time/count EAGL slot calls, no GL changes */
#include "s9_p122_frame_diag.h" /* P12.2 runtime profile histograms, 60-frame bounded */
#include "s9_p1279_gl.h"
#include "s9_p1607_gl_diag.h"
#include "s9_p1608_opt.h"
#include "s9_p1543_wake.h"
#include "s9_p12711_fallback.h"
#include "s9_g2_bind.h"       /* opt-in g2_bind=1: skip proven redundant native texture binds */
#include "s9_gl_diag.h"       /* opt-in glpath=1/glhash=1: sampled CPU path timings */
#include "s9_ioshash4.h"      /* P0: four independent hash lanes, exact scalar reference */
#include "metalvk/s9_bootarg_flag.h"

/* ---- OpenGL ES: the types, the few names used here, the library's functions --------------------- */

typedef unsigned int GLenum, GLbitfield, GLuint;
typedef int GLint, GLsizei, GLfixed, GLclampx;
typedef unsigned char GLboolean, GLubyte;
typedef signed char GLbyte;
typedef short GLshort;
typedef unsigned short GLushort, GLhalf;
typedef float GLfloat, GLclampf;
typedef double GLdouble, GLclampd;
typedef char GLchar;
typedef void GLvoid;
typedef long GLintptr, GLsizeiptr;
typedef int64_t GLint64;
typedef uint64_t GLuint64;
typedef struct __GLsync *GLsync;
typedef void *GLeglImageOES;
typedef void (*GLDEBUGPROC)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar *, const void *);
typedef GLDEBUGPROC GLDEBUGPROCKHR;

#define GL_TRIANGLES                    0x0004
#define GL_TRIANGLE_STRIP               0x0005
#define GL_TRIANGLE_FAN                 0x0006
#define GL_UNPACK_ROW_LENGTH            0x0cf2
#define GL_UNPACK_ALIGNMENT             0x0cf5
#define GL_PACK_ROW_LENGTH              0x0d02
#define GL_PACK_ALIGNMENT               0x0d05
#define GL_TEXTURE_2D                   0x0de1
#define GL_UNSIGNED_BYTE                0x1401
#define GL_RGBA                         0x1908
#define GL_VENDOR                       0x1f00
#define GL_RENDERER                     0x1f01
#define GL_VERSION                      0x1f02
#define GL_EXTENSIONS                   0x1f03
#define GL_TEXTURE_BINDING_2D           0x8069
#define GL_TEXTURE0                     0x84c0
#define GL_ACTIVE_TEXTURE               0x84e0
#define GL_BGRA                         0x80e1
#define GL_INFO_LOG_LENGTH              0x8b84
#define GL_COMPILE_STATUS               0x8b81
#define GL_LINK_STATUS                  0x8b82
#define GL_SHADING_LANGUAGE_VERSION     0x8b8c
#define GL_FRAGMENT_SHADER              0x8b30
#define GL_TEXTURE                      0x1702
#define GL_READ_FRAMEBUFFER             0x8ca8
#define GL_DRAW_FRAMEBUFFER             0x8ca9
#define GL_READ_FRAMEBUFFER_BINDING     0x8caa
#define GL_DRAW_FRAMEBUFFER_BINDING     0x8ca6
#define GL_COLOR_BUFFER_BIT             0x4000
#define GL_NEAREST                      0x2600
#define GL_LINES                        0x0001
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE 0x8cd0
#define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME 0x8cd1
#define GL_COLOR_ATTACHMENT0            0x8ce0
#define GL_FRAMEBUFFER_COMPLETE         0x8cd5
#define GL_FRAMEBUFFER                  0x8d40
#define GL_SYNC_GPU_COMMANDS_COMPLETE   0x9117
#define GL_SYNC_FLUSH_COMMANDS_BIT      0x00000001

#define VBLUR_LEVELS    8               /* levels of a blur whose radius varies, the picture itself included */
#define VBLUR_CHAINS    6               /* ... such blurs kept track of at a time */

struct eagl;
static int eagl_tracing;                /* this frame's calls are written down (boot-arg gltrace=FIRST-LAST) */
static int frame_lines;                 /* boot-arg glframes=1: a line for every frame (see frame_end()) */
static int latency_lines;               /* boot-arg touch_lat=1: when every frame began and ended (see frame_end()) */
static uint64_t slow_calls_us;          /* boot-arg glslow=US: a line for every call that takes longer (eagl_leave()) */
static uint64_t call_began_us;          /* (when the call in progress began) */
static uint64_t now_us(void);
static void eagl_trace(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void eagl_trace_floats(const float *values, int count);
static void eagl_enter(struct eagl *e, unsigned offset);
static void eagl_leave(struct eagl *e, unsigned offset);
static long eagl_missing(void *context, unsigned offset);
#define EAGL_ENTER(context, offset)     eagl_enter(context, offset)
#define EAGL_LEAVE(context, offset)     eagl_leave(context, offset)

#define EAGL_GEN_DECLARATIONS
#include "eagl_gen.h"
#undef EAGL_GEN_DECLARATIONS

static void
say(const char *format, ...)
{
	char line[1024];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 1) {
		n = sizeof(line) - 1;
	}
	write(2, line, (size_t)n);
}

static void
eagl_trace(const char *format, ...)
{
	char line[512] = "gl: ";
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line + 4, sizeof(line) - 4, format, ap) + 4;
	va_end(ap);
	write(2, line, n > (int)sizeof(line) - 1 ? sizeof(line) - 1 : (size_t)n);
}

static void
eagl_trace_floats(const float *values, int count)
{
	char line[512] = "gl:    ";
	int n = 7;

	for (int i = 0; i < count && i < 16 && n < 480; i++) {
		n += snprintf(line + n, sizeof(line) - (size_t)n, " %g", (double)values[i]);
	}
	line[n++] = '\n';
	write(2, line, (size_t)n);
}

static uint64_t
now_us(void)
{
	static mach_timebase_info_data_t base;

	if (base.denom == 0) {
		mach_timebase_info(&base);
	}
	return mach_absolute_time() * base.numer / base.denom / 1000;
}

/* ---- a context -------------------------------------------------------------------------------- */

#define SLOTS           0x440           /* entries of the table: more than Darwin's has (checked below) */

/* (a vibrant layer inside a group: see group_draw_begin()) */
#define GROUP_TEXTURES  8192
enum { GROUP_NONE, GROUP_FRESH, GROUP_VIBRANT };
struct group_texture {
	uint8_t state;                  /* GROUP_FRESH: cleared, nothing drawn in it since; GROUP_VIBRANT: a vibrant layer's coverage */
	GLfloat colours[20];            /* ... and that layer's colour matrix */
};
static int group_vibrant_on = 1;        /* boot-arg glgroup=0 */
static unsigned group_covered, group_laid, group_flattened;    /* (glframes=1) this frame's */

/* A texture that stands for an IOSurface. */
struct image {
	GLuint texture;
	IOSurfaceRef surface;
	bool target;                    /* drawn into (attachImage) rather than shown (texImageIOSurface) */
	bool invert, drawn;
	bool shared;                    /* the texture is the surface's memory: nothing to copy */
	GLuint mirror;                  /* a texture that is the surface's memory, which the GPU copies the frame into (blit_targets) */
	bool wrapped;                   /* the surface is memory of somebody's with a surface made around it */
	bool alpha_first;               /* its pixels are opacity, blue, green, red in memory: see my_attachImage() */
	bool painted;                   /* something has been drawn into it (it is a target in fact, not only in name) */
	unsigned looked;                /* ... the frame in which that memory was last looked at, */
	uint64_t sum;                   /* ... and what it added up to */
	bool p1231_hash4_sum;           /* digest scheme; change forces conservative refresh */
    bool p12710_hash_seen,p12710_baseline_stale,p13_uploaded;
    unsigned p12710_import_status,p12710_import_reason;
    uint64_t p12710_hash_bytes,p12710_hash_us;
    unsigned p12710_hash_n;
    uint8_t *p11_shadow;
    size_t p11_shadow_bytes;
    bool p11_shadow_valid,p11_force_refresh,p11_hash_pending_upload,p12_upload_ok;
    struct s9_p11_history p11_history;
	unsigned unchanged;             /* ... and how many looks in a row found it the same (surface_changed()) */
	GLenum to, internal, format, type;
	uint32_t plane, seed;
	GLsizei width, height;
	unsigned used;                  /* the frame it was last bound or made in (image_evict(): least recently used goes first) */
	size_t bytes;                   /* its surface's size (what the table holds alive: IMAGE_BYTES) */
};

struct eagl {
	void *table[SLOTS];             /* [0] is the context itself: what every entry gets as its first argument */
	id object;                      /* the EAGLContext */
	struct hakios_gl *gl;
	unsigned long api;
	struct image *images;           /* the textures that stand for IOSurfaces (image_new()), image_room of them made room for */
	unsigned image_count, image_room, image_most;
	int32_t *image_index;           /* ... and where each is, by texture name: open addressing (image_slot()) */
	unsigned index_room, index_taken;       /* (taken: entries and tombstones) */
	uint64_t image_bytes;           /* the sizes of their surfaces, together */
	struct image_counts {           /* what has happened to the table since the last line about it (image_report()) */
		unsigned made, deleted, released, respecified, evicted, untracked, refills;
		uint64_t refill_bytes;
	} image_counts;
	uint64_t image_said;            /* when that line was written (now_us()) */
	GLuint framebuffer;             /* the one bound */
	GLuint colour;                  /* ... and the texture that is its colour attachment (0: none, or no texture) */
	GLuint reader;                  /* a framebuffer of ours, to read a texture back */
	GLuint writer;                  /* ... and one to copy a frame into its surface with (blit_targets) */
	GLuint program;                 /* the one in use, as CoreAnimation has it */
	GLuint plain, lookup;           /* programs of ours for when that is none (plain_draw_begin()) */
	GLint plain_matrix, plain_textured, lookup_matrix;
	GLuint vibrant, masking;        /* two more: what a colour matrix does to what is behind, and to the layer */
	int blended;                    /* blending is off for such a draw, to be put back after it */
	bool no_vibrant;                /* the first of the two could not be made */
	GLint vibrant_matrix, vibrant_colours, masking_matrix, masking_colours;
	GLbitfield unclear;             /* a glClear put off until the next draw (clear_now()), and what it was to be made with */
	GLint unclear_box[4];
	GLfloat unclear_colour[4];
	GLboolean unclear_boxed;
	struct group_texture *groups;   /* CoreAnimation's textures: which are groups with a vibrant layer in them (group_draw_begin()) */
	GLuint group_cover, group_over, group_flat;     /* ... and our programs for them */
	bool group_failed;
	GLint group_cover_matrix, group_cover_texmat, group_over_matrix, group_over_texmat, group_over_colours;
	GLint group_flat_matrix, group_flat_colour;
	GLboolean group_blend;          /* the blending a draw of those had, to be put back after it */
	GLint group_blend_func[4];
	GLuint box;                     /* and one that makes a picture eight times smaller */
	GLint box_matrix, box_places;
	GLuint blur4;                   /* and for the four samples of a shadow's blur (blur4_fragment) */
	GLint blur4_matrix, blur4_places;
	GLuint halve, vblur;            /* and two for the blur whose radius varies (vblur_level(), vblur_draw_begin()) */
	GLint halve_texel, vblur_matrix, vblur_radius, vblur_levels, vblur_normalize, vblur_paint;
	struct vblur_chain {
		GLuint picture;         /* CoreAnimation's texture, the first level (0: unused) */
		GLsizei width, height;
		GLuint level[VBLUR_LEVELS], framebuffer[VBLUR_LEVELS];  /* ours, from the second on (index 1 up) */
		GLsizei level_width[VBLUR_LEVELS], level_height[VBLUR_LEVELS];
		int made;               /* how many levels are made of the present picture, the first included */
		unsigned used;          /* the frame it was last used in */
	} chains[VBLUR_CHAINS];
	bool vblur_bound;               /* a draw of ours has textures of its own on units 2 to 5 */
	unsigned unit;                  /* the texture unit being spoken of */
	GLuint bound[8];                /* the 2D texture bound to each of the first units */
	const GLfloat *matrix;          /* where CoreAnimation keeps the matrix it gives its programs */
	struct {
		const void *pointer;
		GLsizei stride;
		GLint size;
		GLenum type;
	} arrays[8];                    /* the vertex arrays, as given */
	bool in_frame;
	struct {                        /* what the line a frame gets with glframes=1 says (frame_end()) */
		bool taken, boxed;      /* the first draw or clear into the display's picture seen; scissored */
		GLint box[4];
		uint32_t surface;       /* that picture's IOSurface */
		unsigned vrd, vrb, into_display;
		unsigned solid_spans, blended_spans;    /* line draws into it with blending off and on (glyphs' spans) */
		unsigned solid_ends, blended_ends;      /* ... and their lines' ends */
		unsigned other_spans, other_ends;       /* line draws into other targets */
	} line;
	/* a frame's worth */
	unsigned calls, draws, triangles, uploads, clears, last_draws;
	uint64_t upload_bytes, began, attaching, flushing;
	/* everything so far */
	unsigned frames, shaders, programs, errors, shared, refused, paced;
	uint64_t all_calls, all_draws, all_triangles, readback_us, wait_us, attach_us, flush_us, frame_us;
	unsigned most_calls, most_triangles;
	struct s9_gl_stage_stats glstage;       /* 60-frame buckets, no per-frame console writes */
	struct s9_p4_frame_window p4_window; /* P4: read-only per-frame evidence */
	struct s9_p5_frame_group p5_window; /* P5: bounded aggregate/wake samples */
	uint64_t p5_last_frame_end_us;
	uint32_t p5_group_phase,p5_group_mode,p5_large_target_draws,p5_other_draws;
	uint32_t p4_checked, p4_same, p4_changed, p4_skipped;
	uint32_t p4_window_phase, p4_window_mode;
	uint64_t p4_last_frame_end_us;
	struct s9_gl_cost glcost;               /* grouped GL slot timings; reset every 60 frames */
	struct s9_p122_frame_window p122_window;
    struct s9_p1279_gl p1279;
    struct s9_p1607_gl_diag p1607;
    uint8_t p1608_panfrost_state;           /* 0=unknown, 1=other, 2=OSMesa/Panfrost */
    GLfloat p1607_mat[16];
    uint32_t p1607_mat_meta;
    uint8_t p1607_mat_valid, p1607_upload_src;
    struct s9_p1543_wake p1543;
    uint64_t p11_poll_us,p1539_policy_shared,p1539_policy_reads;
    uint64_t p1542_policy_local,p1542_policy_contended,p1542_policy_expired,p1542_policy_ineligible,p1542_policy_failed;
    uint64_t p1552_policy_pairs,p1552_policy_fallback,p1552_unpack_elided,p1552_shared_elided;
    unsigned p11_mode,p12_epoch;
    unsigned p1522_hash_stride,p1522_hash_serial,p1524_gl_epoch;
    unsigned p1526_diag_serial,p1526_p611_serial;
    struct {
        uint64_t hash_n,hash_bytes,timed_n,timed_bytes,timed_us,mandatory,stride_hits,diag_suppressed,p611_suppressed;
        uint64_t compares,equal,compare_bytes,compare_us,snapshots,snapshot_bytes,snapshot_us;
    } p1524_gl;
    GLenum p12_saved_error;
    uint64_t p1279_delete_seen,p1279_cpu_wall_start,p1279_cpu_thread;
    bool p1279_sample;
    unsigned p1279_native_unit;
	uint64_t p122_cpu_began_us;
	uint64_t p123_first_ticks;
	bool p122_cpu_sample_valid;
	unsigned p122_mode_seen;
	unsigned p1231_hash_mode;
	bool p127542_g2;
	uint64_t p1231_poll_us;
	uint64_t p124_verify_at;
	unsigned p124_verify_skipped,p124_migrations;
	uint64_t p124_create_us,p124_remove_us,p124_create_serial,p124_remove_serial;
	unsigned p124_create_n,p124_remove_n,p124_create_samples,p124_remove_samples;
	struct s9_p66_bucket p66;            /* P6.6 60-frame target/damage evidence */
	uint32_t p66_group_phase,p66_last_mode;
	uint64_t p66_last_frame_end_us;
	struct s9_p611_window p611; /* 60-frame existing checksum accounting */
	uint64_t p611_hash_serial;
	uint32_t p611_last_mode,p611_last_phase;
	struct s9_p612_tracker p612;
	uint32_t p612_last_mode,p612_last_phase;
	struct s9_g2_state g2;                  /* driver binding truth cache; all raw binds invalidate */
	bool g2_fault;                          /* any verification mismatch fails this context closed */
	struct s9_gl_diag diag;                 /* sampled path timings, read-only diagnostics */
	uint32_t p0_hashes,p0_verified,p0_mismatch,p0_scalar;
    uint64_t p1550_duplicate,p1550_unrolled,p1550_unrolled_bytes,p1550_timed_bytes,p1550_timed_us;
	uint64_t p0_serial;                    /* verification schedule across 60-frame windows */
	const char *sources[256];       /* the text of the shaders being made, by name (modulo this) */
	bool fragment[256];             /* ... and which of the two kinds each is */
	unsigned plain_said;
};

static uint32_t p4_mode_cached, p4_phase_cached; /* periodic sysctl reads: no P4 bootarg */
static uint32_t p5_mode_cached, p5_phase_cached; /* P5 runtime sysctl; read once per 60 frames */
static uint32_t p6_ca_cached,p6_phase_cached; /* P6.5 independent observer; 60-frame cadence */
static uint32_t p66_mode_cached,p67_mode_cached,p611_mode_cached,p612_mode_cached; /* runtime read-only; 60-frame refresh */
static int glstage_on;                       /* boot-arg glstage=1: 60-frame timing aggregates */
static int glcost_on;                        /* boot-arg glcost=1: per-slot CPU wall timing */
static bool p1279_gl_on,p1543_wake_on,p1550_render_on,p1551_render_on,p1552_render_on,p1562_route_on,p1564_upload_on,p1565_mirror_on,p1570_upload_on;
static void p1562_route_report(unsigned sid){
    static unsigned reports;
    if(!p1562_route_on || __atomic_fetch_add(&reports,1u,__ATOMIC_RELAXED)>=16u)return;
    uint64_t (*route)(int)=(uint64_t (*)(int))dlsym(RTLD_DEFAULT,"OSMesaHakiosRouteStatus");
    Dl_info info={0};
    uint64_t v=route?route(1):0;
    if(route)dladdr((void *)route,&info);
    say("p1562-drm-route: sid=%u marker=%04x selector=%02x backend=%u noop=%u real_call=%u valid=%u raw=%08x image=%s scope=actual_bridge_reply\n",
        sid,(unsigned)(v>>16)&0xffffu,(unsigned)(v>>8)&0xffu,(unsigned)(v>>4)&3u,
        (unsigned)(v>>3)&1u,(unsigned)(v>>2)&1u,(unsigned)v&1u,(unsigned)(v>>32),
        info.dli_fname?info.dli_fname:"missing");
}
static unsigned p1543_context_serial;
static uint64_t p11_shadow_used;
static unsigned p11_sampling_retired;
static uint64_t p1279_delete_epoch;
static int p122_enabled;                      /* boot-arg p122=1; runtime mode controls ONLY diagnostics */
static bool p127542_g2_available,p1277_g2_available;
static int g2_bind_on;                        /* boot-arg g2_bind=1, otherwise legacy code path */
static int g2_verify_on;                      /* boot-arg g2_verify=1: sample actual GL binding */
static int g21_diag_on;                       /* boot-arg g21_diag=1: G2 reasons, even with skipping OFF */
static int g2_track_on;                       /* g21_diag or g2_bind */
static int glpath_on;                         /* boot-arg glpath=1: 1/16 bind+draw time breakdown */
static int glhash_on;                         /* boot-arg glhash=1: 1/16 IOSurface checksum timing */
static int p0hash_on;                         /* boot-arg p0hash=1: 4-lane all-byte checksum */
static int p0verify_on;                       /* boot-arg p0verify=1: verify 1/128 with scalar 4-lane checksum */
static int p0hash_disabled;                   /* fail closed if optimized and scalar checksums disagree */
static __thread unsigned g2_forwarding;      /* distinguishes forwarded external binds from internal raw binds */
static __thread uint64_t glcost_begun[8];    /* nested-safe, avoids cross-thread start timestamp races */
static __thread unsigned glcost_depth;
static unsigned trace_first, trace_last;        /* the frames whose calls are written down */
static uint64_t trace_at;                       /* ... or the first frame from this time on (now_us()) */
static unsigned trace_draws;                    /* ... or the first frame after one of so many draws */
static unsigned trace_frames = 1, trace_left;   /* ... and how many frames from there on */
static int trace_lit;                           /* boot-arg gltrace_lit=1: count the lit pixels after every traced draw (slow) */
static int trace_function = -1, trace_function_after = 1;       /* boot-arg gltrace_function=N[,K]: the frames after the Kth draw ... */
static int trace_function_met;                                  /* ... CoreAnimation makes of its function N with no program */
static float trace_place[4];                    /* boot-arg gltrace_place=X0,Y0,X1,Y1: of those frames, only the draws that touch this */
static int trace_placed, trace_placing;         /* ... is set; ... and this frame is one of them */
static int trace_look;                          /* boot-arg gltrace_look=1: ... and what each of them left in the middle of itself */
static int trace_shaders;                       /* boot-arg gltrace_shaders=1: the text of the shaders of every program that draws */
static int trace_uniforms_on;                   /* boot-arg gltrace_uniforms=1: and what every traced draw gave its program */
static GLsizei trace_corners = 12;              /* boot-arg gltrace_corners=N: how many corners of a traced draw to write down */
static float trace_middle[2];                   /* ... which is here, as CoreAnimation counts */
static int trace_listed;                        /* the draw at hand is one of them */
static int all_shaders;                         /* boot-arg glshaders=1: the text of every shader, not of the first two */
static struct group_texture *group_of(struct eagl *e, GLuint texture);
static __thread struct eagl *current;
/* The GLES shim has internal raw glBindTexture calls for blur, mirror and
 * inspection. Their binding changes MUST invalidate our fast-path snapshot,
 * including the calls from frame_end, or it could skip a required bind. */
/* At most one thread CPU clock sample per 16 frames. If iOS does not
 * expose CLOCK_THREAD_CPUTIME_ID, report zero samples, never guess. */
static int
p122_thread_cpu_us(uint64_t *value)
{
#if defined(CLOCK_THREAD_CPUTIME_ID)
    struct timespec ts;
    if(!p1279_gl_on && clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts)==0){
        *value=(uint64_t)ts.tv_sec*1000000ull+(uint64_t)ts.tv_nsec/1000ull;
        return 1;
    }
#endif
    if(!p1279_gl_on)return 0;
    /* Same render thread; no suspend, no stack sampling. */
    thread_t self=mach_thread_self();
    if(self==MACH_PORT_NULL)return 0;
    thread_basic_info_data_t basic;
    mach_msg_type_number_t n=THREAD_BASIC_INFO_COUNT;
    kern_return_t kr=thread_info(self,THREAD_BASIC_INFO,(thread_info_t)&basic,&n);
    mach_port_deallocate(mach_task_self(),self);
    if(kr!=KERN_SUCCESS || n<THREAD_BASIC_INFO_COUNT || basic.user_time.seconds<0 || basic.system_time.seconds<0)return 0;
    *value=((uint64_t)basic.user_time.seconds+(uint64_t)basic.system_time.seconds)*1000000ull+
        (uint64_t)basic.user_time.microseconds+(uint64_t)basic.system_time.microseconds;
    return 1;
}
static void s9_g2_internal_bind(GLenum target, GLuint name) {
	if (g2_track_on && current) {
		/* A validated forwarded bind changes just its own unit. Internal
         * binds may temporarily select an untracked native unit. */
        s9_g2_forward(&current->g2,p1279_gl_on,g2_forwarding,current->p1279_native_unit,current->unit);
	}
	glBindTexture(target, name);
}
static void s9_g2_internal_delete(GLsizei count, const GLuint *names) {
	if (g2_track_on && current) {
		s9_g2_invalidate(&current->g2);
		current->g2.raw_deletes++;
        if(p1279_gl_on)__atomic_add_fetch(&p1279_delete_epoch,1,__ATOMIC_RELEASE);
	}
	glDeleteTextures(count, names);
}
static void p1279_active_texture(GLenum unit){
    glActiveTexture(unit);
    if(p1279_gl_on && current){
        current->p1279_native_unit=unit>=GL_TEXTURE0 && unit<GL_TEXTURE0+S9_G2_UNITS?(unsigned)(unit-GL_TEXTURE0):UINT_MAX;
        if(current->p1279_native_unit==UINT_MAX)s9_g2_invalidate(&current->g2);
    }
}
#define glActiveTexture p1279_active_texture
#define glBindTexture s9_g2_internal_bind
#define glDeleteTextures s9_g2_internal_delete
static void p1279_flush(void){if(p1279_gl_on && current)current->p1279.flush_n++;glFlush();}
static void p1279_finish(void){if(p1279_gl_on && current)current->p1279.finish_n++;glFinish();}
#define glFlush p1279_flush
#define glFinish p1279_finish
static struct eagl *contexts[8];
static uint32_t slot_calls[SLOTS];
/*
 * Boot-arg glerrors=1: ask the library for an error after every call, for the first 600 frames;
 * glerrors=2: for as long as the window server runs. Each is a round trip to the host: on by default,
 * they made the first 600 frames after a boot -- the first minute -- crawl (3,600 a second).
 */
static int check_errors;
static int keep_checking;
static int share_surfaces = 1;          /* boot-arg glcopy=1: 0 */
/*
 * A frame is not drawn into its surface's memory but into a texture of the library's own, and the
 * GPU copies it into the surface at the frame's end (one blit; the display's driver waits for that
 * submission, as it waited for the frame's last draw). Drawn into the surface's memory directly,
 * frames came out with parts of them missing, every other frame for a while -- Control Center's
 * modules, the home screen's icons -- where CoreAnimation reads the picture it is drawing to draw
 * over it (EXT_shader_framebuffer_fetch, the colour matrix over what is behind: our vibrant program);
 * a texture of the library's own does not show that, as a copy by the processor did not (glcopy=1).
 * Boot-arg glblit=0: the surface's memory, as before.
 */
static int blit_targets = 1;
/*
 * A frame that is handed to the display must have been drawn. The display's driver waits for
 * the GPU itself before it puts a surface on the panel, on a thread of its own, and says so in
 * the registry ("HakiosWaitsForGPU"); the window server is then at its next frame meanwhile.
 * With a driver that does not, the frame is waited for here (glFinish). Boot-arg glwait=1:
 * here in any case; glwait=0: nowhere, to see what the waiting costs (and frames half drawn).
 */
static int wait_for_frames = 1;
static int sync_frames = 1;             /* boot-arg glsync=0 (a test): a frame's end does not push what Mesa holds back (frame_end()) */
/*
 * A frame the host shows itself (hakios_gl_present: SCGPU) need not be waited for: the host runs
 * the stream in order and puts it on the screen after its draws. Its end waits only until the host
 * has taken in the frame before (hakios_gl_pace), so the window server makes the next frame while the
 * host draws this one -- the two took turns, each idle while the other worked -- and stays at most a
 * frame ahead. Boot-arg glpace=0: waited for, as before.
 */
static int pace_frames = 1;
/*
 * EXT_shader_framebuffer_fetch -- a fragment shader reads the pixel it is about to write -- is
 * what CoreAnimation draws a number of things with where the library offers it: the shadows
 * under the home screen's labels, when they are of the kind that darkens only what is light,
 * are quads that read the picture and write it back, and a colour matrix over what is there
 * (the Search field's text) is one draw instead of a copy and a draw. Without the extension
 * CoreAnimation does the same with what OpenGL ES always has, at four times the submissions
 * for a home screen. (Mesa's driver for this GPU drew the first triangle of each such quad
 * with pixels of another tile, fragments of other icons under the labels, until it was given a
 * flush before the first draw that reads the picture after one that does not:
 * tools/mesa/freedreno-darwin.patch, fd6_draw.cc.) Boot-arg glfetch=0 keeps the extension from
 * CoreAnimation, to see the difference.
 */
static int fetch_offered = 1;

#define GL_SCISSOR_TEST                 0x0c11
#define GL_SCISSOR_BOX                  0x0c10
#define GL_COLOR_CLEAR_VALUE            0x0c22

static const char *eagl_slot_name(unsigned offset);
static void census_report(void);
static void clear_now(struct eagl *e);

static void
eagl_enter(struct eagl *e, unsigned offset)
{
	if (current != e) {
        bool ok=hakios_gl_make_current(e->gl);
        if (!ok) {
            say("hakios-gl: the context cannot be made this thread's\n");
            if(p1279_gl_on)e->g2_fault=true;
        }
        if(p1279_gl_on){
            s9_g2_invalidate(&e->g2);
            GLint unit=-1;if(ok)glGetIntegerv(GL_ACTIVE_TEXTURE,&unit);
            e->p1279_native_unit=unit>=(GLint)GL_TEXTURE0 && unit<(GLint)(GL_TEXTURE0+S9_G2_UNITS)?(unsigned)(unit-GL_TEXTURE0):UINT_MAX;
        }
        current = e;
	}
	if (glcost_on || (p1279_gl_on && e->p1279_sample) || __atomic_load_n(&p67_mode_cached,__ATOMIC_RELAXED)) {
		unsigned depth = glcost_depth++;
		if (depth < sizeof(glcost_begun) / sizeof(glcost_begun[0]))
			glcost_begun[depth] = now_us();
	}
	slot_calls[offset / 8]++;
	e->calls++;
	if (slow_calls_us != 0) {
		call_began_us = now_us();
	}
}

static void
eagl_leave(struct eagl *e, unsigned offset)
{
	GLenum error;

	if (check_errors && offset != 0x338 && (error = glGetError()) != 0) {
		if (e->errors++ < 60) {
			say("hakios-gl: %s: error %#x\n", eagl_slot_name(offset), error);
		}
	}
	if (glcost_depth != 0) { /* close any start even after frame-end mode refresh */
		unsigned depth = --glcost_depth;
		if (depth < sizeof(glcost_begun) / sizeof(glcost_begun[0])) {
			uint64_t ended = now_us(), began = glcost_begun[depth];
			if (ended >= began) s9_gl_cost_add(&e->glcost, offset, ended - began);
		}
	}
	if (slow_calls_us != 0) {
		uint64_t now = now_us();

		/* "tl: slow NAME US at US, frame N": a call that took long, and when it ended (tools/frames.py) */
		if (now - call_began_us >= slow_calls_us) {
			say("tl: slow %s %llu at %llu, frame %u%s\n", eagl_slot_name(offset), now - call_began_us, now, e->frames + 1,
			    e->in_frame ? "" : " (before its first draw)");
		}
	}
}

/* An entry the library has no function for: say so, once an entry. */
static long
eagl_missing(void *context, unsigned offset)
{
	struct eagl *e = context;

	eagl_enter(e, offset);
	if (slot_calls[offset / 8] == 1) {
		say("hakios-gl: CALLED AND NOT THERE: entry %#x, %s\n", offset, eagl_slot_name(offset));
	}
	if (glcost_depth) eagl_leave(e, offset);  /* balance the diagnostic timer stack */
	return 0;
}

static struct eagl *
context_of(id object)
{
	for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
		if (contexts[i] != NULL && contexts[i]->object == object) {
			return contexts[i];
		}
	}
	return NULL;
}

/* ---- what CoreAnimation asks for: kept for the summary ------------------------------------------- */

struct format_use {
	GLenum internal, format, type;
	unsigned count, widest, tallest;
	const char *how;
};
static struct format_use formats[48];
static unsigned widest_texture, tallest_texture;

static void
note_format(const char *how, GLenum internal, GLenum format, GLenum type, GLsizei width, GLsizei height)
{
	struct format_use *use = NULL;

	for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
		if (formats[i].count == 0 || (formats[i].how == how && formats[i].internal == internal &&
		    formats[i].format == format && formats[i].type == type)) {
			use = &formats[i];
			break;
		}
	}
	if ((unsigned)width > widest_texture) {
		widest_texture = (unsigned)width;
	}
	if ((unsigned)height > tallest_texture) {
		tallest_texture = (unsigned)height;
	}
	if (use == NULL) {
		return;
	}
	if (use->count++ == 0) {
		use->how = how;
		use->internal = internal;
		use->format = format;
		use->type = type;
		say("hakios-gl: a new kind of texture: %s, internal format %#x, format %#x, type %#x, %d x %d\n", how, internal,
		    format, type, width, height);
	}
	if ((unsigned)width > use->widest) {
		use->widest = (unsigned)width;
	}
	if ((unsigned)height > use->tallest) {
		use->tallest = (unsigned)height;
	}
}

static void
summary(struct eagl *e)
{
	unsigned frames = e->frames ? e->frames : 1;

	say("hakios-gl: after %u frames: %llu calls, %llu draws and %llu triangles a frame on average; the most in one: "
	    "%u calls, %u triangles; %llu us a frame, of which %llu handing the commands on, %llu waiting for the picture "
	    "to be drawn and %llu copying it out, and before each %llu making textures of IOSurfaces; %u IOSurfaces were "
	    "the textures' memory, %u had to be copied; %u shaders, %u programs; biggest texture %u x %u; %u errors; "
	    "%u frames paced, not waited for\n",
	    e->frames, e->all_calls / frames, e->all_draws / frames, e->all_triangles / frames, e->most_calls,
	    e->most_triangles, e->frame_us / frames, e->flush_us / frames, e->wait_us / frames, e->readback_us / frames,
	    e->attach_us / frames, e->shared, e->refused, e->shaders, e->programs, widest_texture, tallest_texture, e->errors,
	    e->paced);
	for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]) && formats[i].count; i++) {
		say("hakios-gl:   textures: %s %#x/%#x/%#x: %u times, up to %u x %u\n", formats[i].how, formats[i].internal,
		    formats[i].format, formats[i].type, formats[i].count, formats[i].widest, formats[i].tallest);
	}
	for (unsigned offset = 8; offset < SLOTS * 8; offset += 8) {
		if (slot_calls[offset / 8]) {
			say("hakios-gl:   %-28s %u\n", eagl_slot_name(offset), slot_calls[offset / 8]);
		}
	}
}

/* ---- IOSurfaces ----------------------------------------------------------------------------------- */

/*
 * The textures that stand for IOSurfaces. This was a table of 256, and a full table refused the
 * next texture: -texImageIOSurface returned NO, the texture stayed as CoreAnimation had made it --
 * incomplete, which a shader reads as (0, 0, 0, 1) -- and a label's mask or an icon came out a solid
 * black rectangle ("more textures with IOSurfaces than there is room for"; the Galaxy S9 in Settings,
 * 2 Nov). CoreAnimation keeps a texture for every layer's surface it has drawn recently: every
 * label's glyphs ('A008', alpha only) and every symbol ('LA08') is one, about a thousand were made
 * in a minute of use, and more than 256 of them live at once was enough. It deletes them
 * (glDeleteTextures) when it lets go of them, and comes back for room as soon as it has.
 *
 * Now the table grows (doubling, from IMAGES_FIRST up to IMAGES_MOST) and is found by texture
 * name in a hash (image_slot(): glBindTexture looks every bind up). What it holds alive is each
 * surface (CFRetain) -- the textures are CoreAnimation's, and so are the copies in them. Past
 * IMAGES_MOST entries or IMAGE_BYTES of surfaces it lets go of one first (image_evict()): one whose
 * surface nobody else holds any more, else the one bound least recently that is not being drawn
 * with or into; such a texture keeps what was last copied into it, it is only no longer refilled.
 * If there is still no room the surface is copied into the texture once (image_copy_once()), so
 * that a texture is never left empty by this. An entry goes when its texture is deleted, when the
 * texture is given other pixels (glTexImage2D, glCompressedTexImage2D: image_respecified()), and,
 * every IMAGE_SWEEP_US, when nobody but the table holds its surface any more (image_sweep()).
 * A line says what the table has done, at most every IMAGE_SWEEP_US (image_report()):
 * "hakios-gl: IOSurface textures: ...".
 */
#define IMAGES_FIRST    256
#define IMAGES_MOST     4096
#define IMAGE_BYTES     (512ull << 20)  /* (surfaces held: the Galaxy S9's Mali-G72 draws from the 4 GB of system memory) */
#define IMAGE_SWEEP_US  5000000ull
#define INDEX_EMPTY     (-1)
#define INDEX_GONE      (-2)

static uint64_t image_bytes_most = IMAGE_BYTES;        /* boot-arg glsurfaces_mb=N */
static unsigned images_most = IMAGES_MOST;              /* boot-arg glsurfaces=N (at least 16) */

/* Where texture `texture` is in the index, or where it would go (an empty entry; or -1: the index is full). */
static int
image_slot(const struct eagl *e, GLuint texture, bool *found)
{
	unsigned mask = e->index_room - 1, at = (texture * 2654435761u) & mask;
	int first_gone = -1;

	*found = false;
	if (e->index_room == 0) {
		return -1;
	}
	for (unsigned probes = 0; probes < e->index_room; probes++, at = (at + 1) & mask) {
		int32_t i = e->image_index[at];

		if (i == INDEX_EMPTY) {
			return first_gone >= 0 ? first_gone : (int)at;
		}
		if (i == INDEX_GONE) {
			if (first_gone < 0) {
				first_gone = (int)at;
			}
		} else if (e->images[i].texture == texture) {
			*found = true;
			return (int)at;
		}
	}
	return first_gone;
}

/* The index made again, `room` entries (a power of two, at least twice the table's), without tombstones. */
static bool
image_index_make(struct eagl *e, unsigned room)
{
	int32_t *index = malloc(room * sizeof(*index));
	bool found;

	if (index == NULL) {
		return false;
	}
	for (unsigned at = 0; at < room; at++) {
		index[at] = INDEX_EMPTY;
	}
	free(e->image_index);
	e->image_index = index;
	e->index_room = room;
	e->index_taken = e->image_count;
	for (unsigned i = 0; i < e->image_count; i++) {
		index[image_slot(e, e->images[i].texture, &found)] = (int32_t)i;
	}
	return true;
}

static struct image *
image_of(struct eagl *e, GLuint texture)
{
	bool found;
	int at;

	if (e->image_count == 0) {
		return NULL;
	}
	at = image_slot(e, texture, &found);
	return found ? &e->images[e->image_index[at]] : NULL;
}

/* Rev11 exact shadow is private CPU storage, not a GPU mapping. The
 * original surface remains retained by the image. A disabled/migrated
 * shadow forces one ordinary full refresh before trusting a legacy digest. */
static void p11_shadow_release(struct image *image){
    if(image->p11_shadow){
        free(image->p11_shadow);
        __atomic_sub_fetch(&p11_shadow_used,image->p11_shadow_bytes,__ATOMIC_RELAXED);
    }
    image->p11_shadow=NULL;image->p11_shadow_bytes=0;image->p11_shadow_valid=false;
    s9_p11_reset(&image->p11_history);
}
/* Independent epoch counters: do not relabel a legacy mixed frame window
 * or reset the frame/safety accounting when only the diagnostic policy changes. */
static void p1524_gl_flush(struct eagl *e,const char *why){
    if(!e->p1524_gl.hash_n && !e->p1524_gl.compares && !e->p1524_gl.snapshots)return;
    say("p1524-gl-epoch: ctx=%p epoch=%u mode=%u stride=%u why=%s hashes=%llu hash_bytes=%llu timed=%llu timed_bytes=%llu timed_us=%llu mandatory=%llu stride_hits=%llu compares=%llu equal=%llu compare_bytes=%llu compare_us=%llu snapshots=%llu snapshot_bytes=%llu snapshot_us=%llu diag_suppressed=%llu p611_suppressed=%llu\n",
        (void*)e,e->p1524_gl_epoch,e->p11_mode,e->p1522_hash_stride?e->p1522_hash_stride:1u,why,
        (unsigned long long)e->p1524_gl.hash_n,(unsigned long long)e->p1524_gl.hash_bytes,
        (unsigned long long)e->p1524_gl.timed_n,(unsigned long long)e->p1524_gl.timed_bytes,
        (unsigned long long)e->p1524_gl.timed_us,(unsigned long long)e->p1524_gl.mandatory,
        (unsigned long long)e->p1524_gl.stride_hits,(unsigned long long)e->p1524_gl.compares,
        (unsigned long long)e->p1524_gl.equal,(unsigned long long)e->p1524_gl.compare_bytes,
        (unsigned long long)e->p1524_gl.compare_us,(unsigned long long)e->p1524_gl.snapshots,
        (unsigned long long)e->p1524_gl.snapshot_bytes,(unsigned long long)e->p1524_gl.snapshot_us,
        (unsigned long long)e->p1524_gl.diag_suppressed,(unsigned long long)e->p1524_gl.p611_suppressed);
    memset(&e->p1524_gl,0,sizeof(e->p1524_gl));
}
/* Share only successful read-only policy samples across backboardd contexts.
 * Context timestamp is the original sample time, not cache-hit time.
 * No caching of unchecked/sampling mode 2, no extension of 250ms TTL,
 * no change to texture freshness, actual hash, copy or synchronization. */
static pthread_mutex_t p1539_policy_lock=PTHREAD_MUTEX_INITIALIZER;
static uint64_t p1539_policy_at;
static int p1539_policy_mode,p1539_policy_stride;
static void p11_policy_poll(struct eagl *e){
    if(!p1279_gl_on)return;
    uint64_t now=now_us();
    bool retired=__atomic_load_n(&p11_sampling_retired,__ATOMIC_ACQUIRE)!=0;
    if(!(retired && e->p11_mode==2) && e->p11_poll_us && now>=e->p11_poll_us && now-e->p11_poll_us<250000u){e->p1542_policy_local++;return;}
    e->p11_poll_us=now;
    /* Timing only: never sample the freshness decision, fence deadlines,
     * generation checks, or actual byte comparisons. */
    const char *proc=getprogname();
    bool locked=proc && !strcmp(proc,"backboardd") && pthread_mutex_trylock(&p1539_policy_lock)==0;
    int stride=1,mode=0;
    if(proc && !strcmp(proc,"backboardd") && !locked)e->p1542_policy_contended++;
    if(locked && (retired || e->p11_mode==2))e->p1542_policy_ineligible++;
    if(locked && (!p1539_policy_at || now<p1539_policy_at || now-p1539_policy_at>=250000u))e->p1542_policy_expired++;
    if(locked && !retired && e->p11_mode!=2 && p1539_policy_at &&
       now>=p1539_policy_at && now-p1539_policy_at<250000u){
        stride=p1539_policy_stride;mode=p1539_policy_mode;
        e->p11_poll_us=p1539_policy_at;e->p1539_policy_shared++;
    }else{
        bool stride_ok=false,mode_ok=false;
        if(p1552_render_on){
            uint32_t pair[3]={0};size_t pn=sizeof(pair);
            if(sysctlbyname("kern.hakios.p1552_gl_policy",pair,&pn,NULL,0)==0 && pn==sizeof(pair) &&
               pair[0]==1 && (pair[1]==1 || pair[1]==16 || pair[1]==256) && pair[2]<=2){
                stride=(int)pair[1];mode=(int)pair[2];stride_ok=mode_ok=true;e->p1552_policy_pairs++;
            }else e->p1552_policy_fallback++;
        }
        if(!stride_ok || !mode_ok){
            size_t sn=sizeof(stride),n=sizeof(mode);
            stride_ok=sysctlbyname("kern.hakios.p1522_gl_timing_stride",&stride,&sn,NULL,0)==0 &&
                sn==sizeof(stride) && (stride==1 || stride==16 || stride==256);
            mode_ok=sysctlbyname("kern.hakios.p12711_hash_policy",&mode,&n,NULL,0)==0 &&
                n==sizeof(mode) && mode>=0 && mode<=2;
        }
        if(!stride_ok || !mode_ok)e->p1542_policy_failed++;
        if(!stride_ok)stride=1;
        if(!mode_ok)mode=0;
        e->p1539_policy_reads++;
        if(locked){
            p1539_policy_at=0;
            if(stride_ok && mode_ok && mode!=2 && !retired){
                p1539_policy_mode=mode;p1539_policy_stride=stride;p1539_policy_at=now;
            }
        }
    }
    if(locked)pthread_mutex_unlock(&p1539_policy_lock);
    if(mode==2 && __atomic_load_n(&p11_sampling_retired,__ATOMIC_ACQUIRE))mode=0;
    if(!e->p1524_gl_epoch || e->p11_mode!=(unsigned)mode ||
       e->p1522_hash_stride!=(unsigned)stride){
        p1524_gl_flush(e,"transition");
        e->p1524_gl_epoch++;
        e->p1522_hash_stride=(unsigned)stride;
        e->p1526_diag_serial=e->p1526_p611_serial=0;
        say("p1524-gl-applied: ctx=%p epoch=%u mode=%u stride=%u\n",(void*)e,e->p1524_gl_epoch,(unsigned)mode,(unsigned)stride);
    }
    if(e->p11_mode==(unsigned)mode)return;
    e->p11_mode=(unsigned)mode;e->p12_epoch++;e->p1279.p12_switches++;
    for(unsigned i=0;i<e->image_count;i++){
        struct image *im=&e->images[i];
        s9_p11_reset(&im->p11_history);
        im->unchanged=0;
        if(im->p11_shadow)p11_shadow_release(im);
        if(!im->target && !im->shared){im->p11_force_refresh=true;im->p12_upload_ok=false;im->looked=0;}
    }
    say("p12711-hash-policy: ctx=%p mode=%u retired=%u\n",(void*)e,e->p11_mode,
        __atomic_load_n(&p11_sampling_retired,__ATOMIC_RELAXED));
}
static bool p11_eligible(struct eagl *e,struct image *image,uint64_t *span){
    return p1279_gl_on && e->p11_mode && !image->target && !image->shared &&
        !image->invert && !image->alpha_first && image->format==GL_BGRA && image->type==GL_UNSIGNED_BYTE &&
        image->width>0 && image->height>0 && IOSurfaceGetPlaneCount(image->surface)==0 &&
        (size_t)image->width==IOSurfaceGetWidth(image->surface) && (size_t)image->height==IOSurfaceGetHeight(image->surface) &&
        (unsigned)IOSurfaceGetPixelFormat(image->surface)==0x42475241u &&
        image->p12710_import_reason==P9_SHARE_BACKEND &&
        ((image->p12710_import_status>>17)&7u)==2u && ((image->p12710_import_status>>20)&255u)==78u &&
        s9_p11_span((uint32_t)image->width,(uint32_t)image->height,
            IOSurfaceGetBytesPerRow(image->surface),image->bytes,span);
}
/* Record large backend-rejected sampling textures only during the
 * active frame. The accumulator discards crossing/invalid frames. */
static void p1544_surface_cost(struct eagl *e,struct image *im,uint64_t span,uint64_t bytes,uint64_t us,unsigned kind,unsigned result){
    struct s9_p1543_wake *w=&e->p1543;
    if(!w->frame_live || im->target || im->shared || span<(1ull<<20) ||
        im->p12710_import_reason!=P9_SHARE_BACKEND || ((im->p12710_import_status>>17)&7u)!=2u)return;
    struct s9_p1544_surface *r=s9_p1544_surface_slot(w->frame_surfaces,IOSurfaceGetID(im->surface),im->texture,im->p12710_import_status,span);
    if(!r){w->frame_surface_dropped++;return;}
    if(kind==0){r->hash_n++;r->hash_bytes+=bytes;r->hash_us+=us;r->same+=result==0;r->dirty+=result==1;}
    else if(kind==1){r->compare_n++;r->compare_bytes+=bytes;r->compare_us+=us;r->equal+=result!=0;}
    else{r->snapshot_bytes+=bytes;r->snapshot_us+=us;}
}
/* Snapshot the exact bytes passed to the ordinary GL upload. No raw
 * client pages become GPU-accessible, and no extra full hash is made. */
static uint8_t *p11_shadow_capture(struct eagl *e,struct image *image,uint8_t *base){
    uint64_t span=0;
    if(!base || e->p11_mode!=1 || !p11_eligible(e,image,&span)){
        if(image->p11_shadow){p11_shadow_release(image);image->p11_force_refresh=true;}
        return base;
    }
    if(image->p11_shadow && image->p11_shadow_bytes!=span){p11_shadow_release(image);image->p11_force_refresh=true;}
    if(!image->p11_shadow){
        uint64_t used=__atomic_load_n(&p11_shadow_used,__ATOMIC_RELAXED);
        do{
            if(used>S9_P11_BUDGET-span){e->p1279.p11_budget_denied++;return base;}
        }while(!__atomic_compare_exchange_n(&p11_shadow_used,&used,used+span,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED));
        image->p11_shadow=malloc((size_t)span);
        if(!image->p11_shadow){__atomic_sub_fetch(&p11_shadow_used,span,__ATOMIC_RELAXED);e->p1279.p11_budget_denied++;return base;}
        image->p11_shadow_bytes=(size_t)span;
    }
    uint64_t began=now_us();
    memcpy(image->p11_shadow,base,(size_t)span);
    uint64_t elapsed=now_us()-began;
    p1544_surface_cost(e,image,span,span,elapsed,2,0);
    e->p1279.p11_snapshot_bytes+=span;e->p1279.p11_snapshot_us+=elapsed;
    e->p1279.p11_snapshots++;
    e->p1524_gl.snapshots++;e->p1524_gl.snapshot_bytes+=span;e->p1524_gl.snapshot_us+=elapsed;
    image->p11_shadow_valid=false;
    s9_p11_reset(&image->p11_history);image->unchanged=0;
    return image->p11_shadow;
}

/* Let go of an entry: its texture stays CoreAnimation's, with what it holds. */
static void
image_remove(struct eagl *e, struct image *image)
{
	bool detail=e->p122_mode_seen==3;
	uint64_t began=detail && s9_gl_diag_sample16_rotating(&e->p124_remove_serial)?now_us():0;
	unsigned i = (unsigned)(image - e->images), last = e->image_count - 1;
	bool found;
	int at;

	if (image->mirror != 0) {
		glDeleteTextures(1, &image->mirror);
	}
	e->image_bytes -= image->bytes;
	p11_shadow_release(image);
	CFRelease(image->surface);
	at = image_slot(e, image->texture, &found);
	e->image_index[at] = INDEX_GONE;
	if (i != last) {
		e->images[i] = e->images[last];
		at = image_slot(e, e->images[i].texture, &found);
		e->image_index[at] = (int32_t)i;
	}
	e->image_count--;
	if(detail)e->p124_remove_n++;
	if(began){e->p124_remove_samples++;e->p124_remove_us+=now_us()-began;}
}

static void
image_forget(struct eagl *e, GLuint texture)
{
	struct image *image = image_of(e, texture);

	if (image != NULL) {
		image_remove(e, image);
		e->image_counts.deleted++;
	}
}

/* Nobody but the table holds the surface: whoever showed it has let it go. */
static bool
image_orphaned(const struct image *image)
{
	return CFGetRetainCount(image->surface) <= 1;
}

/* An entry that may be let go of now: not the picture being drawn into, nor bound, nor used this frame. */
static bool
image_idle(const struct eagl *e, const struct image *image)
{
	if (image->texture == e->colour || image->used == e->frames + 1) {
		return false;
	}
	for (unsigned unit = 0; unit < sizeof(e->bound) / sizeof(e->bound[0]); unit++) {
		if (e->bound[unit] == image->texture) {
			return false;
		}
	}
	return true;
}

/*
 * Make room by letting one entry go: one whose surface only the table holds, else the least
 * recently used one that is shown (not drawn into), else a picture drawn into that has not been
 * used for a second (60 frames). False: none may go.
 */
static bool
image_evict(struct eagl *e)
{
	struct image *best = NULL;
	unsigned best_rank = 3;

	for (unsigned i = 0; i < e->image_count; i++) {
		struct image *image = &e->images[i];
		unsigned rank;

		if (!image_idle(e, image)) {
			continue;
		}
		rank = image_orphaned(image) ? 0 : !image->target ? 1 : e->frames - image->used >= 60 ? 2 : 3;
		if (rank < best_rank || (rank == best_rank && best != NULL && image->used < best->used)) {
			best = image;
			best_rank = rank;
		}
	}
	if (best == NULL || best_rank == 3) {
		return false;
	}
	if (best_rank == 0) {
		e->image_counts.released++;
	} else {
		e->image_counts.evicted++;
	}
	image_remove(e, best);
	return true;
}

/* Room for one more entry, of `bytes` more of surfaces: grown, or made by letting another go. */
static bool
image_room(struct eagl *e, size_t bytes)
{
	while (e->image_count != 0 && (e->image_count >= images_most || e->image_bytes + bytes > image_bytes_most)) {
		if (!image_evict(e)) {
			return false;
		}
	}
	if (e->image_count == e->image_room) {
		unsigned room = e->image_room == 0 ? IMAGES_FIRST : 2 * e->image_room;
		struct image *images;

		if (room > images_most) {
			room = images_most;
		}
		if (room <= e->image_room || (images = realloc(e->images, room * sizeof(*images))) == NULL) {
			return false;
		}
		e->images = images;
		e->image_room = room;
	}
	/* the index at most half taken, tombstones included */
	if (2 * (e->index_taken + 1) > e->index_room) {
		unsigned room = 2 * IMAGES_FIRST;

		while (room < 4 * e->image_room) {
			room *= 2;
		}
		if (!image_index_make(e, room)) {
			return false;
		}
	}
	return true;
}

static struct image *
image_new(struct eagl *e, GLuint texture, IOSurfaceRef surface)
{
	bool detail=e->p122_mode_seen==3;
	uint64_t began=detail && s9_gl_diag_sample16_rotating(&e->p124_create_serial)?now_us():0;
	struct image *image = image_of(e, texture);
	size_t bytes = IOSurfaceGetAllocSize(surface);
	bool found;
	int at;

	if (image != NULL) {
		image_remove(e, image);         /* the same texture, another surface (or the same one again): made anew */
	}
	if (!image_room(e, bytes)) {
		say("hakios-gl: more textures with IOSurfaces than there is room for (%u, %llu MB of surfaces), "
		    "and none can be let go of: texture %u is copied once\n", e->image_count, e->image_bytes >> 20, texture);
		return NULL;
	}
	at = image_slot(e, texture, &found);
	if (e->image_index[at] == INDEX_EMPTY) {
		e->index_taken++;
	}
	e->image_index[at] = (int32_t)e->image_count;
	image = &e->images[e->image_count++];
	e->image_counts.made++;
	if (e->image_count > e->image_most) {
		e->image_most = e->image_count;
	}
	memset(image, 0, sizeof(*image));
	image->texture = texture;
	image->surface = (IOSurfaceRef)CFRetain(surface);
	image->bytes = bytes;
	image->used = e->frames + 1;
	e->image_bytes += bytes;
	if(detail)e->p124_create_n++;
	if(began){e->p124_create_samples++;e->p124_create_us+=now_us()-began;}
	return image;
}

/* The texture bound to `target` on this unit is given other pixels: it no longer stands for its surface. */
static void
image_respecified(struct eagl *e, GLenum target, GLint level)
{
	struct image *image;

	if (target == GL_TEXTURE_2D && level == 0 && e->unit < sizeof(e->bound) / sizeof(e->bound[0]) &&
	    e->bound[e->unit] != 0 && (image = image_of(e, e->bound[e->unit])) != NULL) {
		image_remove(e, image);
		e->image_counts.respecified++;
	}
}

/*
 * Every IMAGE_SWEEP_US, at a frame's end: the entries whose surface only the table holds let go
 * of, and a line of what the table has done since the last one, when it has done anything.
 */
static void
image_report(struct eagl *e)
{
	uint64_t now = now_us(), span;
	struct image_counts *c = &e->image_counts;

	if (now - e->image_said < IMAGE_SWEEP_US) {
		return;
	}
	for (unsigned i = 0; i < e->image_count;) {
		if (image_orphaned(&e->images[i]) && image_idle(e, &e->images[i])) {
			image_remove(e, &e->images[i]);         /* (the last one is moved here: look at i again) */
			c->released++;
		} else {
			i++;
		}
	}
	span = e->image_said == 0 ? IMAGE_SWEEP_US : now - e->image_said;
	e->image_said = now;
	if (c->made == 0 && c->deleted == 0 && c->released == 0 && c->respecified == 0 && c->evicted == 0 &&
	    c->untracked == 0 && c->refills == 0) {
		return;
	}
	say("hakios-gl: IOSurface textures: %u in use (at most %u, room for %u of %u), %llu MB of surfaces held (of %llu); "
	    "in %llu s: %u new, %u deleted, %u let go (surface released), %u given other pixels, %u evicted, "
	    "%u copied once (no room); %u refilled (%llu.%llu a second, %llu KB)\n", e->image_count, e->image_most,
	    e->image_room, images_most, e->image_bytes >> 20, image_bytes_most >> 20, (span + 500000) / 1000000, c->made,
	    c->deleted, c->released, c->respecified, c->evicted, c->untracked, c->refills,
	    c->refills * 1000000ull / span, c->refills * 10000000ull / span % 10, c->refill_bytes >> 10);
	memset(c, 0, sizeof(*c));
}

/* Apple's OpenGL ES takes blue-first pixels into a texture called GL_RGBA; everybody else's calls the texture so too. */
static GLenum
internal_format(GLenum internal, GLenum format)
{
	return format == GL_BGRA && internal == GL_RGBA ? GL_BGRA : internal;
}

static unsigned
bytes_a_pixel(GLenum format, GLenum type)
{
	unsigned parts = format == GL_RGBA || format == GL_BGRA ? 4 : format == 0x1907 ? 3 :        /* RGB */
	    format == 0x8227 || format == 0x190a ? 2 : 1;                                           /* RG, luminance + alpha */

	switch (type) {
	case GL_UNSIGNED_BYTE:
		return parts;
	case 0x140b: case 0x8d61: case 0x1403:          /* half floats, 16 bits */
		return 2 * parts;
	case 0x1406:                                    /* floats */
		return 4 * parts;
	case 0x8368:                                    /* 2:10:10:10 in a word */
		return 4;
	default:
		return 2;                               /* the packed 16-bit kinds */
	}
}

/*
 * For a surface drawn into (blit_targets): a second texture that is the surface's memory, for the
 * frame to be copied into by the GPU; the texture CoreAnimation draws into stays the library's own.
 * The texture that is bound is bound again after.
 */
static bool
surface_mirrored(struct eagl *e, struct image *image)
{
	IOSurfaceRef surface = image->surface;
	GLint bound = 0;

	uint64_t t=p1279_gl_on?now_us():0;
    unsigned why=!blit_targets||!share_surfaces?P9_MIRROR_DISABLED:!image->target?P9_MIRROR_NOT_TARGET:image->alpha_first?P9_ALPHA:
        image->format!=GL_BGRA||image->type!=GL_UNSIGNED_BYTE?P9_FORMAT:image->plane!=0?P9_PLANE:
        (size_t)image->width!=IOSurfaceGetWidth(surface)||(size_t)image->height!=IOSurfaceGetHeight(surface)?P9_DIMENSIONS:0;
    if(why){if(p1279_gl_on)s9_p1279_share(&e->p1279,why,image->bytes,now_us()-t);return false;}
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
	glGenTextures(1, &image->mirror);
	glBindTexture(GL_TEXTURE_2D, image->mirror);
	if (!hakios_gl_surface_texture(e->gl, IOSurfaceGetID(surface))) {
		glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
		glDeleteTextures(1, &image->mirror);
		image->mirror = 0;
        if(p1279_gl_on){s9_p1279_share(&e->p1279,P9_MIRROR_BACKEND,image->bytes,now_us()-t);image->p12710_import_status=hakios_gl_import_status();s9_p1279_backend(&e->p1279,image->p12710_import_status,image->bytes);
            unsigned status=image->p12710_import_status,stage=(status>>17)&7u;
            if(stage==2)p1562_route_report(IOSurfaceGetID(image->surface));
            if(e->p1279.import_stage_n[stage]<=2)say("p12710-import: ctx=%p id=%u tex=%u mirror=1 gl=%x mesa_stage=%u errno=%u w=%d h=%d stride=%zu alloc=%zu\n",(void*)e,IOSurfaceGetID(image->surface),image->texture,status&0x1ffffu,stage,(status>>20)&255u,image->width,image->height,IOSurfaceGetBytesPerRow(image->surface),image->bytes);
        }
		return false;
	}
	glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
    if(p1279_gl_on)s9_p1279_share(&e->p1279,P9_MIRROR_OK,image->bytes,now_us()-t);
	e->shared++;
	return true;
}

/*
 * Make a texture, which is bound, of its IOSurface's own memory, if that is what is asked for
 * (the whole of a surface of blue-first pixels, the same way up) and the library can do it.
 */
static bool
surface_shared(struct eagl *e, struct image *image)
{
	IOSurfaceRef surface = image->surface;

	uint64_t t=p1279_gl_on?now_us():0;
    unsigned why=!share_surfaces?P9_SHARE_DISABLED:image->invert?P9_INVERT:image->alpha_first?P9_ALPHA:
        image->format!=GL_BGRA||image->type!=GL_UNSIGNED_BYTE?P9_FORMAT:image->plane!=0?P9_PLANE:
        (size_t)image->width!=IOSurfaceGetWidth(surface)||(size_t)image->height!=IOSurfaceGetHeight(surface)?P9_DIMENSIONS:0;
    if(!why && !hakios_gl_surface_texture(e->gl, IOSurfaceGetID(surface))){
        why=P9_SHARE_BACKEND;
        if(p1279_gl_on){image->p12710_import_status=hakios_gl_import_status();s9_p1279_backend(&e->p1279,image->p12710_import_status,image->bytes);
            unsigned status=image->p12710_import_status,stage=(status>>17)&7u;
            if(stage==2)p1562_route_report(IOSurfaceGetID(surface));
            if(e->p1279.import_stage_n[stage]<=2)say("p12710-import: ctx=%p id=%u tex=%u mirror=0 gl=%x mesa_stage=%u errno=%u w=%d h=%d stride=%zu alloc=%zu\n",(void*)e,IOSurfaceGetID(surface),image->texture,status&0x1ffffu,stage,(status>>20)&255u,image->width,image->height,IOSurfaceGetBytesPerRow(surface),image->bytes);
        }
    }
    if(p1279_gl_on){image->p12710_import_reason=why;s9_p1279_share(&e->p1279,why,image->bytes,now_us()-t);}
    if (why) {
		/* why a surface is copied rather than its memory used: the first ones of a run, for the copies to be made fewer */
		if (e->refused < 40) {
			say("hakios-gl: surface %u ('%.4s' %zu x %zu) copied, not shared: %s%s%s%s%s%s\n", IOSurfaceGetID(surface),
			    (const char *)&(uint32_t){ OSSwapInt32(IOSurfaceGetPixelFormat(surface)) }, IOSurfaceGetWidth(surface),
			    IOSurfaceGetHeight(surface), !share_surfaces ? "sharing off; " : "", image->invert ? "turned over; " : "",
			    image->alpha_first ? "alpha first; " : "",
			    image->format != GL_BGRA || image->type != GL_UNSIGNED_BYTE ? "not BGRA bytes; " : "",
			    image->plane != 0 ? "a plane; " : "",
			    (size_t)image->width != IOSurfaceGetWidth(surface) || (size_t)image->height != IOSurfaceGetHeight(surface) ?
			    "a part of it; " : "(the library refused)");
		}
		e->refused++;
		return false;
	}
	image->shared = true;
	e->shared++;
	return true;
}

/*
 * A surface that is shown goes on being drawn into after the texture has been made of it -- a
 * sign an application draws for one of its layers, a picture CoreAnimation has made a surface
 * around -- and not everybody who draws says so: often no seed moves, and the texture is not
 * made again. A GPU that has the memory itself shows what is there. A copy has to notice: once
 * a frame, when the texture is about to be drawn with, the memory is added up, and copied again
 * if the sum has changed.
 * Most of them never change -- the wallpaper, the icons, the pictures CoreAnimation has made surfaces around
 * (MiniIOSurface's methodWrapClientImage) -- and adding all of them up every frame took more than half of the drawing
 * thread's time (glprof: the wallpaper alone is 11 MB). One that has been the same STILL_LOOKS looks in a row (about a
 * second) is looked at every STILL_EVERY frames only, each in a frame of its own (by its surface's number); the first
 * change seen makes it looked at every frame again. A still picture that does change is seen at most STILL_EVERY frames
 * late (67 ms); what keeps changing, a picture a program animates, is looked at every frame.
 */
#define STILL_LOOKS     120
#define STILL_EVERY     8
static int still_seldom = 1;                    /* boot-arg glstill=0: every surface looked at every frame (for comparing) */
static bool
surface_changed(struct eagl *e, struct image *image)
{
    p11_policy_poll(e);
	IOSurfaceRef surface = image->surface;
    /* Existing same-frame skip already returns false before any pixel
     * read. Avoid even querying the backing for that exact same case. */
    bool duplicate=p1550_render_on && image->looked==e->frames+1;
    if(duplicate)e->p1550_duplicate++;
	size_t size = duplicate?0:IOSurfaceGetBytesPerRow(surface) * (size_t)(image->height - 1) +
	    (size_t)image->width * bytes_a_pixel(image->format, image->type);
	const uint8_t *base = duplicate?NULL:IOSurfaceGetBaseAddress(surface);
	uint64_t sum = size, word;
	bool hash4=p0hash_on || (e->p1231_hash_mode==2 && (p1279_gl_on || !__atomic_load_n(&p0hash_disabled,__ATOMIC_RELAXED)));
	bool p0_force_dirty = image->p1231_hash4_sum!=hash4 || image->p11_force_refresh;

	if (image->looked == e->frames + 1 || base == NULL || IOSurfaceGetPlaneCount(surface) > 0) {
		if (__atomic_load_n(&p611_mode_cached,__ATOMIC_RELAXED))
			s9_p611_skip(&e->p611,image->looked==e->frames+1?1:base==NULL?2:3);
		if (__atomic_load_n(&p4_mode_cached, __ATOMIC_RELAXED) ||
		    __atomic_load_n(&p5_mode_cached,__ATOMIC_RELAXED) ||
		    __atomic_load_n(&p66_mode_cached,__ATOMIC_RELAXED)) e->p4_skipped++; /* not proof of unchanged content */
		if (glhash_on || e->p122_mode_seen==3) e->diag.hash_not_checked++;
		return false;
	}
    uint64_t p11_span=0;
    bool p11_exact=e->p11_mode==1 && !p0_force_dirty && hash4 && image->p11_shadow_valid &&
        p11_eligible(e,image,&p11_span) && p11_span==size && image->p11_shadow_bytes==size;
    uint32_t p11_seed=p11_exact?IOSurfaceGetSeed(surface):0;
    if(p11_exact && p11_seed!=image->seed){
        p11_exact=false;p0_force_dirty=true;image->p11_force_refresh=true;
        s9_p11_reset(&image->p11_history);
    }
    /* Rev12 mode 2 adds skips to the legacy schedule, without a shadow.
     * A pending extra skip is audited on next access at its deadline. */
    bool p12_candidate=e->p11_mode==2 && image->p12_upload_ok && hash4 && still_seldom &&
        !__atomic_load_n(&p11_sampling_retired,__ATOMIC_ACQUIRE) &&
        p11_eligible(e,image,&p11_span) && p11_span==size;
    uint32_t p12_seed=p12_candidate?IOSurfaceGetSeed(surface):0;
    if(p1279_gl_on && e->p11_mode==2){
        unsigned why=!image->p12_upload_ok?0:!hash4||!still_seldom?1:
            __atomic_load_n(&p11_sampling_retired,__ATOMIC_ACQUIRE)?2:!p12_candidate?3:
            p0_force_dirty||image->p12710_baseline_stale||p12_seed!=image->seed?4:5;
        e->p1279.p14_hash_reason[why]++;
    }
    if(!p12_candidate || p0_force_dirty || image->p12710_baseline_stale || p12_seed!=image->seed){
        s9_p11_reset(&image->p11_history);
        if(p12_candidate && p12_seed!=image->seed)p0_force_dirty=true;
    }
    uint64_t p12_now=p12_candidate?now_us():0;
    bool p12_audit=p12_candidate && image->p11_history.skipped &&
        (p12_now<image->p11_history.checked_us || p12_now-image->p11_history.checked_us>=S9_P11_DEADLINE_US);

	if (!p0_force_dirty && still_seldom && !p12_audit &&
        image->unchanged >= STILL_LOOKS && (e->frames + IOSurfaceGetID(surface)) % STILL_EVERY != 0) {
		if (__atomic_load_n(&p611_mode_cached,__ATOMIC_RELAXED))
			s9_p611_skip(&e->p611,4);
		if (__atomic_load_n(&p4_mode_cached, __ATOMIC_RELAXED) ||
		    __atomic_load_n(&p5_mode_cached,__ATOMIC_RELAXED) ||
		    __atomic_load_n(&p66_mode_cached,__ATOMIC_RELAXED)) e->p4_skipped++; /* sampling alias explicitly recorded */
		if (glhash_on || e->p122_mode_seen==3) e->diag.hash_not_checked++;
		return false;
	}
    image->looked = e->frames + 1;
    if(p12_candidate && !p0_force_dirty && !image->p12710_baseline_stale &&
       p12_seed==image->seed && s9_p11_skip(&image->p11_history,2,1,image->looked,p12_now)){
        image->p11_history.skipped++;
        e->p1279.p11_skips++;e->p1279.p11_skip_bytes+=size;
        return false;
    }
    if(p11_exact){
        uint64_t now=now_us();
        unsigned mode=__atomic_load_n(&p11_sampling_retired,__ATOMIC_ACQUIRE)?1u:e->p11_mode;
        if(still_seldom && s9_p11_skip(&image->p11_history,mode,1,image->looked,now)){
            image->p11_history.skipped++;
            e->p1279.p11_skips++;e->p1279.p11_skip_bytes+=size;
            if(glhash_on || e->p122_mode_seen==3)e->diag.hash_not_checked++;
            return false; /* deliberately unchecked, not a hash/equality hit */
        }
        bool same=memcmp(base,image->p11_shadow,size)==0 && IOSurfaceGetSeed(surface)==p11_seed;
        e->p1279.p11_compare_n++;e->p1279.p11_compare_bytes+=size;
        uint64_t elapsed=now_us()-now;
        p1544_surface_cost(e,image,size,size,elapsed,1,(unsigned)same);
        e->p1279.p11_compare_us+=elapsed;
        e->p1524_gl.compares++;e->p1524_gl.equal+=(unsigned)same;
        e->p1524_gl.compare_bytes+=size;e->p1524_gl.compare_us+=elapsed;
        bool audit_dirty=s9_p11_observe(&image->p11_history,image->looked,now,same);
        if(same){
            e->p1279.p11_equal++;
            image->unchanged+=image->unchanged<STILL_LOOKS;
            if(glhash_on || e->p122_mode_seen==3)e->diag.hash_not_checked++;
            return false;
        }
        e->p1279.p11_dirty++;
        if(audit_dirty){
            e->p1279.p11_audit_dirty++;
            __atomic_store_n(&p11_sampling_retired,1,__ATOMIC_RELEASE);
            say("p12711-freshness-retire: id=%u changed_after_sampling=1 full_refresh=1\n",IOSurfaceGetID(surface));
        }
        /* Any byte mismatch forces the existing upload, even if the
         * probabilistic digest happens to agree. Keep forcing on lock failure. */
        image->p11_force_refresh=true;p0_force_dirty=true;
    }
	bool hash_sample = (glhash_on || e->p122_mode_seen==3) &&
	    (e->p122_mode_seen==3?s9_gl_diag_sample16_rotating(&e->diag.hash_serial):s9_gl_diag_sample16(&e->diag.hash_serial));
	bool p611_sample = __atomic_load_n(&p611_mode_cached,__ATOMIC_RELAXED) &&
	    s9_gl_diag_sample16(&e->p611_hash_serial);
    unsigned stride=e->p1522_hash_stride?e->p1522_hash_stride:1u;
    if(hash_sample && !s9_p1526_diag_sample(1,stride,&e->p1526_diag_serial)){
        hash_sample=false;e->p1524_gl.diag_suppressed++;
    }
    if(p611_sample && !s9_p1526_diag_sample(1,stride,&e->p1526_p611_serial)){
        p611_sample=false;e->p1524_gl.p611_suppressed++;
    }
    bool mandatory=hash_sample || p611_sample;
    /* Keep timing samples coherent for both diagnostic consumers. Count the
     * disjoint reason; advance regular sampling on every hash. */
    bool stride_hit=p1279_gl_on && (e->p1522_hash_serial++%stride)==0;
    bool p1522_timed=mandatory || stride_hit;
    // Observe at most eight existing large hashes in the late window.
    // Do not force a hash, alter the sampler budget or skip any bytes.
    static unsigned p1577_hash_rows;
    bool sample77=false;
    unsigned sample79=0;
    uint64_t hash77_at=0;
    if(p1570_upload_on && p1279_gl_on && size>=1048576u &&
       __atomic_load_n(&p1577_hash_rows,__ATOMIC_RELAXED)<8u){
        hash77_at=now_us();
        if(hash77_at>=325000000ull && hash77_at<400000000ull){
            sample79=__atomic_fetch_add(&p1577_hash_rows,1u,__ATOMIC_RELAXED);
            sample77=sample79<8u;
        }
    }
	uint64_t hash_began = p1522_timed ? now_us() : 0;
    uint32_t p10_seed_before=p1279_gl_on?IOSurfaceGetSeed(surface):0;
    size_t hash_bytes=hash4?size:size&~(size_t)7;
    bool unrolled=false,pair79=false;
    uint64_t hash79_cpu=UINT64_MAX,hash79_end=UINT64_MAX;
#if defined(CLOCK_THREAD_CPUTIME_ID)
    if(sample77){struct timespec ts79;if(!clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts79))hash79_cpu=(uint64_t)ts79.tv_sec*1000000000ull+(uint64_t)ts79.tv_nsec;}
#endif
	if (hash4) {
		/* Both fast and fallback reference use the same digest for the full
		 * byte range. Switching after a CPU verification failure does not
		 * invalidate image->sum or hide subsequent dirty IOSurfaces. */
		if (e->p1231_hash_mode==1 || __atomic_load_n(&p0hash_disabled, __ATOMIC_RELAXED)) {
			sum=s9_ioshash4_reference(base,size);
			e->p0_scalar++;
		} else {
            unrolled=p1550_render_on && !p1551_render_on && size>=256;
            if(unrolled){
                sum=s9_ioshash4_unroll(base,size);e->p1550_unrolled++;e->p1550_unrolled_bytes+=size;
            }else sum=s9_ioshash4_fast(base,size); // P1580: retire unqualified 64-byte trial.
			e->p0_hashes++;
			bool verify=(p0verify_on || e->p1231_hash_mode==2) && (++e->p0_serial % 128u)==1u;
			if(verify && e->p1231_hash_mode==2){
				/* Bound verification overhead; large surfaces are explicitly
				 * unverified, not claimed to match. No prolonged scalar trial. */
				uint64_t now=now_us();
				if(size>2u*1024u*1024u || (e->p124_verify_at && now-e->p124_verify_at<2000000)){
					verify=false;e->p124_verify_skipped++;
				}else e->p124_verify_at=now;
			}
			if (verify) {
				const uint64_t scalar=s9_ioshash4_reference(base,size);
                hash_bytes+=size;
				e->p0_verified++;
				if (sum != scalar) {
					/* A concurrent writer can change memory between passes.
					 * Prefer the second result and fall back to reference. */
					e->p0_mismatch++;
					p0_force_dirty=true; /* never silently skip an update after a verification failure */
					__atomic_store_n(&p0hash_disabled,1,__ATOMIC_RELAXED);
					sum=scalar;
					say("hakios-gl-p0: fast/scalar checksum mismatch for surface %u (%zu bytes): scalar fallback enabled\n",
					    IOSurfaceGetID(surface),size);
				}
			}
		}
	} else {
		/* Exact legacy checksum: preserve the previous experiment A/B. */
		for (size_t at = 0; at + 8 <= size; at += 8) {
			memcpy(&word, base + at, 8);
			sum = (sum ^ word) * 0x9e3779b97f4a7c15ull;
			sum ^= sum >> 29;
		}
	}
	uint64_t elapsed_hash_us = p1522_timed ? now_us()-hash_began : 0;
#if defined(CLOCK_THREAD_CPUTIME_ID)
    if(sample77){struct timespec ts79;if(!clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts79))hash79_end=(uint64_t)ts79.tv_sec*1000000000ull+(uint64_t)ts79.tv_nsec;}
#endif
    if(sample77)say("p1577-hash: at_us=%llu sid=%u bytes=%zu hash_bytes=%zu wall_us=%llu hash4=%u timed=%u dirty=%u sample=%u pair79=%u thread_cpu_ns=%llu scope=existing_full_hash_not_new_read\n",
        (unsigned long long)hash77_at,IOSurfaceGetID(surface),size,hash_bytes,
        (unsigned long long)(now_us()-hash77_at),(unsigned)hash4,(unsigned)p1522_timed,(unsigned)(sum!=image->sum || p0_force_dirty),sample79,(unsigned)pair79,(unsigned long long)(hash79_cpu==UINT64_MAX || hash79_end==UINT64_MAX || hash79_end<hash79_cpu?UINT64_MAX:hash79_end-hash79_cpu));
    if(unrolled && p1522_timed){e->p1550_timed_bytes+=hash_bytes;e->p1550_timed_us+=elapsed_hash_us;}
    if(p12_candidate){
        bool same=sum==image->sum && !p0_force_dirty && !image->p12710_baseline_stale &&
            IOSurfaceGetSeed(surface)==p12_seed && p12_seed==image->seed;
        e->p1279.p12_checks++;
        if(s9_p11_observe(&image->p11_history,image->looked,p12_now,same)){
            e->p1279.p11_audit_dirty++;
            __atomic_store_n(&p11_sampling_retired,1,__ATOMIC_RELEASE);
            p0_force_dirty=true;image->p11_force_refresh=true;
            say("p12712-freshness-retire: id=%u dirty_after_skip=1\n",IOSurfaceGetID(surface));
        }
        if(!same)s9_p11_reset(&image->p11_history);
    }
    if(p1279_gl_on){
        e->p1524_gl.hash_n++;e->p1524_gl.hash_bytes+=hash_bytes;
        if(p1522_timed){
            e->p1524_gl.timed_n++;e->p1524_gl.timed_bytes+=hash_bytes;e->p1524_gl.timed_us+=elapsed_hash_us;
            if(mandatory)e->p1524_gl.mandatory++;else e->p1524_gl.stride_hits++;
        }
        e->p1279.p1522_hash_n++;
        if(p1522_timed){e->p1279.p1522_timed_n++;e->p1279.p1522_timed_bytes+=hash_bytes;}
        s9_p1279_hash(&e->p1279,hash_bytes,elapsed_hash_us,sum==image->sum && !p0_force_dirty);
        image->p12710_hash_bytes+=hash_bytes;image->p12710_hash_us+=elapsed_hash_us;image->p12710_hash_n++;
        unsigned group;
        if(!image->p12710_hash_seen){e->p1279.hash_initial++;group=2;}
        else if(p0_force_dirty || image->p12710_baseline_stale || image->target || p10_seed_before!=image->seed || IOSurfaceGetSeed(surface)!=p10_seed_before){e->p1279.hash_other++;group=3;}
        else if(sum==image->sum){e->p1279.same_seed_hash_same++;group=0;}
        else{e->p1279.same_seed_hash_dirty++;group=1;}
        p1544_surface_cost(e,image,size,hash_bytes,elapsed_hash_us,0,group);
        e->p1279.seed_hash_bytes[group]+=hash_bytes;e->p1279.seed_hash_us[group]+=elapsed_hash_us;
        image->p12710_hash_seen=true;image->p12710_baseline_stale=false;
    }
	if (__atomic_load_n(&p611_mode_cached,__ATOMIC_RELAXED)) {
		const bool changed=sum!=image->sum || p0_force_dirty;
		s9_p611_check(&e->p611,p611_sample?IOSurfaceGetID(surface):0,
		    p611_sample?size:0,elapsed_hash_us,changed,p611_sample);
	}
	if (hash_sample) {
		e->diag.hash_samples++;
		e->diag.hash_us += elapsed_hash_us;
		e->diag.hash_bytes += size;
		if (sum == image->sum && !p0_force_dirty) e->diag.hash_same++;
		else e->diag.hash_changed++;
	}
	if (__atomic_load_n(&p4_mode_cached, __ATOMIC_RELAXED) ||
	    __atomic_load_n(&p5_mode_cached,__ATOMIC_RELAXED) ||
            __atomic_load_n(&p6_ca_cached,__ATOMIC_RELAXED) ||
            __atomic_load_n(&p66_mode_cached,__ATOMIC_RELAXED)) {
		e->p4_checked++;
		if (sum == image->sum && !p0_force_dirty) e->p4_same++;
		else e->p4_changed++;
	}
	if (sum == image->sum && !p0_force_dirty) {
		image->unchanged += image->unchanged < STILL_LOOKS;
		return false;
	}
	if(image->p1231_hash4_sum!=hash4)e->p124_migrations++;
	image->sum = sum;
	image->p1231_hash4_sum=hash4;
	image->unchanged = 0;
    image->p11_hash_pending_upload=true;
	return true;
}

/* Fill a texture, which is bound, from its IOSurface, unless it is the surface. */
static void
surface_to_texture(struct eagl *e, struct image *image)
{
    p11_policy_poll(e);
    /* Existing shared-image early return, before unused metadata queries. */
    if(p1552_render_on && image->shared){e->p1552_shared_elided++;return;}
	IOSurfaceRef surface = image->surface;
	bool planar = IOSurfaceGetPlaneCount(surface) > 0;
	size_t row = planar ? IOSurfaceGetBytesPerRowOfPlane(surface, image->plane) : IOSurfaceGetBytesPerRow(surface);
	unsigned pixel = bytes_a_pixel(image->format, image->type);
	GLint row_length = p1552_render_on?-1:0, alignment = p1552_render_on?-1:4;
	uint8_t *base, *flipped = NULL;
	bool alpha_first = image->alpha_first && !planar && pixel == 4;
	uint32_t seed = 0;

	if (image->shared) {
		return;
	}
    uint64_t p9at=p1279_gl_on?now_us():0;
	/*
	 * The seed is the one the lock sees, before the pixels are read: taken after the copy, as it was,
	 * a write between the two (a label's text drawn into its layer while it was being copied) moved
	 * it unseen, and the texture kept the old pixels -- a label missing its text -- until the next write.
	 */
	if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, &seed) != 0) {
		say("hakios-gl: an IOSurface cannot be locked\n");
        image->p11_hash_pending_upload=false;image->p11_force_refresh=true;image->p12_upload_ok=false;
        s9_p11_reset(&image->p11_history);
		return;
	}
	if(p1279_gl_on)e->p1279.lock_us+=now_us()-p9at;
    p9at=p1279_gl_on?now_us():0;
    base = planar ? IOSurfaceGetBaseAddressOfPlane(surface, image->plane) : IOSurfaceGetBaseAddress(surface);
    bool p1564_scratch=p1564_upload_on && base && image->height>0 && image->width>0 &&
        p1564_upload_span(row,(size_t)image->height,(size_t)image->width,pixel);
	if ((image->invert || alpha_first) &&
        (flipped = p1564_scratch?malloc(row*(size_t)image->height):calloc(row,(size_t)image->height)) != NULL) {
		for (GLsizei y = 0; y < image->height; y++) {
			const uint8_t *from = base + row * (size_t)(image->invert ? image->height - 1 - y : y);
			uint8_t *to = flipped + row * (size_t)y;
			size_t used = (size_t)image->width * pixel;     /* (the last row may end where its pixels do) */

            if(p1564_scratch){p1564_upload_row(to,from,row,used,alpha_first,image->format==GL_BGRA);continue;}
			if (!alpha_first) {
				memcpy(to, from, used < row ? used : row);
				continue;
			}
			/* opacity, blue, green, red in memory: into the order OpenGL ES was told */
			for (size_t at = 0; at + 4 <= used && at + 4 <= row; at += 4) {
				to[at] = from[at + (image->format == GL_BGRA ? 1 : 3)];
				to[at + 1] = from[at + 2];
				to[at + 2] = from[at + (image->format == GL_BGRA ? 3 : 1)];
				to[at + 3] = from[at];
			}
		}
		base = flipped;
	}
    uint64_t p1564_convert=p1279_gl_on?now_us()-p9at:0;
    if(p1279_gl_on)e->p1279.convert_us+=p1564_convert;
    bool sample70=p1570_upload_on && p1279_gl_on && !image->p13_uploaded && image->bytes>=1048576u;
    uint64_t stage70=sample70?now_us():0,shadow70=0,unpack70=0,unlock70=0;
    uint64_t upload_span=0;
    bool adaptive_upload=e->p11_mode==2 && base && !planar && !flipped && p11_eligible(e,image,&upload_span);
    bool exact_upload=e->p11_mode==1 && base && !planar && !flipped && p11_eligible(e,image,&upload_span);
    GLint unpack_buffer=0;
    if(adaptive_upload || exact_upload)glGetIntegerv(0x88EF /* GL_PIXEL_UNPACK_BUFFER_BINDING */, &unpack_buffer);
    if(!planar && !flipped && !unpack_buffer)base=p11_shadow_capture(e,image,base);
    else if(image->p11_shadow){p11_shadow_release(image);image->p11_force_refresh=true;}
    if(sample70){uint64_t end70=now_us();shadow70=end70-stage70;stage70=end70;}
	glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
	glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    GLint wanted_row=(GLint)(row/pixel);
    /* Only omit a write/restore pair when the existing state already
     * equals the requested valid value. No cross-context state cache. */
    bool same_row=p1552_render_on && row_length>=0 && wanted_row>0 && row_length==wanted_row;
    bool same_alignment=p1552_render_on && alignment==1;
    /* A failed query leaves the sentinel; retain the old fallback and
     * never count it as observed matching state. */
    if(row_length<0)row_length=0;
    if(alignment<0)alignment=4;
    if(!same_row)glPixelStorei(GL_UNPACK_ROW_LENGTH, wanted_row);
    if(!same_alignment)glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    e->p1552_unpack_elided+=2u*((unsigned)same_row+(unsigned)same_alignment);
    if(sample70)unpack70=now_us()-stage70;
    bool p1564_report=false;
    uint64_t p1564_elapsed=0;
    uint64_t trace71[14]={0};
    int (*uploadTrace71)(unsigned,uint64_t *,unsigned)=NULL;
    bool traced71=false;
    if(sample70){
        static unsigned budget71[2];
        unsigned late71=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)>=310000000000ull;
        if(__atomic_fetch_add(&budget71[late71],1u,__ATOMIC_RELAXED)<8u){
            uploadTrace71=(int (*)(unsigned,uint64_t *,unsigned))dlsym(RTLD_DEFAULT,"OSMesaHakiosUploadTrace");
            if(uploadTrace71)traced71=uploadTrace71(1u,NULL,0)!=0;
        }
    }
    p9at=p1279_gl_on?now_us():0;
	glTexImage2D(image->to, 0, (GLint)internal_format(image->internal, image->format), image->width, image->height, 0,
	    image->format, image->type, base);
    if(p1279_gl_on){
        uint64_t elapsed=now_us()-p9at;
        e->p1279.teximage_us+=elapsed;e->p1279.upload_n++;e->p1279.upload_bytes+=row*(size_t)image->height;
        if(p1564_upload_on && !image->p13_uploaded && (image->bytes>=1048576u || flipped)){
            static unsigned p1564_upload_rows[2];
            unsigned late=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)>=310000000000ull;
            p1564_report=__atomic_fetch_add(&p1564_upload_rows[late],1u,__ATOMIC_RELAXED)<8u;
            p1564_elapsed=elapsed;
        }
        if(!image->p13_uploaded){e->p1279.p13_first_n++;e->p1279.p13_first_us+=elapsed;}
        else{e->p1279.p13_refill_n++;e->p1279.p13_refill_us+=elapsed;}
        image->p13_uploaded=true; /* first call, not a new correctness proof */
    }
    if(traced71 && uploadTrace71(0u,trace71,14u)){
        say("p1571-backend: sid=%u create=%llu/%llu map=%llu/%llu submit=%llu/%llu wait=%llu/%llu other=%llu/%llu scope=synchronous_drm_calls_count_us_not_gpu_completion\n",
            IOSurfaceGetID(surface),(unsigned long long)trace71[0],(unsigned long long)trace71[1],
            (unsigned long long)trace71[2],(unsigned long long)trace71[3],
            (unsigned long long)trace71[4],(unsigned long long)trace71[5],
            (unsigned long long)trace71[6],(unsigned long long)trace71[7],
            (unsigned long long)trace71[8],(unsigned long long)trace71[9]);
        if(trace71[12])say("p1572-other: sid=%u selector=%02x count=%llu total_us=%llu max_us=%llu scope=largest_other_selector_not_gpu_completion\n",
            IOSurfaceGetID(surface),(unsigned)trace71[10],(unsigned long long)trace71[12],(unsigned long long)trace71[11],(unsigned long long)trace71[13]);
    }
    s9_p11_reset(&image->p11_history);
    image->p12_upload_ok=false;
    bool exact_ok=false;
    if(adaptive_upload || exact_upload){
        GLenum err=glGetError(); /* preserve one observed GL error for the caller */
        if(err && !e->p12_saved_error)e->p12_saved_error=err;
        if(err || unpack_buffer){
            __atomic_store_n(&p11_sampling_retired,1,__ATOMIC_RELEASE);
            e->p1279.p12_upload_denied++;
            image->p11_force_refresh=true;image->p11_hash_pending_upload=false;
            say("p12712-upload-denied: id=%u error=%x pbo=%d\n",IOSurfaceGetID(surface),err,unpack_buffer);
        }else{bool stable=IOSurfaceGetSeed(surface)==seed;image->p12_upload_ok=adaptive_upload && stable;exact_ok=exact_upload && stable;}
    }
    image->p11_shadow_valid=exact_ok && image->p11_shadow && base==image->p11_shadow;
    if(exact_upload && !exact_ok){image->p11_force_refresh=true;image->p11_hash_pending_upload=false;}
    if(image->p11_shadow_valid || image->p11_hash_pending_upload)image->p11_force_refresh=false;
    image->p11_hash_pending_upload=false;
    if(!same_row)glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);
    if(!same_alignment)glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
	if (trace_placing) {
		size_t set[4] = { 0, 0, 0, 0 }, size = row * (size_t)(image->height - 1) + (size_t)image->width * pixel;

		for (size_t at = 0; at < size; at++) {
			set[at & 3] += base[at] != 0;
		}
		say("gl-at: frame %u: texture %u filled from surface %u (pixel format %#x, %d x %d, %zu bytes a row, %zu a pixel by the "
		    "surface, %u by the texture: internal format %#x, format %#x, type %#x): of %zu bytes as they go to the texture, "
		    "not zero: %zu %zu %zu %zu (first, second, third, fourth of every four)\n", e->frames + 1, image->texture,
		    IOSurfaceGetID(surface),
		    (unsigned)IOSurfaceGetPixelFormat(surface), image->width, image->height, row,
		    IOSurfaceGetBytesPerElement(surface), pixel, image->internal, image->format, image->type, size, set[0], set[1],
		    set[2], set[3]);
		if (image->height == 1 && pixel == 2 && image->width >= 16) {
			char entries[200] = "";
			size_t used = 0;

			for (int i = 0; i < 16; i++) {
				size_t at = (size_t)(i * (image->width - 1) / 15) * 2;

				used += (size_t)snprintf(entries + used, sizeof(entries) - used, " %u/%u", base[at], base[at + 1]);
			}
			say("gl-at:     a table; sixteen of its entries, first to last:%s\n", entries);
		}
	}
    if(sample70)stage70=now_us();
	IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
    if(sample70)unlock70=now_us()-stage70;
    bool p1564_used_scratch=p1564_scratch && flipped!=NULL;
    bool shadow_copy70=sample70 && image->p11_shadow && base==image->p11_shadow;
	free(flipped);
    if(p1564_report)say("p1564-first-upload: at=%llu sid=%u w=%d h=%d row=%zu bytes=%zu wrapped=%u mirror=%u invert=%u alpha=%u scratch=%u convert_us=%llu teximage_us=%llu scope=first_call_not_gpu_completion\n",
        (unsigned long long)mach_absolute_time(),IOSurfaceGetID(surface),image->width,image->height,row,row*(size_t)image->height,
        (unsigned)image->wrapped,(unsigned)(image->mirror!=0),(unsigned)image->invert,(unsigned)alpha_first,
        (unsigned)p1564_used_scratch,(unsigned long long)p1564_convert,(unsigned long long)p1564_elapsed);
    if(sample70 && p1564_report)say("p1570-upload: sid=%u tex=%u shadow_us=%llu unpack_us=%llu upload_us=%llu unlock_us=%llu shadow_copy=%u pbo=%d mirror=%u wrapped=%u scope=client_wall_not_backend_or_gpu_completion\n",
        IOSurfaceGetID(surface),image->texture,(unsigned long long)shadow70,(unsigned long long)unpack70,
        (unsigned long long)p1564_elapsed,(unsigned long long)unlock70,(unsigned)shadow_copy70,unpack_buffer,(unsigned)(image->mirror!=0),(unsigned)image->wrapped);
    if(p1279_gl_on && image->seed!=seed)image->p12710_baseline_stale=true;
	image->seed = seed;
	if (p1279_gl_on) {
		s9_p1607_note_upload(&e->p1607, IOSurfaceGetID(surface), seed,
		    (uint32_t)IOSurfaceGetPixelFormat(surface),
		    (uint32_t)IOSurfaceGetPlaneCount(surface),
		    (uint32_t)image->width, (uint32_t)image->height,
		    (uint64_t)(row * (size_t)image->height), e->p1607_upload_src);
	}
	e->uploads++;
	e->upload_bytes += row * (size_t)image->height;
}

/* What has been drawn into a texture, into its IOSurface, unless it is there (frame_end() waits for it). */
static void
target_to_surface(struct eagl *e, struct image *image)
{
	IOSurfaceRef surface = image->surface;
	size_t row = IOSurfaceGetBytesPerRow(surface);
	uint8_t *base;

	image->drawn = false;
    if(e->p1543.frame_live){
        e->p1543.extra[image->mirror?W_TARGET_MIRROR:image->shared?W_TARGET_DIRECT:W_TARGET_COPY]++;
        if(image->invert)e->p1543.extra[W_TARGET_INVERT]++;
    }
    if (image->mirror != 0) {
        bool observed=e->p1543.frame_live;
        uint64_t mirror_at=observed?now_us():0;
        if(observed){
            unsigned why=!share_surfaces?P9_SHARE_DISABLED:image->invert?P9_INVERT:image->alpha_first?P9_ALPHA:
                image->format!=GL_BGRA||image->type!=GL_UNSIGNED_BYTE?P9_FORMAT:image->plane!=0?P9_PLANE:
                (size_t)image->width!=IOSurfaceGetWidth(surface)||(size_t)image->height!=IOSurfaceGetHeight(surface)?P9_DIMENSIONS:0;
            e->p1543.extra[why==0?W_DIRECT_GEOM_OK:why==P9_INVERT?W_DIRECT_INVERT:W_DIRECT_OTHER]++;
            e->p1543.extra[W_MIRROR_BYTES]+=(uint64_t)image->width*image->height*4u;
            if(!e->p1543.sum[W_TARGET_MIRROR] && e->p1543.extra[W_TARGET_MIRROR]==1)
                say("p1545-target: gen=%u pid=%d ctx=%p instance=%u id=%u w=%d h=%d stride=%zu invert=%u reason=%u mirror=1 scope=geometry_not_direct_fbo_proof\n",
                    e->p1543.gen,getpid(),(void*)e,e->p1543.instance,IOSurfaceGetID(surface),image->width,image->height,row,(unsigned)image->invert,why);
        }
        GLint read = 0, draw = 0;

		/* the frame into the surface's memory, by the GPU (blit_targets); upside down if it is drawn so */
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
		if (e->reader == 0) {
			glGenFramebuffers(1, &e->reader);
		}
		if (e->writer == 0) {
			glGenFramebuffers(1, &e->writer);
		}
		glBindFramebuffer(GL_READ_FRAMEBUFFER, e->reader);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->texture, 0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, e->writer);
		glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->mirror, 0);
        if(observed && !e->p1543.sum[W_FBO_PROBE] && !e->p1543.extra[W_FBO_PROBE]){
            GLenum a=glCheckFramebufferStatus(GL_READ_FRAMEBUFFER),z=glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
            e->p1543.extra[W_FBO_PROBE]++;if(a!=GL_FRAMEBUFFER_COMPLETE || z!=GL_FRAMEBUFFER_COMPLETE)e->p1543.extra[W_FBO_BAD]++;
            say("p1545-fbo: gen=%u pid=%d ctx=%p instance=%u read=%x draw=%x scope=existing_mirror_only\n",e->p1543.gen,getpid(),(void*)e,e->p1543.instance,a,z);
        }
        if(p1279_gl_on)e->p1279.blit_n++;
		glBlitFramebuffer(0, 0, image->width, image->height, 0, image->invert ? image->height : 0, image->width,
		    image->invert ? 0 : image->height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
        if (IOSurfaceLock(surface, 0, NULL) == 0) {
            IOSurfaceUnlock(surface, 0, NULL);
        }
        if(observed)e->p1543.extra[W_MIRROR_US]+=now_us()-mirror_at;
        return;
    }
    if (image->shared) {
		/* whoever looks at the surface's seed is to see that it has changed */
		if (IOSurfaceLock(surface, 0, NULL) == 0) {
			IOSurfaceUnlock(surface, 0, NULL);
		}
		return;
	}
	if (e->reader == 0) {
		glGenFramebuffers(1, &e->reader);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->texture, 0);
	if (IOSurfaceLock(surface, 0, NULL) == 0) {
		base = IOSurfaceGetBaseAddress(surface);
		glPixelStorei(GL_PACK_ROW_LENGTH, (GLint)(row / 4));
		glPixelStorei(GL_PACK_ALIGNMENT, 4);
        if(e->p1543.frame_live){e->p1543.extra[W_READBACK_N]+=image->invert?(uint64_t)image->height:1u;e->p1543.extra[W_READBACK_BYTES]+=(uint64_t)image->width*image->height*4u;}
		if (!image->invert) {
			glReadPixels(0, 0, image->width, image->height, GL_BGRA, GL_UNSIGNED_BYTE, base);
		} else {
			for (GLsizei y = 0; y < image->height; y++) {
				glReadPixels(0, y, image->width, 1, GL_BGRA, GL_UNSIGNED_BYTE, base + row * (size_t)(image->height - 1 - y));
			}
		}
		glPixelStorei(GL_PACK_ROW_LENGTH, 0);
		IOSurfaceUnlock(surface, 0, NULL);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
}

/*
 * A mirrored target's texture, which is bound, filled from the mirror by the GPU (the reverse of
 * target_to_surface()): the mirror is the surface's memory as the GPU has it, so a surface
 * attached again -- the display's buffers, every frame -- is not uploaded from memory. Only where
 * the library says the mirror is the surface (HAKIOS_GL_MIRROR_FILL in the environment of a
 * library that keeps them in step, gfx's); false: fill it the usual way.
 */
/* P1565: only inspect an already imported, unwrapped mirror. A few
 * equal pixels are NOT proof of whole-image coherence. Never substitute
 * the sampled data for the app texture or enable the Panfrost fast path.
 * Read the CPU reference on either side of the GPU read, outside the
 * GPU call, and require unchanged seed and identical reference bytes. */
static bool p1565_mirror_cpu(IOSurfaceRef s,const size_t *x,const size_t *y,uint8_t out[5][4],uint32_t *seed){
    if(IOSurfaceLock(s,kIOSurfaceLockReadOnly,NULL)!=0)return false;
    const uint8_t *base=IOSurfaceGetBaseAddress(s);
    size_t row=IOSurfaceGetBytesPerRow(s),alloc=IOSurfaceGetAllocSize(s);
    bool ok=base && row && alloc;
    *seed=IOSurfaceGetSeed(s);
    for(unsigned i=0;i<5 && ok;i++){
        if(x[i]>SIZE_MAX/4 || y[i]>SIZE_MAX/row){ok=false;break;}
        size_t a=y[i]*row,b=x[i]*4;
        if(b>row || row-b<4 || a>alloc || b>alloc-a || alloc-a-b<4){ok=false;break;}
        memcpy(out[i],base+a+b,4);
    }
    if(IOSurfaceUnlock(s,kIOSurfaceLockReadOnly,NULL)!=0)ok=false;
    return ok && IOSurfaceGetSeed(s)==*seed;
}
static bool p1567_mirror_on,p1569_mirror_on;
static void p1565_mirror_probe(struct eagl *e,struct image *image){
    if(!p1565_mirror_on || !image->mirror || image->wrapped || image->invert || image->alpha_first ||
       image->format!=GL_BGRA || image->type!=GL_UNSIGNED_BYTE || image->plane!=0 ||
       image->width<2 || image->height<2 || image->bytes<1048576u || image->bytes>16777216u ||
       !getprogname() || strcmp(getprogname(),"backboardd"))return;
    uint64_t us=now_us();
    bool recovery69=p1569_mirror_on && us>=380000000ull && us<450000000ull;
    if(us<20000000ull || (!recovery69 && us>=(p1567_mirror_on?300000000ull:90000000ull)) || e->p12_saved_error)return;
    const char *renderer=(const char *)glGetString(GL_RENDERER);
    if(strcmp(hakios_gl_library(),"Mesa, off-screen (OSMesa)") || !renderer || !strstr(renderer,"Panfrost"))return;
    static unsigned once,checks[3];
    static uint64_t last_check;
    if(__atomic_load_n(&once,__ATOMIC_ACQUIRE))return;
    uint64_t prev=__atomic_load_n(&last_check,__ATOMIC_RELAXED);
    if(prev && (us<prev || us-prev<2000000ull))return;
    if(!__atomic_compare_exchange_n(&last_check,&prev,us,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED))return;
    unsigned phase=recovery69?2u:us>=90000000ull?1u:0u;
    if(__atomic_load_n(&checks[phase],__ATOMIC_RELAXED)>=12u)return;
    if(__atomic_fetch_add(&checks[phase],1u,__ATOMIC_RELAXED)>=12u)return;
    int mc=0;size_t len=sizeof(mc);
    if(sysctlbyname("kern.hakios.thermal_max_mc",&mc,&len,NULL,0)!=0 || len!=sizeof(mc) || mc<1000 || mc>=62000){
        say("p1566-mirror-defer: at=%llu mc=%d scope=ticket_preserved\n",(unsigned long long)mach_absolute_time(),mc);
        return;
    }
    if(__atomic_exchange_n(&once,1u,__ATOMIC_ACQ_REL))return;
    unsigned reason=0,matched=0,informative=0;GLenum fbo=0,err=0;
    uint32_t seed0=0,seed1=0;
    uint8_t first[5][4]={{0}},last[5][4]={{0}},gpu[5][4]={{0}};
    size_t w=(size_t)image->width,h=(size_t)image->height;
    size_t x[5]={0,w-1,0,w-1,w/2},y[5]={0,0,h-1,h-1,h/2};
    GLint read=0,pack=0,skipx=0,skipy=0,pbo=0,align=0;
    GLuint probe=0;
    uint64_t at=mach_absolute_time();
    err=glGetError();
    if(err){e->p12_saved_error=err;reason=2;goto done;}
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
    glGetIntegerv(GL_PACK_ROW_LENGTH,&pack);
    glGetIntegerv(0x0D04,&skipx); /* GL_PACK_SKIP_PIXELS */
    glGetIntegerv(0x0D03,&skipy); /* GL_PACK_SKIP_ROWS */
    glGetIntegerv(0x88ED,&pbo);  /* GL_PIXEL_PACK_BUFFER_BINDING */
    glGetIntegerv(GL_PACK_ALIGNMENT,&align);
    err=glGetError();
    if(err || pack || skipx || skipy || pbo || (align!=1 && align!=2 && align!=4 && align!=8)){reason=3;goto done;}
    if(!p1565_mirror_cpu(image->surface,x,y,first,&seed0)){reason=4;goto done;}
    glGenFramebuffers(1,&probe);
    if(!probe){err=glGetError();reason=5;goto done;}
    glBindFramebuffer(GL_READ_FRAMEBUFFER,probe);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,image->mirror,0);
    fbo=glCheckFramebufferStatus(GL_READ_FRAMEBUFFER);
    err=glGetError();
    if(fbo==GL_FRAMEBUFFER_COMPLETE && !err){
        for(unsigned i=0;i<5;i++){
            uint8_t pixel[16]={0};
            glReadPixels((GLint)x[i],(GLint)y[i],1,1,GL_BGRA,GL_UNSIGNED_BYTE,pixel);
            err=glGetError();if(err)break;
            memcpy(gpu[i],pixel,4);
        }
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER,(GLuint)read);
    glDeleteFramebuffers(1,&probe);
    {GLenum cleanup=glGetError();if(!err)err=cleanup;}
    if(fbo!=GL_FRAMEBUFFER_COMPLETE || err){reason=6;goto done;}
    if(!p1565_mirror_cpu(image->surface,x,y,last,&seed1) || seed0!=seed1 || memcmp(first,last,sizeof(first))){reason=7;goto done;}
    for(unsigned i=0;i<5;i++){
        if(!memcmp(first[i],gpu[i],4))matched++;
        if(first[i][0] || first[i][1] || first[i][2] || first[i][3])informative++;
    }
    if(matched!=5)reason=8;else if(!informative)reason=9;
done:
    say("p1565-mirror-probe: at=%llu sid=%u reason=%u matched=%u informative=%u seed0=%u seed1=%u fbo=%x error=%x mc=%d scope=sampled_read_only_no_fast_path\n",
        (unsigned long long)at,IOSurfaceGetID(image->surface),reason,matched,informative,seed0,seed1,fbo,err,mc);
}
static bool
mirror_to_texture(struct eagl *e, struct image *image)
{
	static int fill = -1;
	GLint read = 0, draw = 0;

	if (fill < 0) {
		fill = strstr(hakios_gl_library(), "gfx") != NULL;
	}
	if (!fill || image->mirror == 0) {
        if(!fill)p1565_mirror_probe(e,image);
		return false;
	}
	glTexImage2D(GL_TEXTURE_2D, 0, (GLint)internal_format(GL_BGRA, GL_BGRA), image->width, image->height, 0, GL_BGRA,
	    GL_UNSIGNED_BYTE, NULL);
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
	if (e->reader == 0) {
		glGenFramebuffers(1, &e->reader);
	}
	if (e->writer == 0) {
		glGenFramebuffers(1, &e->writer);
	}
	glBindFramebuffer(GL_READ_FRAMEBUFFER, e->reader);
	glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->mirror, 0);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, e->writer);
	glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image->texture, 0);
	glBlitFramebuffer(0, image->invert ? image->height : 0, image->width, image->invert ? 0 : image->height, 0, 0,
	    image->width, image->height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
	image->seed = IOSurfaceGetSeed(image->surface);
	return true;
}

/*
 * For looking at what is drawn on the way to the picture (boot-arg glshow=TEXTURE): that texture's
 * pixels are put over the top left corner of the picture as it goes out. glshow=WxH takes, instead
 * of a name that is a new one every run, whichever texture is of that size; glshow_part=W,H only
 * that much of its corner and glshow_zoom=N every pixel of it as a square of N, for a texture
 * whose few pixels in a corner are what matters (a material's backdrop, say).
 */
#define GL_TEXTURE_WIDTH        0x1000
#define GL_TEXTURE_HEIGHT       0x1001

static GLuint shown_texture;
/*
 * Boot-arg glskip=N[,N...]: the draws of those programs are left out of the picture, which says
 * what in it is their work. A program's number is the same from run to run, because CoreAnimation
 * builds its programs in the same order every time (the trace prints it: "program 111").
 */
static GLuint skipped[8];
static unsigned skipping;

static bool
skip_draw(struct eagl *e)
{
	for (unsigned i = 0; i < skipping; i++) {
		if (skipped[i] == e->program) {
			static GLuint told[8];
			static unsigned telling;

			for (unsigned k = 0; k < telling; k++) {
				if (told[k] == e->program) {
					return true;
				}
			}
			if (telling < sizeof(told) / sizeof(told[0])) {
				told[telling++] = e->program;
			}
			say("hakios-gl: the draws of program %u are left out\n", e->program);
			return true;
		}
	}
	return false;
}

static GLint shown_wanted[2];                   /* boot-arg glshow=WxH: the size to look for instead */
static GLint shown_part[2];                     /* boot-arg glshow_part=W,H: that much of its corner */
static GLint shown_zoom = 1;                    /* boot-arg glshow_zoom=N */

static GLuint shown_told;                       /* (the one written down as being shown) */

/* What sizes the textures are, when the one asked for is not among them. */
static void
say_sizes(void)
{
	GLint bound = 0;
	char line[600] = "";
	size_t used = 0;

	glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
	for (GLuint name = 1; name < 512 && used < sizeof(line) - 24; name++) {
		GLint width = 0, height = 0;

		if (!glIsTexture(name)) {
			continue;
		}
		glBindTexture(GL_TEXTURE_2D, name);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		used += (size_t)snprintf(line + used, sizeof(line) - used, " %u:%dx%d", name, width, height);
	}
	glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
	say("hakios-gl: glshow: the textures there are:%s\n", line);
}

/* glshow=WxH: the first texture of that size there is (names are handed out afresh every run). */
static GLuint
texture_of_size(GLint want_width, GLint want_height)
{
	GLint bound = 0;
	GLuint found = 0;

	glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
	for (GLuint name = 1; name < 512 && found == 0; name++) {
		GLint width = 0, height = 0;

		if (!glIsTexture(name)) {
			continue;
		}
		glBindTexture(GL_TEXTURE_2D, name);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		/* within a few pixels: the size of a backdrop's texture is a pixel or two different every run */
		if (width - want_width <= 8 && want_width - width <= 8 && height - want_height <= 8 && want_height - height <= 8) {
			found = name;
		}
	}
	glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
	return found;
}

static void
show_texture(struct eagl *e, struct image *image)
{
	GLint width = 0, height = 0, bound = 0;
	size_t row = IOSurfaceGetBytesPerRow(image->surface);
	uint8_t *pixels, *base;
	GLuint texture = shown_texture;

	if (shown_wanted[0] > 0 && (texture = texture_of_size(shown_wanted[0], shown_wanted[1])) == 0) {
		static unsigned said;

		if (said++ == 0) {
			say("hakios-gl: glshow: there is no texture of %d x %d\n", shown_wanted[0], shown_wanted[1]);
			say_sizes();
		}
		return;
	}
	if (shown_told != texture) {
		shown_told = texture;
		say("hakios-gl: glshow: the texture %u, %d of it by %d, every pixel a square of %d\n", texture,
		    shown_part[0] > 0 ? shown_part[0] : -1, shown_part[1] > 0 ? shown_part[1] : -1, shown_zoom);
	}
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
	glBindTexture(GL_TEXTURE_2D, texture);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
	glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
	if (shown_part[0] > 0) {
		width = shown_part[0] < width ? shown_part[0] : width;
		height = shown_part[1] < height ? shown_part[1] : height;
	}
	if (width <= 0 || height <= 0 || (pixels = malloc((size_t)width * (size_t)height * 4)) == NULL) {
		return;
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
	if (glGetError() == 0 && IOSurfaceLock(image->surface, 0, NULL) == 0) {
		base = IOSurfaceGetBaseAddress(image->surface);
		for (GLint y = 0; y < height * shown_zoom && y < image->height; y++) {
			const uint8_t *from = pixels + (size_t)(y / shown_zoom) * (size_t)width * 4;
			uint8_t *to = base + row * (size_t)y;

			for (GLint x = 0; x < width * shown_zoom && x < image->width; x++) {
				memcpy(to + 4 * (size_t)x, from + 4 * (size_t)(x / shown_zoom), 4);
			}
		}
		IOSurfaceUnlock(image->surface, 0, NULL);
	}
	free(pixels);
}

/*
 * Where the window server's drawing thread spends its processor time (boot-arg glprof=US): a thread of its own looks at
 * the drawing thread every US microseconds, and when that one is on a processor (not waiting) takes its program counter.
 * Every PROF_DUMP of them the most frequent go to the log as "hakios-prof: IMAGE+0xOFFSET N%", for symbolizing on the
 * build machine against the unstripped libraries (libOSMesa's is in xnu-deps/build/mesa/build-*). The frame took 6 to
 * 7 ms of the processor at 146 draws (tools/frames.py): this says in what.
 * While the drawing thread is held (thread_suspend) nothing here allocates or takes a lock: it may hold malloc's.
 */
#define PROF_SLOTS      8192
#define PROF_DUMP       4000
#define PROF_SHOWN      30
#define PROF_DEPTH      9                       /* the program counter, the link register, seven callers from the frame chain */
static unsigned prof_us;                        /* 0: no profile */
static thread_t prof_thread;                    /* the drawing thread, the first that begins a frame */
static struct {
	uint64_t stack[PROF_DEPTH];
	unsigned count;
} prof_table[PROF_SLOTS];

static int
prof_by_count(const void *a, const void *b)
{
	const typeof(prof_table[0]) *x = a, *y = b;

	return (int)y->count - (int)x->count;
}

static void *
prof_main(__unused void *argument)
{
	unsigned taken = 0, looks = 0;

	for (;;) {
		thread_basic_info_data_t basic;
		mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
		arm_thread_state64_t state;
		mach_msg_type_number_t state_count = ARM_THREAD_STATE64_COUNT;

		usleep(prof_us);
		looks++;
		if (thread_info(prof_thread, THREAD_BASIC_INFO, (thread_info_t)&basic, &count) != KERN_SUCCESS ||
		    basic.run_state != TH_STATE_RUNNING) {
			continue;
		}
		if (thread_suspend(prof_thread) != KERN_SUCCESS) {
			continue;
		}
		kern_return_t got = thread_get_state(prof_thread, ARM_THREAD_STATE64, (thread_state_t)&state, &state_count);
		thread_resume(prof_thread);
		if (got != KERN_SUCCESS) {
			continue;
		}
		/*
		 * The stack as far as PROF_DEPTH: the program counter, the link register (a leaf such as a system call's stub has
		 * pushed no frame of its own) and the return addresses of the frame records the frame pointer leads through --
		 * each checked to lie above the stack pointer and within a megabyte of it, and to go upwards, before it is read.
		 */
		uint64_t stack[PROF_DEPTH] = { arm_thread_state64_get_pc(state), arm_thread_state64_get_lr(state) };
		uint64_t sp = arm_thread_state64_get_sp(state), fp = arm_thread_state64_get_fp(state), hash = 0;

		for (unsigned depth = 2; depth < PROF_DEPTH && fp >= sp && fp < sp + (1u << 20) && (fp & 15) == 0; depth++) {
			const uint64_t *record = (const uint64_t *)(uintptr_t)fp;

			stack[depth] = record[1];
			if (record[0] <= fp) {
				break;
			}
			fp = record[0];
		}
		for (unsigned depth = 0; depth < PROF_DEPTH; depth++) {
			hash = (hash ^ stack[depth]) * 0x9e3779b97f4a7c15ull;
		}
		for (unsigned i = (unsigned)(hash >> 32) % PROF_SLOTS, probes = 0; probes < PROF_SLOTS; i = (i + 1) % PROF_SLOTS, probes++) {
			if (prof_table[i].count == 0 || memcmp(prof_table[i].stack, stack, sizeof(stack)) == 0) {
				memcpy(prof_table[i].stack, stack, sizeof(stack));
				prof_table[i].count++;
				break;
			}
		}
		if (++taken < PROF_DUMP) {
			continue;
		}
		/* the most frequent first, each as its image and the offset in it (dladdr: not while the thread was held) */
		qsort(prof_table, PROF_SLOTS, sizeof(prof_table[0]), prof_by_count);
		say("hakios-prof: %u samples of the drawing thread on a processor, in %u looks:\n", taken, looks);
		for (unsigned i = 0; i < PROF_SHOWN && prof_table[i].count != 0; i++) {
			char line[1024];
			int at = snprintf(line, sizeof(line), "hakios-prof: %.1f%%", 100.0 * prof_table[i].count / taken);

			for (unsigned depth = 0; depth < PROF_DEPTH && prof_table[i].stack[depth] != 0 && at < (int)sizeof(line); depth++) {
				Dl_info where = { 0 };
				const char *image = "?", *slash;
				uint64_t offset = prof_table[i].stack[depth];

				if (dladdr((void *)(uintptr_t)offset, &where) != 0 && where.dli_fname != NULL) {
					image = (slash = strrchr(where.dli_fname, '/')) != NULL ? slash + 1 : where.dli_fname;
					offset -= (uint64_t)(uintptr_t)where.dli_fbase;
				}
				at += snprintf(line + at, sizeof(line) - (size_t)at, " %s%s+0x%llx(%s)", depth ? "<- " : "", image,
				    (unsigned long long)offset, where.dli_sname != NULL ? where.dli_sname : "?");
			}
			say("%s\n", line);
		}
		memset(prof_table, 0, sizeof(prof_table));
		taken = looks = 0;
	}
	return NULL;
}

/* P12.3.1 control-plane observer only while a diagnostic profile has
 * actually been applied. Never touch a GL context from this worker.
 * Stop on requested mode0, failed read or 180s cap; default mode0
 * has no persistent timer/wakeups. Rendering applies the mode itself. */
static unsigned p1231_control_running;
static void *
p1231_control_worker(void *unused)
{
    (void)unused;
    int previous=-1;
    for(unsigned i=0;i<360;i++){
        int mode=-1;
        size_t size=sizeof(mode);
        if(sysctlbyname("kern.hakios.p122_diag_mode",&mode,&size,NULL,0)!=0 ||
            size!=sizeof(mode) || mode<0 || mode>2)break;
        if(mode!=previous){
            say("p1231-control: requested=%d observed=1 applied_unknown=1\n",mode);
            previous=mode;
        }
        if(mode==0)break;
        usleep(500000);
    }
    __atomic_store_n(&p1231_control_running,0,__ATOMIC_RELEASE);
    return NULL;
}
static void
p1231_control_start(void)
{
    const char *name=getprogname();
    if(!name || strcmp(name,"backboardd"))return;
    unsigned expected=0;
    if(!__atomic_compare_exchange_n(&p1231_control_running,&expected,1,false,
        __ATOMIC_ACQ_REL,__ATOMIC_RELAXED))return;
    pthread_t worker;
    if(pthread_create(&worker,NULL,p1231_control_worker,NULL)==0)
        pthread_detach(worker);
    else
        __atomic_store_n(&p1231_control_running,0,__ATOMIC_RELEASE);
}
/* Per-frame delta is taken before either legacy accumulator is reset.
 * No off-thread access to GL or a destroyed context. Idle tails are
 * explicitly partial: periodic cumulative checkpoints are retained. */
static void p1543_gl_values(struct eagl *e,uint64_t *v){
    struct s9_p1279_gl *p=&e->p1279;
    memset(v,0,W_N*sizeof(*v));
    v[W_FRAMES]=p->frames;v[W_BLIT]=p->blit_n;v[W_FINISH]=p->finish_n;v[W_FENCE]=p->fence_n;v[W_FLUSH]=p->flush_n;
    v[W_UPLOAD_N]=p->upload_n;v[W_UPLOAD_BYTES]=p->upload_bytes;v[W_HASH_BYTES]=p->hash_bytes;v[W_HASH_US]=p->hash_us;
    v[W_DRAW]=p->p13_draw;v[W_PRESENT]=p->p13_present;v[W_SYNC]=p->p13_sync;v[W_COPY]=p->p13_copy;
    v[W_STAGE_N]=p->p13_stage_n;v[W_CPU_N]=p->cpu_n;v[W_CPU_US]=p->cpu;v[W_PAIRED_WALL]=p->paired_wall;
    v[W_G2_ATTEMPTS]=e->g2.attempts;v[W_G2_CANDIDATES]=e->g2.cache_same;v[W_G2_SKIP]=e->g2.skipped;v[W_G2_EXEC]=e->g2.executed;
    v[W_SHARE_OK]=p->share_n[P9_SHARE_OK];v[W_INVERT]=p->share_n[P9_INVERT];
    v[W_SHARE_BACKEND]=p->share_n[P9_SHARE_BACKEND];v[W_MIRROR_OK]=p->share_n[P9_MIRROR_OK];
    v[W_SAME_SEED]=p->same_seed_hash_same;v[W_DIRTY_SEED]=p->same_seed_hash_dirty;
    v[W_SAME_BYTES]=p->seed_hash_bytes[0];v[W_SAME_US]=p->seed_hash_us[0];
    v[W_COMPARE_N]=p->p11_compare_n;v[W_COMPARE_BYTES]=p->p11_compare_bytes;v[W_COMPARE_US]=p->p11_compare_us;v[W_EQUAL]=p->p11_equal;
    v[W_SNAPSHOT_BYTES]=p->p11_snapshot_bytes;v[W_SNAPSHOT_US]=p->p11_snapshot_us;v[W_AUDIT_DIRTY]=p->p11_audit_dirty;
    v[W_G2_INVALID]=e->g2.cache_invalid;v[W_G2_DIFFERENT]=e->g2.cache_different;v[W_G2_CLIENT_SAME]=e->g2.client_same;v[W_G2_UNIT_MISMATCH]=e->g2.native_unit_mismatch;
}
/* Only immutable value copies cross threads. Context is an opaque label,
 * never dereferenced by the deadline reporter. */
static void p1544_gl_report(const struct s9_p1543_wake *w,uintptr_t label,unsigned fault,unsigned mode,unsigned stride,unsigned final,unsigned retained){
    if(!w->gen || !w->last)return;
    const uint64_t *v=w->sum;
#define W64(i) ((unsigned long long)v[i])
    say("p1543-gl-wake: gen=%u pid=%d ctx=%p instance=%u first=%llu last=%llu start=%llu until=%llu final=%u partial=%u frames=%llu blit=%llu finish=%llu fence=%llu flush=%llu upload_n=%llu upload_bytes=%llu hash_bytes=%llu hash_us=%llu readback_n=%llu readback_bytes=%llu direct=%llu mirror=%llu copied=%llu invert=%llu blur=%llu retained=%u scope=completed_frames\n",
        w->gen,getpid(),(void*)label,w->instance,(unsigned long long)w->first,(unsigned long long)w->last,(unsigned long long)w->start,(unsigned long long)w->until,final,w->partial,
        W64(W_FRAMES),W64(W_BLIT),W64(W_FINISH),W64(W_FENCE),W64(W_FLUSH),W64(W_UPLOAD_N),W64(W_UPLOAD_BYTES),W64(W_HASH_BYTES),W64(W_HASH_US),W64(W_READBACK_N),W64(W_READBACK_BYTES),W64(W_TARGET_DIRECT),W64(W_TARGET_MIRROR),W64(W_TARGET_COPY),W64(W_TARGET_INVERT),W64(W_BLUR),retained);
    say("p1543-gl-cost: gen=%u pid=%d ctx=%p instance=%u last=%llu stage_n=%llu draw_us=%llu pre_sync_us=%llu sync_us=%llu copy_us=%llu cpu_samples=%llu cpu_us=%llu paired_wall_us=%llu g2_attempt=%llu g2_candidate=%llu g2_skip=%llu g2_exec=%llu g2_fault=%u share_ok=%llu share_invert=%llu share_backend=%llu mirror_ok=%llu retained=%u scope=nested_sampled_not_GPU_time\n",
        w->gen,getpid(),(void*)label,w->instance,(unsigned long long)w->last,W64(W_STAGE_N),W64(W_DRAW),W64(W_PRESENT),W64(W_SYNC),W64(W_COPY),W64(W_CPU_N),W64(W_CPU_US),W64(W_PAIRED_WALL),
        W64(W_G2_ATTEMPTS),W64(W_G2_CANDIDATES),W64(W_G2_SKIP),W64(W_G2_EXEC),fault,W64(W_SHARE_OK),W64(W_INVERT),W64(W_SHARE_BACKEND),W64(W_MIRROR_OK),retained);
    say("p1544-gl-freshness: gen=%u pid=%d ctx=%p instance=%u last=%llu mode=%u stride=%u same=%llu dirty=%llu same_bytes=%llu same_us=%llu compares=%llu compare_bytes=%llu compare_us=%llu equal=%llu snapshot_bytes=%llu snapshot_us=%llu audit_dirty=%llu g2_invalid=%llu g2_different=%llu g2_client_same=%llu g2_unit_mismatch=%llu mode0_frames=%llu mode1_frames=%llu mode2_frames=%llu retained=%u scope=completed_frame_deltas\n",
        w->gen,getpid(),(void*)label,w->instance,(unsigned long long)w->last,mode,stride,W64(W_SAME_SEED),W64(W_DIRTY_SEED),W64(W_SAME_BYTES),W64(W_SAME_US),W64(W_COMPARE_N),W64(W_COMPARE_BYTES),W64(W_COMPARE_US),W64(W_EQUAL),W64(W_SNAPSHOT_BYTES),W64(W_SNAPSHOT_US),W64(W_AUDIT_DIRTY),W64(W_G2_INVALID),W64(W_G2_DIFFERENT),W64(W_G2_CLIENT_SAME),W64(W_G2_UNIT_MISMATCH),W64(W_MODE0),W64(W_MODE1),W64(W_MODE2),retained);
    if(final)say("p1545-gl-target: gen=%u pid=%d ctx=%p instance=%u last=%llu mirror_us=%llu mirror_bytes=%llu geom_ok=%llu invert=%llu other=%llu fbo_probe=%llu fbo_bad=%llu retained=%u scope=cpu_wall_mirror_not_gpu_execution\n",
        w->gen,getpid(),(void*)label,w->instance,(unsigned long long)w->last,W64(W_MIRROR_US),W64(W_MIRROR_BYTES),W64(W_DIRECT_GEOM_OK),W64(W_DIRECT_INVERT),W64(W_DIRECT_OTHER),W64(W_FBO_PROBE),W64(W_FBO_BAD),retained);
    if(final)for(unsigned i=0;i<P1544_SURFACES && w->surfaces[i].id;i++){
        const struct s9_p1544_surface *r=&w->surfaces[i];
        say("p1544-gl-surface: gen=%u pid=%d ctx=%p instance=%u last=%llu id=%u tex=%u status=%x span=%llu hash_n=%llu hash_bytes=%llu hash_us=%llu same=%llu dirty=%llu compares=%llu compare_bytes=%llu compare_us=%llu equal=%llu snapshot_bytes=%llu snapshot_us=%llu dropped=%llu scope=large_backend_reject_completed_frames\n",
            w->gen,getpid(),(void*)label,w->instance,(unsigned long long)w->last,r->id,r->texture,r->status,(unsigned long long)r->span,
            (unsigned long long)r->hash_n,(unsigned long long)r->hash_bytes,(unsigned long long)r->hash_us,(unsigned long long)r->same,(unsigned long long)r->dirty,
            (unsigned long long)r->compare_n,(unsigned long long)r->compare_bytes,(unsigned long long)r->compare_us,(unsigned long long)r->equal,
            (unsigned long long)r->snapshot_bytes,(unsigned long long)r->snapshot_us,(unsigned long long)w->surface_dropped);
    }
#undef W64
}
struct p1544_saved {struct s9_p1543_wake w;uintptr_t label;unsigned fault,mode,stride;};
static struct p1544_saved p1544_saved[8];
static pthread_mutex_t p1544_saved_lock=PTHREAD_MUTEX_INITIALIZER;
static unsigned p1544_worker_gen;
static void *p1544_deadline_worker(void *unused){
    (void)unused;
    for(;;){
        struct p1544_saved copy[8];unsigned n=0;uint64_t next=0,now=mach_absolute_time();
        pthread_mutex_lock(&p1544_saved_lock);
        for(unsigned i=0;i<8;i++){
            struct p1544_saved *s=&p1544_saved[i];
            if(!s->w.gen)continue;
            if(now>=s->w.until){copy[n++]=*s;memset(s,0,sizeof(*s));}
            else if(!next || s->w.until<next)next=s->w.until;
        }
        if(!next)p1544_worker_gen=0;
        pthread_mutex_unlock(&p1544_saved_lock);
        for(unsigned i=0;i<n;i++)p1544_gl_report(&copy[i].w,copy[i].label,copy[i].fault,copy[i].mode,copy[i].stride,1,1);
        if(!next)return NULL;
        (void)mach_wait_until(next);
    }
}
static bool p1544_save_frame(struct eagl *e){
    struct s9_p1543_wake *w=&e->p1543;
    if(!w->last || pthread_mutex_trylock(&p1544_saved_lock)!=0){w->partial++;return false;}
    unsigned i=0,free_slot=8;
    for(;i<8;i++){
        if(p1544_saved[i].w.gen==w->gen && p1544_saved[i].w.instance==w->instance)break;
        if(!p1544_saved[i].w.gen && free_slot==8)free_slot=i;
    }
    if(i==8)i=free_slot;
    if(i==8){w->partial++;pthread_mutex_unlock(&p1544_saved_lock);return false;}
    p1544_saved[i]=(struct p1544_saved){.w=*w,.label=(uintptr_t)e,.fault=e->g2_fault,.mode=e->p11_mode,.stride=e->p1522_hash_stride};
    if(!p1544_worker_gen){
        pthread_t worker;
        p1544_worker_gen=w->gen;
        if(pthread_create(&worker,NULL,p1544_deadline_worker,NULL)==0)pthread_detach(worker);
        else{p1544_worker_gen=0;w->partial++;memset(&p1544_saved[i],0,sizeof(p1544_saved[i]));pthread_mutex_unlock(&p1544_saved_lock);return false;}
    }
    pthread_mutex_unlock(&p1544_saved_lock);return true;
}
static void p1543_gl_report(struct eagl *e,unsigned final){
    struct s9_p1543_wake *w=&e->p1543;
    if(!w->gen || w->closed)return;
    p1544_gl_report(w,(uintptr_t)e,e->g2_fault,e->p11_mode,e->p1522_hash_stride,final,0);
    if(final)w->closed=1;
}
static void p1543_gl_begin(struct eagl *e){
    if(!p1543_wake_on)return;
    struct s9_p1543_wake *w=&e->p1543;
    uint64_t at=mach_absolute_time();
    if(w->gen && !w->closed && at>=w->until)p1543_gl_report(e,1);
    if(!w->poll_at || e->began-w->poll_at>=250000u){
        w->poll_at=e->began;
        char row[256]={0};size_t len=sizeof(row);unsigned state=0,gen=0,park=0;
        unsigned long long start=0,until=0;
        bool read_ok=sysctlbyname("kern.hakios.p1543_wake_window",row,&len,NULL,0)==0;
        if(read_ok &&
           sscanf(row,"version=1 state=%u gen=%u park=%u start=%llu until=%llu",&state,&gen,&park,&start,&until)==5 &&
           state==3 && gen && start && at>=start && at<until && gen!=w->gen){
            if(w->gen && !w->closed)p1543_gl_report(e,1);
            unsigned instance=w->instance?w->instance:__atomic_add_fetch(&p1543_context_serial,1,__ATOMIC_RELAXED);
            memset(w,0,sizeof(*w));w->instance=instance;w->gen=gen;w->start=start;w->until=until;w->poll_at=e->began;w->report_at=e->began;
        }else if(w->gen && !w->closed && read_ok && state==5){w->partial++;p1543_gl_report(e,1);}
    }
    if(!w->gen || w->closed || at<w->start || at>=w->until)return;
    if(w->frame_live)w->partial++;
    w->frame_live=1;if(!w->first)w->first=at;
    memset(w->extra,0,sizeof(w->extra));memset(w->frame_surfaces,0,sizeof(w->frame_surfaces));w->frame_surface_dropped=0;w->frame_mode=e->p11_mode;p1543_gl_values(e,w->base);
}
static void p1543_gl_end(struct eagl *e,uint64_t after){
    if(!p1543_wake_on || !e->p1543.frame_live)return;
    struct s9_p1543_wake *w=&e->p1543;uint64_t v[W_N];
    p1543_gl_values(e,v);uint64_t at=mach_absolute_time();
    if(w->frame_mode!=e->p11_mode || w->frame_mode>2)w->partial++;
    else w->extra[W_MODE0+w->frame_mode]++;
    bool accepted=s9_p1543_accumulate(w,v,at);
    bool saved=accepted && p1544_save_frame(e);
    if(at>=w->until)p1543_gl_report(e,1);
    else if(accepted && (!saved || !w->checkpoint_frames || w->sum[W_FRAMES]-w->checkpoint_frames>=16u || (after>=w->report_at && after-w->report_at>=500000u))){
        p1543_gl_report(e,0);w->report_at=after;w->checkpoint_frames=(unsigned)w->sum[W_FRAMES];
    }
}
/* Before the first drawing of a frame: the textures whose IOSurfaces somebody has written to since. */
static void
frame_begin(struct eagl *e)
{
	GLint bound = 0;
	bool rebound = false;

	if (e->in_frame) {
		return;
	}
	e->in_frame = true;
	e->began = now_us();
    p11_policy_poll(e);
	/* A render-idle process need not manufacture frames to ACK a request.
	 * Poll immediately on the first resumed frame and at most 250ms apart
	 * while active; only the render thread mutates its own context. */
	if(p122_enabled && (!e->p1231_poll_us || e->began-e->p1231_poll_us>=250000 ||
	    (e->frames%16u)==0u)){
		e->p1231_poll_us=e->began;
		int hashmode=0;
		size_t hsize=sizeof(hashmode);
		if(sysctlbyname(p1279_gl_on?"kern.hakios.p1279_hash_mode":"kern.hakios.p1231_hash_mode",&hashmode,&hsize,NULL,0)!=0 ||
		    hsize!=sizeof(hashmode) || hashmode<0 || hashmode>2)hashmode=0;
		if(e->p1231_hash_mode!=(unsigned)hashmode){
			e->p1231_hash_mode=(unsigned)hashmode;
			s9_p122_frame_reset(&e->p122_window);
			s9_gl_diag_reset_window(&e->diag);
			s9_gl_stage_reset(&e->glstage);
			s9_gl_cost_reset(&e->glcost);
			s9_g2_reset_counters(&e->g2);
			e->p0_hashes=e->p0_scalar=e->p0_verified=e->p0_mismatch=0;
			e->p124_migrations=e->p124_verify_skipped=0;
			e->p124_create_n=e->p124_remove_n=e->p124_create_samples=e->p124_remove_samples=0;
			e->p124_create_us=e->p124_remove_us=0;
			say("p1231-hash: applied=%d context=%p\n",hashmode,(void*)e);
		}
		int value=0;
		size_t size=sizeof(value);
		bool mode_ok=sysctlbyname("kern.hakios.p122_diag_mode",&value,&size,NULL,0)==0 &&
		    size==sizeof(value) && value>=0 && value<=2;
		if(!mode_ok)value=0; /* fail minimal; never claim an ACK on a read error */
		int trial=0;size_t trial_size=sizeof(trial);
		bool trial_on=p127542_g2_available && mode_ok && value==0 && hashmode==0 && !e->g2_fault &&
		    sysctlbyname("kern.hakios.p127542_g2",&trial,&trial_size,NULL,0)==0 && trial_size==sizeof(trial) && trial==1;
		/* Rev7 uses the verified context path, never the global bypass. */
		if(!trial_on && p1277_g2_available && mode_ok && (p1279_gl_on || (value==0 && hashmode==0)) && !e->g2_fault){
		    trial=0;trial_size=sizeof(trial);
		    trial_on=sysctlbyname("kern.hakios.p1277_g2",&trial,&trial_size,NULL,0)==0 && trial_size==sizeof(trial) && trial==1;
		}
		if(trial_on!=e->p127542_g2){
		    say("p127542-g2: enabled=%u context=%p skipped=%u fault=%u\n",trial_on,(void*)e,e->g2.skipped,e->g2_fault);
		    e->p127542_g2=trial_on;s9_g2_invalidate(&e->g2);e->g2.verify_serial=0;
		}
		if(e->p122_mode_seen!=(unsigned)(value+1)){
			e->p122_mode_seen=(unsigned)(value+1);
			glstage_on=value>=1;
			glcost_on=value>=2;
			s9_gl_stage_reset(&e->glstage);
			s9_gl_cost_reset(&e->glcost);
			s9_p122_frame_reset(&e->p122_window);
			s9_gl_diag_reset_window(&e->diag);
			s9_g2_reset_counters(&e->g2);
			e->p124_create_n=e->p124_remove_n=e->p124_create_samples=e->p124_remove_samples=0;
			e->p124_create_us=e->p124_remove_us=0;
			if(mode_ok)say("p122-gl: mode=%d ack=kernel_sysctl mode0=minimal mode1=stage mode2=GL_slots cpu_clock=thread_sampled_rotating_1in16 effects=none\n",value);
			if(!mode_ok){say("p1231-control: read_failed fallback_minimal=1\n");e->p122_mode_seen=0;}
			if(value>0)p1231_control_start();
		}
	}
	e->p122_cpu_sample_valid=false;
    e->p1279_sample=p1279_gl_on && s9_p123_sample_frame(e->frames);
    if(p1279_gl_on)s9_p1279_begin(&e->p1279,e->began);
    p1543_gl_begin(e);
	if(p122_enabled && !e->p122_window.frames)e->p123_first_ticks=mach_absolute_time();
	if(p122_enabled && (p1279_gl_on || e->p122_mode_seen>1) && s9_p123_sample_frame(e->frames)){
		e->p1279_cpu_wall_start=now_us();
        e->p1279_cpu_thread=(uint64_t)(uintptr_t)pthread_self();
        e->p122_cpu_sample_valid=p122_thread_cpu_us(&e->p122_cpu_began_us)!=0;
	}
	if (prof_us != 0 && prof_thread == MACH_PORT_NULL) {
		pthread_t sampler;

		prof_thread = mach_thread_self();
		pthread_create(&sampler, NULL, prof_main, NULL);
		say("hakios-gl: the drawing thread's profile, a look every %u us (glprof)\n", prof_us);
	}
	eagl_tracing = e->frames + 1 >= trace_first && e->frames + 1 <= trace_last;
	if ((trace_at != 0 && e->began >= trace_at) || (trace_draws != 0 && e->last_draws == trace_draws) || trace_function_met) {
		trace_left = trace_frames;      /* (once) */
		trace_at = 0;
		trace_draws = 0;
		trace_function_met = 0;
		trace_function = -1;
	}
	trace_placing = 0;
	if (trace_left != 0) {
		trace_left--;
		eagl_tracing = !trace_placed;
		trace_placing = trace_placed;
	} else if (eagl_tracing && trace_placed) {
		/* (gltrace=FIRST-LAST with gltrace_place: a line a draw for those frames too) */
		eagl_tracing = 0;
		trace_placing = 1;
	}
	if (eagl_tracing) {
		eagl_trace("---- frame %u (framebuffer %u)\n", e->frames + 1, e->framebuffer);
	}
	for (unsigned i = 0; i < e->image_count; i++) {
		struct image *image = &e->images[i];

		if (image->target || image->shared || IOSurfaceGetSeed(image->surface) == image->seed) {
			continue;
		}
		if (!rebound) {
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
			rebound = true;
		}
		glBindTexture(image->to, image->texture);
		surface_to_texture(e, image);
		e->image_counts.refills++;
		e->image_counts.refill_bytes += IOSurfaceGetBytesPerRow(image->surface) * (size_t)image->height;
	}
	if (rebound) {
		glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
	}
}

/*
 * glFlush, glFinish: what was drawn must be where the display takes it from. `finished`: the
 * library has been waited for already.
 */
static void frame_functions(struct eagl *e);
/*
 * P5 frame boundary observer. This is **not** the underlying source of
 * CoreAnimation's 10Hz timer; the only proven event is the EAGL
 * glFlush/glFinish call completing this context's frame. No GL operations,
 * display synchronization or surface CRC is introduced by P5.
 */
static void
p5_frame_observe(struct eagl *e,uint64_t after,
    enum s9_p4_end_reason reason)
{
    uint32_t mode,phase;
    struct s9_p5_frame_event event;
    struct s9_p5_frame_group *w=&e->p5_window;
    if(e->frames%60==1){
        int32_t value=0;
        size_t n=sizeof(value);
        if(sysctlbyname("kern.hakios.p5_mode",&value,&n,NULL,0)==0 &&
            n==sizeof(value) && value>=0 && value<=2)
            __atomic_store_n(&p5_mode_cached,(uint32_t)value,__ATOMIC_RELEASE);
        n=sizeof(value);
        if(sysctlbyname("kern.hakios.p5_phase",&value,&n,NULL,0)==0 &&
            n==sizeof(value) && value>=0 && value<=99)
            __atomic_store_n(&p5_phase_cached,(uint32_t)value,__ATOMIC_RELEASE);
        int32_t p6mode=0,p6flags=0;
        n=sizeof(p6mode);
        if(sysctlbyname("kern.hakios.p6_mode",&p6mode,&n,NULL,0)!=0 || n!=sizeof(p6mode))p6mode=0;
        n=sizeof(p6flags);
        if(sysctlbyname("kern.hakios.p6_flags",&p6flags,&n,NULL,0)!=0 || n!=sizeof(p6flags))p6flags=0;
        __atomic_store_n(&p6_ca_cached,p6mode>0 && (p6flags&16)?(uint32_t)p6mode:0u,__ATOMIC_RELEASE);
        n=sizeof(value);value=0;
        if(sysctlbyname("kern.hakios.p66_mode",&value,&n,NULL,0)!=0 || n!=sizeof(value))value=0;
        __atomic_store_n(&p66_mode_cached,value>0?1u:0u,__ATOMIC_RELEASE);
        n=sizeof(value);value=0;
        if(sysctlbyname("kern.hakios.p67_mode",&value,&n,NULL,0)!=0 || n!=sizeof(value))value=0;
        __atomic_store_n(&p67_mode_cached,value>0?1u:0u,__ATOMIC_RELEASE);
        n=sizeof(value);value=0;
        if(sysctlbyname("kern.hakios.p611_mode",&value,&n,NULL,0)!=0 || n!=sizeof(value))value=0;
        __atomic_store_n(&p611_mode_cached,value>0?1u:0u,__ATOMIC_RELEASE);
        n=sizeof(value);value=0;
        if(sysctlbyname("kern.hakios.p612_mode",&value,&n,NULL,0)!=0 || n!=sizeof(value))value=0;
        __atomic_store_n(&p612_mode_cached,value>0?1u:0u,__ATOMIC_RELEASE);
        n=sizeof(value);
        if(sysctlbyname("kern.hakios.p6_phase",&value,&n,NULL,0)==0 &&
            n==sizeof(value) && value>=0 && value<=99)
            __atomic_store_n(&p6_phase_cached,(uint32_t)value,__ATOMIC_RELEASE);
    }
    mode=__atomic_load_n(&p5_mode_cached,__ATOMIC_ACQUIRE);
    phase=mode?__atomic_load_n(&p5_phase_cached,__ATOMIC_ACQUIRE):
        __atomic_load_n(&p6_phase_cached,__ATOMIC_ACQUIRE);
    if(!mode)mode=__atomic_load_n(&p6_ca_cached,__ATOMIC_ACQUIRE);
    if(!mode){
        if(e->p5_group_mode){
            s9_p5_frame_reset(w);
            e->p5_last_frame_end_us=0;
            e->p5_group_mode=0;
        }
        e->p5_large_target_draws=e->p5_other_draws=0;
        return;
    }
    if(e->p5_group_mode!=mode || e->p5_group_phase!=phase){
        s9_p5_frame_reset(w);
        e->p5_group_mode=mode;e->p5_group_phase=phase;
        e->p5_last_frame_end_us=0;
        say("p5-gl: armed up=%llu.%03llus phase=%u mode=%u source=EAGL_frame_end_not_CA_timer no_render_changes=1\n",
            after/1000000,(after/1000)%1000,phase,mode);
    }
    memset(&event,0,sizeof(event));
    event.draws=e->draws;
    event.clears=e->clears;
    event.uploads=e->uploads;
    event.large_target_draws=e->p5_large_target_draws;
    event.other_draws=e->p5_other_draws;
    event.checked=e->p4_checked;event.same=e->p4_same;
    event.changed=e->p4_changed;event.skipped=e->p4_skipped;
    event.frame_end=(uint32_t)reason;
    event.duration_us=after>=e->began?after-e->began:0;
    event.gap_us=e->p5_last_frame_end_us && after>=e->p5_last_frame_end_us?
        after-e->p5_last_frame_end_us:0;
    e->p5_last_frame_end_us=after;
    /* First GL after prolonged absence: useful for correlating
     * GenericARMPE display on, NOT proof why the timer fired. */
    if(event.gap_us>=2000000ull) {
        say("p5-gl-resume: up=%llu.%03llus phase=%u gap_ms=%llu draws=%u clears=%u uploads=%u checked=%u changed=%u large_draws=%u source=EAGL_after_quiet\n",
            after/1000000,(after/1000)%1000,phase,event.gap_us/1000,
            event.draws,event.clears,event.uploads,event.checked,
            event.changed,event.large_target_draws);
    }
    s9_p5_frame_add(w,&event,e->frames);
    if(w->frames==60){
        say("p5-gl: up=%llu.%03llus phase=%u mode=%u frames=%u..%u n=%u draws=%llu large_draws=%u other_draws=%u clears=%llu uploads=%llu checked=%llu same=%llu changed=%llu skipped=%llu changed_frames=%u unchecked_frames=%u large_target_frames=%u upload_frames=%u flush=%u finish=%u finish_obj=%u fast17=%u fast33=%u slow120=%u cpu_avg_us=%llu source=EAGL_not_CA_timer\n",
            after/1000000,(after/1000)%1000,phase,mode,e->frames-59,e->frames,
            w->frames,(unsigned long long)w->draws,w->large_target_draws,
            w->other_draws,(unsigned long long)w->clears,(unsigned long long)w->uploads,
            (unsigned long long)w->checked,(unsigned long long)w->same,
            (unsigned long long)w->changed,(unsigned long long)w->skipped,
            w->changed_frames,w->unchecked_frames,w->large_target_frames,w->upload_frames,
            w->gl_flush,w->gl_finish,w->gl_finish_object,w->fast_17ms,
            w->fast_33ms,w->slow_120ms,
            (unsigned long long)(w->elapsed_us/w->frames));
        if(__atomic_load_n(&p6_ca_cached,__ATOMIC_ACQUIRE)) {
            say("p6-ca-gl: up=%llu.%03llus phase=%u n=%u avg_wall_us=%llu draws=%llu target_draws=%u uploads=%llu changed=%llu unchecked=%u same=%llu flush=%u finish=%u cpu_note=EAGL_wall_time_no_CA_stack_or_dirty_proof\n",
                after/1000000,(after/1000)%1000,
                __atomic_load_n(&p6_phase_cached,__ATOMIC_RELAXED),w->frames,
                (unsigned long long)(w->elapsed_us/w->frames),
                (unsigned long long)w->draws,w->large_target_draws,
                (unsigned long long)w->uploads,(unsigned long long)w->changed,
                w->unchecked_frames,(unsigned long long)w->same,w->gl_flush,w->gl_finish);
        }
        if(mode>=2){
            say("p5-gl-burst: up=%llu.%03llus phase=%u n=%u min_gap_us=%llu max_gap_ms=%llu max_draw=%u max_uploads=%u max_changed=%u max_skipped=%u top_frame=%u top_draws=%u top_uploads=%u top_changed=%u top_large_draws=%u cpu_note=wall_time_not_core_cycles\n",
                after/1000000,(after/1000)%1000,phase,w->frames,
                (unsigned long long)w->min_gap_us,
                (unsigned long long)(w->max_gap_us/1000),
                w->max_draws,w->max_uploads,w->max_changed,w->max_skipped,
                w->max_draw_frame,w->top_draws,w->top_uploads,
                w->top_changed,w->top_target_draws);
        }
        s9_p5_frame_reset(w);
    }
    e->p5_large_target_draws=e->p5_other_draws=0;
}

/*
 * P4 runtime read-only observer. A sysctl read once per 60 frames (not
 * every draw) lets the USB console change the diagnostic phase without
 * rebooting. No GPU call, fence, hashing, or GL state is changed here.
 *
 * The origin recorded is the GL CALL that completed this context's frame,
 * not the higher-level source of a CoreAnimation/vsync timer callback.
 * A "candidate" is only a frame whose CHECKED IOSurface inputs were
 * unchanged; unchecked inputs and procedural animations can still differ.
 */
static void
p612_frame_observe(struct eagl *e,uint64_t at,uint32_t target_id,
    uint32_t targets,uint32_t mirror,uint32_t shared,uint32_t copy,
    uint32_t api_calls,uint32_t api_positive,uint32_t api_zero,uint32_t api_negative)
{
    uint32_t on=__atomic_load_n(&p612_mode_cached,__ATOMIC_RELAXED);
    uint32_t phase=__atomic_load_n(&p6_phase_cached,__ATOMIC_RELAXED);
    if(!on){
        if(e->p612_last_mode)s9_p612_reset(&e->p612);
        e->p612_last_mode=0;
        return;
    }
    if(!e->p612_last_mode || e->p612_last_phase!=phase){
        s9_p612_reset(&e->p612);
        e->p612_last_mode=1;e->p612_last_phase=phase;
        say("p612: armed up=%llu.%03llus phase=%u EAGL_return_is_NOT_display_scanout correlate_with_fps_lines\n",
            at/1000000,(at/1000)%1000,phase);
    }
    struct s9_p612_frame f={0};
    f.id=target_id;f.targets=targets;f.draws=e->draws;
    f.mirror=mirror;f.shared=shared;f.copy=copy;
    f.api_calls=api_calls;f.api_positive=api_positive;
    f.api_zero=api_zero;f.api_negative=api_negative;
    s9_p612_add(&e->p612,&f);
    struct s9_p612_window *w=&e->p612.group;
    if(w->frames<60)return;
    say("p612-eagl: up=%llu.%03llus phase=%u frames=%u draws=%u single=%u multi=%u unknown=%u switched=%u same=%u alternating=%u target_a=%u target_b=%u third_target=%u mirrored=%u shared=%u copied=%u api_calls=%u api_positive=%u api_zero=%u api_negative=%u scanout=use_fps_not_EAGL_api\n",
        at/1000000,(at/1000)%1000,phase,w->frames,w->draws,
        w->singles,w->multis,w->unknown,w->switched,w->same,w->alternating,
        w->target_a,w->target_b,w->third_targets,
        w->mirror_frames,w->shared_frames,w->copy_frames,
        w->api_calls,w->api_positive,w->api_zero,w->api_negative);
    s9_p612_clear_window(&e->p612);
}
static void
p611_frame_observe(struct eagl *e,uint64_t at)
{
    uint32_t on=__atomic_load_n(&p611_mode_cached,__ATOMIC_RELAXED);
    uint32_t phase=__atomic_load_n(&p6_phase_cached,__ATOMIC_RELAXED);
    if(!on){
        if(e->p611_last_mode)s9_p611_reset(&e->p611);
        e->p611_last_mode=0;
        return;
    }
    if(!e->p611_last_mode || e->p611_last_phase!=phase){
        s9_p611_reset(&e->p611);
        e->p611_last_mode=1;
        e->p611_last_phase=phase;
        say("p611: armed up=%llu.%03llus phase=%u checks=existing samples=1in16 no_extra_hash=1\n",
            at/1000000,(at/1000)%1000,phase);
    }
    struct s9_p611_window *w=&e->p611;
    if(++w->frames<60)return;
    say("p611-hash: up=%llu.%03llus phase=%u frames=%u calls=%u checked=%u checked_same=%u checked_changed=%u skip_sameframe=%u skip_no_base=%u skip_planar=%u skip_seldom=%u samples=%u sample_bytes=%llu sample_us=%llu max_us=%llu sampled_changed=%u overflow=%u no_extra_hash=1\n",
        at/1000000,(at/1000)%1000,phase,w->frames,w->calls,w->checked,
        w->checked_same,w->checked_changed,w->skip_same_frame,w->skip_no_base,
        w->skip_planar,w->skip_seldom,w->samples,
        (unsigned long long)w->sample_bytes,(unsigned long long)w->sample_us,
        (unsigned long long)w->max_sample_us,w->sampled_changed,w->overflow_samples);
    for(unsigned i=0;i<S9_P611_SURFACES;i++){
        const struct s9_p611_surface *s=&w->surfaces[i];
        if(!s->id || !s->samples)continue;
        say("p611-surface: up=%llu.%03llus phase=%u id=%u n=%u bytes=%llu us=%llu max_us=%llu same=%u changed=%u sampling=1in16_not_full_IOsurface_history\n",
            at/1000000,(at/1000)%1000,phase,s->id,s->samples,
            (unsigned long long)s->bytes,(unsigned long long)s->us,
            (unsigned long long)s->max_us,s->same,s->changed);
    }
    s9_p611_reset(w);
}
static void
p66_frame_observe(struct eagl *e, uint64_t after, unsigned presented,
    unsigned in_place, unsigned copied, uint32_t target_id,
    uint32_t target_count, enum s9_p4_end_reason reason)
{
    uint32_t enabled=__atomic_load_n(&p66_mode_cached,__ATOMIC_ACQUIRE);
    uint32_t phase=__atomic_load_n(&p6_phase_cached,__ATOMIC_ACQUIRE);
    if(!enabled){
        if(e->p66_last_mode)s9_p66_reset(&e->p66);
        e->p66_last_mode=0;
        e->p66_last_frame_end_us=0;
        return;
    }
    if(!e->p66_last_mode || e->p66_group_phase!=phase){
        s9_p66_reset(&e->p66);
        e->p66_last_mode=1;
        e->p66_group_phase=phase;
        e->p66_last_frame_end_us=0;
        say("p66: armed up=%llu.%03llus phase=%u target_id_is_IOSurface_not_framebuffer_hash writes=0\n",
            after/1000000,(after/1000)%1000,phase);
    }
    struct s9_p66_event ev;
    memset(&ev,0,sizeof(ev));
    ev.target_id=target_id;ev.targets=target_count;
    ev.draws=e->draws;ev.clears=e->clears;ev.uploads=e->uploads;
    ev.checked=e->p4_checked;ev.same=e->p4_same;
    ev.changed=e->p4_changed;ev.skipped=e->p4_skipped;
    ev.in_place=in_place;ev.copied=copied;ev.presented=presented;
    ev.end_reason=(uint32_t)reason;
    ev.gap_us=e->p66_last_frame_end_us && after>=e->p66_last_frame_end_us?
        after-e->p66_last_frame_end_us:0;
    e->p66_last_frame_end_us=after;
    s9_p66_add(&e->p66,&ev);
    if(e->p66.frames>=60){
        const struct s9_p66_bucket *w=&e->p66;
        say("p66-ca: up=%llu.%03llus phase=%u n=%u draws=%llu clears=%llu uploads=%llu checks=%llu same=%llu changed=%llu skipped=%llu single_target=%u multi_target=%u target_unknown=%u stable_target=%u switched_target=%u input_candidates=%u max_streak=%u unchecked_frames=%u skipped_frames=%u changed_frames=%u no_draw=%u not_presented=%u flush=%u long_gap=%u output_pixels=unverified skip_applied=0\n",
            after/1000000,(after/1000)%1000,phase,w->frames,
            (unsigned long long)w->draws,(unsigned long long)w->clears,
            (unsigned long long)w->uploads,(unsigned long long)w->checked,
            (unsigned long long)w->same,(unsigned long long)w->changed,
            (unsigned long long)w->skipped,w->single_target,w->multi_target,
            w->unknown_target,w->stable_target,w->switched_target,
            w->input_candidate_frames,w->max_candidate_streak,
            w->unchecked_frames,w->skipped_frames,w->changed_frames,
            w->no_draw_frames,w->nonpresented_frames,w->flush_frames,
            w->long_gap_frames);
        s9_p66_reset(&e->p66);
    }
}
static void
p4_frame_observe(struct eagl *e, uint64_t after, unsigned presented,
    unsigned in_place, unsigned copied, enum s9_p4_end_reason reason)
{
    uint32_t mode, phase;
    struct s9_p4_frame_event ev;
    struct s9_p4_frame_window *w = &e->p4_window;
    if (e->frames % 60 == 1) {
        int32_t value = 0;
        size_t n = sizeof(value);
        if (sysctlbyname("kern.hakios.p4_mode", &value, &n, NULL, 0) == 0 &&
            n == sizeof(value) && value >= 0 && value <= 2)
            __atomic_store_n(&p4_mode_cached, (uint32_t)value, __ATOMIC_RELEASE);
        n = sizeof(value);
        if (sysctlbyname("kern.hakios.p4_phase", &value, &n, NULL, 0) == 0 &&
            n == sizeof(value) && value >= 0 && value <= 99)
            __atomic_store_n(&p4_phase_cached, (uint32_t)value, __ATOMIC_RELEASE);
    }
    mode = __atomic_load_n(&p4_mode_cached, __ATOMIC_ACQUIRE);
    phase = __atomic_load_n(&p4_phase_cached, __ATOMIC_ACQUIRE);
    if (mode != 0) {
        if (e->p4_window_mode != mode || e->p4_window_phase != phase) {
            s9_p4_frame_reset(w);
            e->p4_last_frame_end_us = 0;
            e->p4_window_mode = mode;
            e->p4_window_phase = phase;
            say("p4-gl: observer armed phase=%u mode=%u at=%llu.%03llus (no draw/present changes)\n",
                phase, mode, after / 1000000, (after / 1000) % 1000);
        }
        memset(&ev, 0, sizeof(ev));
        ev.gl_calls = e->calls;
        ev.gl_draws = e->draws;
        ev.gl_clears = e->clears;
        ev.gl_uploads = e->uploads;
        ev.checked = e->p4_checked;
        ev.same = e->p4_same;
        ev.changed = e->p4_changed;
        ev.skipped = e->p4_skipped;
        ev.host_presents = presented;
        ev.in_place = in_place;
        ev.copied = copied;
        ev.end_reason = (unsigned)reason;
        ev.duration_us = after >= e->began ? after - e->began : 0;
        ev.gap_us = e->p4_last_frame_end_us && after >= e->p4_last_frame_end_us ?
            after - e->p4_last_frame_end_us : 0;
        e->p4_last_frame_end_us = after;
        s9_p4_frame_add(w, &ev);
        if (w->frames >= 60) {
            say("p4-gl: up=%llu.%03llus phase=%u mode=%u frames=%u..%u n=%u gl_calls=%llu draws=%llu clears=%llu uploads=%llu checked=%llu same=%llu changed=%llu skipped=%llu checked_frames=%u candidate=%u no_draw=%u unchecked=%u\n",
                after / 1000000, (after / 1000) % 1000, phase, mode,
                e->frames - w->frames + 1, e->frames, w->frames,
                (unsigned long long)w->calls, (unsigned long long)w->draws,
                (unsigned long long)w->clears, (unsigned long long)w->uploads,
                (unsigned long long)w->checked, (unsigned long long)w->same,
                (unsigned long long)w->changed, (unsigned long long)w->skipped,
                w->frames_checked, w->frames_candidate, w->frames_no_draw,
                w->frames_unchecked);
            say("p4-gl-gap: up=%llu.%03llus phase=%u frame_n=%u gap_lt17=%u gap_17_50=%u gap_50_120=%u gap_ge120=%u gap_unknown=%u end_flush=%u end_finish=%u end_object=%u host_frames=%u host_calls=%llu copy_frames=%u copies=%llu inplace=%llu cpu_avg_us=%llu\n",
                after / 1000000, (after / 1000) % 1000, phase,
                w->frames,w->gap_lt17,w->gap_lt50,w->gap_lt120,
                w->gap_ge120,w->gap_unknown,w->finish_flush,
                w->finish_wait,w->finish_object,w->frames_host_present,
                (unsigned long long)w->presented,w->frames_with_copy,
                (unsigned long long)w->copies,(unsigned long long)w->in_place,
                (unsigned long long)(w->elapsed_us / w->frames));
            s9_p4_frame_reset(w);
        }
    } else if (e->p4_window_mode != 0) {
        s9_p4_frame_reset(w);
        e->p4_window_mode = 0;
        e->p4_last_frame_end_us = 0;
    }
    e->p4_checked = e->p4_same = e->p4_changed = e->p4_skipped = 0;
}

static bool
eagl_is_panfrost(struct eagl *e)
{
	if (e->p1608_panfrost_state == 0) {
		const char *renderer = (const char *)glGetString(GL_RENDERER);
		bool is_pan = strcmp(hakios_gl_library(), "Mesa, off-screen (OSMesa)") == 0 &&
		    renderer != NULL && strstr(renderer, "Panfrost") != NULL;
		e->p1608_panfrost_state = is_pan ? 2u : 1u;
		if (is_pan) {
			static unsigned p1608_said;
			if (!__atomic_exchange_n(&p1608_said, 1u, __ATOMIC_RELAXED)) {
				say("p1608-gl: panfrost_coalesce_flush=1 panfrost_skip_freedreno_fence=%d sync_mode=%d\n",
				    !s9_p1608_should_emit_fence(sync_frames, true) ? 1 : 0, sync_frames);
			}
		}
	}
	return e->p1608_panfrost_state == 2u;
}

static bool
eagl_has_drawn_mirror(const struct eagl *e)
{
	for (unsigned i = 0; i < e->image_count; i++) {
		if (e->images[i].target && e->images[i].drawn && e->images[i].mirror != 0) {
			return true;
		}
	}
	return false;
}

static void
frame_end(struct eagl *e, bool finished, enum s9_p4_end_reason end_reason)
{
	static unsigned unfollowed;
	uint64_t before, sync_began, waited, after;
	unsigned copied = 0, in_place = 0, presented = 0, mirror_blitted = 0;
	bool is_panfrost = eagl_is_panfrost(e);
	uint32_t p66_target_id=0,p66_target_count=0;
	uint32_t p612_mirror=0,p612_shared=0,p612_copy=0;
	uint32_t p612_api_calls=0,p612_api_positive=0,p612_api_zero=0,p612_api_negative=0;

	clear_now(e);
	before = now_us();
	for (unsigned i = 0; i < e->image_count; i++) {
		/* Snapshot output targets BEFORE target_to_surface clears .drawn. */
		if ((__atomic_load_n(&p66_mode_cached,__ATOMIC_RELAXED) ||
		    __atomic_load_n(&p612_mode_cached,__ATOMIC_RELAXED)) &&
		    e->images[i].target && e->images[i].drawn) {
			p66_target_count++;
			if (p66_target_count == 1 && e->images[i].surface)
				p66_target_id=IOSurfaceGetID(e->images[i].surface);
			if(__atomic_load_n(&p612_mode_cached,__ATOMIC_RELAXED)) {
				if(e->images[i].mirror)p612_mirror++;
				if(e->images[i].shared)p612_shared++;
				if(!e->images[i].shared)p612_copy++;
			}
		}
		if (e->images[i].target && e->images[i].drawn && e->images[i].mirror != 0) {
			target_to_surface(e, &e->images[i]);    /* (the GPU's copy: before what follows sends it out) */
			in_place++;
			mirror_blitted++;
			/* the display's surface, shown by the host itself: no copy back (hakios_gl_present) */
			int present_result=hakios_gl_present(e->gl, IOSurfaceGetID(e->images[i].surface));
			presented += present_result; /* preserve original return-value semantics */
			if(__atomic_load_n(&p612_mode_cached,__ATOMIC_RELAXED)) {
				p612_api_calls++;
				if(present_result>0)p612_api_positive+=(uint32_t)present_result;
				else if(present_result==0)p612_api_zero++;
				else p612_api_negative++;
			}
			if (!is_panfrost) {
				glFlush();                          /* (also after a glFinish: the copy is new since) */
			}
		}
		if (e->images[i].target && e->images[i].drawn && e->images[i].shared) {
			in_place++;
			if (e->images[i].mirror == 0) {
				int present_result=hakios_gl_present(e->gl, IOSurfaceGetID(e->images[i].surface));
				presented += present_result; /* preserve original return-value semantics */
				if(__atomic_load_n(&p612_mode_cached,__ATOMIC_RELAXED)) {
					p612_api_calls++;
					if(present_result>0)p612_api_positive+=(uint32_t)present_result;
					else if(present_result==0)p612_api_zero++;
					else p612_api_negative++;
				}
			}
		}
	}
	if (mirror_blitted != 0 && is_panfrost) {
		uint64_t fbegan = now_us();
		glFlush();
		if (!finished) {
			e->flushing += now_us() - fbegan;
		}
	}
	sync_began = (glstage_on || e->p1543.frame_live) ? now_us() : before;
	if (in_place != 0 && !finished && pace_frames && presented == in_place && hakios_gl_pace(e->gl)) {
		e->paced++;             /* every surface of it shown by the host (pace_frames) */
	} else if (in_place != 0 && !finished && wait_for_frames) {
		glFinish();             /* the display's driver reads the surface as soon as it is told of it */
	} else if (in_place != 0 && !finished && s9_p1608_should_emit_fence(sync_frames, is_panfrost)) {
		/*
		 * The display's driver waits for the last submission that named the surface -- and Mesa's
		 * freedreno may still hold a batch back after glFlush, to merge it with the next (submit
		 * merging, for small submissions). A fence that is asked to flush and waited for not at all
		 * sends everything held back to the kernel now; the GPU is not waited for. (Taken once for
		 * the cause of frames with parts missing; that was drawing into the surface itself, see
		 * blit_targets.)
		 */
		if(p1279_gl_on)e->p1279.fence_n++;
        GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

		if (sync != NULL) {
			(void)glClientWaitSync(sync, GL_SYNC_FLUSH_COMMANDS_BIT, 0);
			glDeleteSync(sync);
		}
	}
	waited = now_us();
	for (unsigned i = 0; i < e->image_count; i++) {
		if (e->images[i].target && e->images[i].drawn) {
			copied += !e->images[i].shared;
			target_to_surface(e, &e->images[i]);
			if (shown_texture != 0) {
				show_texture(e, &e->images[i]);
			}
		}
	}
	if (!e->in_frame) {
		return;
	}
	after = now_us();
    uint64_t p9_cpu_end=0,p9_wall_end=after;
    bool p9_cpu_ok=p1279_gl_on && e->p122_cpu_sample_valid &&
        e->p1279_cpu_thread==(uint64_t)(uintptr_t)pthread_self() &&
        p122_thread_cpu_us(&p9_cpu_end) && p9_cpu_end>=e->p122_cpu_began_us;
    if(p9_cpu_ok)p9_wall_end=now_us();
	e->in_frame = false;
	e->frames++;
	p5_frame_observe(e,after,end_reason); /* before P4 clears sampled IOSurface deltas */
	p611_frame_observe(e,after);
	p612_frame_observe(e,after,p66_target_id,p66_target_count,
	    p612_mirror,p612_shared,p612_copy,
	    p612_api_calls,p612_api_positive,p612_api_zero,p612_api_negative);
	p66_frame_observe(e,after,presented,in_place,copied,p66_target_id,p66_target_count,end_reason);
	p4_frame_observe(e, after, presented, in_place, copied, end_reason);
	if (latency_lines) {
		uint64_t tpidr;

		/*
		 * "tl: g FRAME began US ended US DRAWS cpu N": microseconds of mach_absolute_time (tools/latency.py), and the
		 * core the frame ended on, which the kernel keeps in TPIDR_EL0's low bits as libsyscall's _os_cpu_number()
		 * reads it (tools/frames.py: whether the slow frames were drawn on the small cores)
		 */
		__asm__ volatile ("mrs %0, TPIDR_EL0" : "=r" (tpidr));
		say("tl: g %u began %llu ended %llu %u cpu %u\n", e->frames, e->began, after, e->draws, (unsigned)(tpidr & 0xfff));
	}
	if (frame_lines) {
		/*
		 * One line a frame, for matching with a screen recording (the kernel's rec_ring, whose log
		 * says when it began in the same time): when the frame ended, in the kernel's time; what was
		 * drawn; into which of the display's surfaces and, of the first draw or clear into it, the
		 * scissor box -- CoreAnimation draws only what has changed, inside that box, and leaves the
		 * rest of the surface as it was --; and the draws of the blur whose radius varies.
		 */
		say("hakios-gl: f %u at %llu.%03llu s: %u draws, %u clears; display surface %u, %u draws into it, box %s %d,%d %dx%d; "
		    "vrd %u vrb %u; %u in place, %u copied; spans %u solid %u blended, ends %u %u; other %u %u\n", e->frames,
		    after / 1000000, after / 1000 % 1000, e->draws, e->clears, e->line.surface, e->line.into_display, e->line.boxed ? "on" : "off", e->line.box[0], e->line.box[1],
		    e->line.box[2], e->line.box[3], e->line.vrd, e->line.vrb, in_place, copied, e->line.solid_spans, e->line.blended_spans,
		    e->line.solid_ends, e->line.blended_ends, e->line.other_spans, e->line.other_ends);
		bzero(&e->line, sizeof(e->line));
		frame_functions(e);
	}
	if (in_place == 0 && copied == 0 && e->draws != 0 && unfollowed < 8) {
		/* (whatever it was drawn into is shown as it is, drawn or not: this is to be seen in the log) */
		unfollowed++;
		say("hakios-gl: frame %u: %u draws, and none into an IOSurface that is known here (framebuffer %u, texture %u)\n",
		    e->frames, e->draws, e->framebuffer, e->colour);
	}
	bool p122_completed_window=false;
	if(p122_enabled){
		uint64_t cpu_now=0;
		int cpu_valid=p1279_gl_on?p9_cpu_ok:(e->p122_cpu_sample_valid && p122_thread_cpu_us(&cpu_now) && cpu_now>=e->p122_cpu_began_us);
        if(p1279_gl_on)cpu_now=p9_cpu_end;
		uint64_t wall=after>=e->began?after-e->began:0;
        if(p1279_gl_on){
            uint64_t paired_wall=p9_wall_end>=e->p1279_cpu_wall_start?p9_wall_end-e->p1279_cpu_wall_start:0;
            uint64_t cpu=cpu_valid?cpu_now-e->p122_cpu_began_us:0;
            if(e->p1279.last && e->began>e->p1279.last && e->began-e->p1279.last>500000u)
                say("p1279-resumed-gl: ctx=%p frame=%u gap_us=%llu wall_us=%llu attach_us=%llu uploads=%u hash_bytes=%llu hash_us=%llu\n",
                    (void*)e,e->frames,(unsigned long long)(e->began-e->p1279.last),(unsigned long long)wall,(unsigned long long)e->attaching,e->uploads,
                    (unsigned long long)e->p1279.frame_hash_bytes,(unsigned long long)e->p1279.frame_hash_us);
            /* Partition only the identical frame wall interval. Upload,
             * hash and per-slot samples are nested and must not be added. */
            if(e->began<=before && before<=sync_began && sync_began<=waited && waited<=after){
                e->p1279.p13_draw+=before-e->began;
                e->p1279.p13_present+=sync_began-before;
                e->p1279.p13_sync+=waited-sync_began;
                e->p1279.p13_copy+=after-waited;
                e->p1279.p13_stage_wall+=wall;e->p1279.p13_stage_n++;
            }else e->p1279.p13_stage_invalid++;
            s9_p1279_frame(&e->p1279,after,wall,e->attaching,e->uploads,
                cpu_valid && cpu<=paired_wall, cpu,paired_wall);
            s9_p1607_finish_frame(&e->p1607,e->draws,e->triangles,e->clears,e->uploads);
            p1543_gl_end(e,after);
            if(s9_p1279_report_due(&e->p1279,after)){
                struct s9_p1279_gl *p=&e->p1279;
                if(p1550_render_on)say("p1550-render: ctx=%p at=%llu frames=%u duplicate=%llu unrolled=%llu bytes=%llu timed_bytes=%llu timed_us=%llu fallback=%d scope=cumulative_full_digest_no_new_skip\n",
                    (void*)e,(unsigned long long)mach_absolute_time(),e->frames,(unsigned long long)e->p1550_duplicate,
                    (unsigned long long)e->p1550_unrolled,(unsigned long long)e->p1550_unrolled_bytes,
                    (unsigned long long)e->p1550_timed_bytes,(unsigned long long)e->p1550_timed_us,
                    __atomic_load_n(&p0hash_disabled,__ATOMIC_RELAXED));
                say("p1279-gl: ctx=%p first_us=%llu last_us=%llu frames=%u wall_us=%llu max_us=%llu attach_us=%llu zero_refill_frames=%u zero_wall_us=%llu zero_hash_bytes=%llu zero_hash_us=%llu hash_bytes=%llu hash_us=%llu hash_same=%u hash_dirty=%u cpu_samples=%u cpu_us=%llu paired_wall_us=%llu sampled_frame_slots=1in16\n",
                    (void*)e,(unsigned long long)p->first,(unsigned long long)after,p->frames,
                    (unsigned long long)p->wall,(unsigned long long)p->max_wall,(unsigned long long)p->attach,
                    p->zero_frames,(unsigned long long)p->zero_wall,(unsigned long long)p->zero_hash_bytes,(unsigned long long)p->zero_hash_us,
                    (unsigned long long)p->hash_bytes,(unsigned long long)p->hash_us,p->hash_same,p->hash_dirty,
                    p->cpu_n,(unsigned long long)p->cpu,(unsigned long long)p->paired_wall);
                if(p1552_render_on)say("p1552-gl-efficiency: pid=%d ctx=%p paired=%llu fallback=%llu unpack_elided=%llu shared_elided=%llu scope=cumulative_no_new_hash_skip\n",
                    getpid(),(void*)e,(unsigned long long)e->p1552_policy_pairs,(unsigned long long)e->p1552_policy_fallback,(unsigned long long)e->p1552_unpack_elided,(unsigned long long)e->p1552_shared_elided);
                say("p1539-gl-policy: pid=%d ctx=%p shared=%llu reads=%llu scope=policy_poll_only\n",
                    getpid(),(void*)e,(unsigned long long)e->p1539_policy_shared,(unsigned long long)e->p1539_policy_reads);
                say("p1542-gl-policy: pid=%d ctx=%p local=%llu contended=%llu expired=%llu ineligible=%llu failed=%llu scope=overlapping_observations\n",getpid(),(void*)e,(unsigned long long)e->p1542_policy_local,(unsigned long long)e->p1542_policy_contended,(unsigned long long)e->p1542_policy_expired,(unsigned long long)e->p1542_policy_ineligible,(unsigned long long)e->p1542_policy_failed);
                say("p1522-gl-timing: ctx=%p last_stride=%u hashes=%u timed=%u timed_bytes=%llu timed_us=%llu scope=observed_not_scaled\n",
                    (void*)e,e->p1522_hash_stride?e->p1522_hash_stride:1u,p->p1522_hash_n,p->p1522_timed_n,
                    (unsigned long long)p->p1522_timed_bytes,(unsigned long long)p->hash_us);
                say("p12713-gl-stage: ctx=%p n=%u invalid=%u wall_us=%llu draw_us=%llu pre_sync_us=%llu sync_us=%llu copy_us=%llu first_upload_n=%u first_upload_us=%llu refill_n=%u refill_us=%llu nested_upload=1\n",
                    (void*)e,p->p13_stage_n,p->p13_stage_invalid,(unsigned long long)p->p13_stage_wall,(unsigned long long)p->p13_draw,
                    (unsigned long long)p->p13_present,(unsigned long long)p->p13_sync,(unsigned long long)p->p13_copy,
                    p->p13_first_n,(unsigned long long)p->p13_first_us,p->p13_refill_n,(unsigned long long)p->p13_refill_us);
                say("p12714-gl-draw: pid=%d ctx=%p arrays_n=%u arrays_native_us=%llu arrays_other_us=%llu elements_n=%u elements_native_us=%llu elements_other_us=%llu sampled=1in16 nested=1\n",
                    getpid(),(void*)e,p->p14_arrays_n,(unsigned long long)p->p14_arrays_native,(unsigned long long)p->p14_arrays_other,
                    p->p14_elements_n,(unsigned long long)p->p14_elements_native,(unsigned long long)p->p14_elements_other);
                say("p12714-hash-admission: pid=%d ctx=%p upload_not_ready=%u hash_disabled=%u retired=%u ineligible=%u dirty_or_seed=%u eligible=%u\n",
                    getpid(),(void*)e,p->p14_hash_reason[0],p->p14_hash_reason[1],p->p14_hash_reason[2],p->p14_hash_reason[3],p->p14_hash_reason[4],p->p14_hash_reason[5]);
                for(unsigned k=0;k<P9_SHARE_REASONS;k++)if(p->share_n[k])
                    say("p1279-import: ctx=%p reason=%u count=%u bytes=%llu wall_us=%llu\n",(void*)e,k,p->share_n[k],
                        (unsigned long long)p->share_bytes[k],(unsigned long long)p->share_us[k]);
                for(unsigned k=0;k<9;k++)if(p->backend_n[k])say("p1279-backend: ctx=%p reason=%u count=%u bytes=%llu last_error=%x\n",(void*)e,k,p->backend_n[k],(unsigned long long)p->backend_bytes[k],p->backend_last_error);
                say("p1279-upload: ctx=%p n=%u bytes=%llu lock_us=%llu convert_us=%llu teximage_us=%llu flush_n=%u finish_n=%u fence_n=%u blit_n=%u\n",
                    (void*)e,p->upload_n,(unsigned long long)p->upload_bytes,(unsigned long long)p->lock_us,
                    (unsigned long long)p->convert_us,(unsigned long long)p->teximage_us,p->flush_n,p->finish_n,p->fence_n,p->blit_n);
                say("p12710-seed: ctx=%p seed_changed_refill=%u same_seed_hash_same=%u same_seed_hash_dirty=%u hash_initial=%u hash_other=%u extra_hash_bytes=0\n",(void*)e,p->seed_changed_refill,p->same_seed_hash_same,p->same_seed_hash_dirty,p->hash_initial,p->hash_other);
                say("p12711-freshness: ctx=%p mode=%u compares=%u equal=%u dirty=%u compare_span=%llu compare_us=%llu snapshots=%u snapshot_bytes=%llu snapshot_us=%llu early_skips=%u estimated_skip_bytes=%llu audit_dirty=%u budget_denied=%u live_shadow=%llu retired=%u\n",
                    (void*)e,e->p11_mode,p->p11_compare_n,p->p11_equal,p->p11_dirty,
                    (unsigned long long)p->p11_compare_bytes,(unsigned long long)p->p11_compare_us,
                    p->p11_snapshots,(unsigned long long)p->p11_snapshot_bytes,(unsigned long long)p->p11_snapshot_us,
                    p->p11_skips,(unsigned long long)p->p11_skip_bytes,p->p11_audit_dirty,p->p11_budget_denied,
                    (unsigned long long)__atomic_load_n(&p11_shadow_used,__ATOMIC_RELAXED),
                    __atomic_load_n(&p11_sampling_retired,__ATOMIC_RELAXED));
                say("p12712-adaptive: ctx=%p mode=%u epoch=%u switches=%u checks=%u extra_skips=%u logical_skip_bytes=%llu audit_dirty=%u upload_denied=%u retired=%u\n",(void*)e,e->p11_mode,e->p12_epoch,p->p12_switches,p->p12_checks,p->p11_skips,(unsigned long long)p->p11_skip_bytes,p->p11_audit_dirty,p->p12_upload_denied,__atomic_load_n(&p11_sampling_retired,__ATOMIC_RELAXED));
                for(unsigned k=0;k<4;k++)say("p12710-seed-cost: ctx=%p group=%u bytes=%llu us=%llu\n",(void*)e,k,(unsigned long long)p->seed_hash_bytes[k],(unsigned long long)p->seed_hash_us[k]);
                for(unsigned k=0;k<8;k++)if(p->import_stage_n[k])say("p12710-import-stage: ctx=%p stage=%u count=%u\n",(void*)e,k,p->import_stage_n[k]);
                /* Report up to four largest surviving copied textures per window; no per-bind logs or allocations. */
                for(unsigned rank=0;rank<4;rank++){
                    struct image *top=NULL;
                    for(unsigned j=0;j<e->image_count;j++)if(e->images[j].p12710_hash_bytes && (!top || e->images[j].p12710_hash_bytes>top->p12710_hash_bytes))top=&e->images[j];
                    if(!top)break;
                    say("p12710-surface: ctx=%p id=%u tex=%u w=%d h=%d stride=%zu alloc=%zu format=%x planes=%zu reason=%u gl=%x mesa_stage=%u errno=%u wrapped=%u target=%u seed=%u hash_bytes=%llu hash_us=%llu hash_n=%u\n",(void*)e,IOSurfaceGetID(top->surface),top->texture,top->width,top->height,IOSurfaceGetBytesPerRow(top->surface),top->bytes,(unsigned)IOSurfaceGetPixelFormat(top->surface),IOSurfaceGetPlaneCount(top->surface),top->p12710_import_reason,top->p12710_import_status&0x1ffffu,(top->p12710_import_status>>17)&7u,(top->p12710_import_status>>20)&255u,top->wrapped,top->target,top->seed,(unsigned long long)top->p12710_hash_bytes,(unsigned long long)top->p12710_hash_us,top->p12710_hash_n);
                    top->p12710_hash_bytes=0;
                }
                for(unsigned j=0;j<e->image_count;j++){e->images[j].p12710_hash_bytes=0;e->images[j].p12710_hash_us=0;e->images[j].p12710_hash_n=0;}
                {
                    struct s9_p1607_gl_diag *g7=&e->p1607;
                    say("p1607-gl-cls: ctx=%p frames=%u vid=%u(s1=%u,s2=%u,smax=%u,dup=%u,same=%u,sseed=%u,ui=%u,att=%u,bnd=%u) ui_only=%u(att=%u,bnd=%u,kb=%llu) z_rep=%u z_chg=%u(first=%u,dc=%u) draws=%u..%u(d18=%u,d19=%u,doth=%u) zmask=0x%x\n",
                        (void*)e,g7->frames,g7->vid_frames,g7->vid_1sid_frames,g7->vid_2plus_sid_frames,
                        g7->vid_sid_max,g7->vid_dup_upload_frames,g7->vid_same_prev_sid_frames,
                        g7->vid_same_prev_seed_frames,g7->vid_plus_ui_frames,
                        g7->vid_att_uploads,g7->vid_bnd_uploads,g7->ui_only_frames,g7->ui_att_uploads,
                        g7->ui_bnd_uploads,(unsigned long long)(g7->ui_bytes>>10),
                        g7->zero_repeat_frames,g7->zero_change_frames,g7->zero_first_frames,
                        g7->zero_drawcnt_chg_frames,g7->draws_min,g7->draws_max,g7->draws_eq18,
                        g7->draws_eq19,g7->draws_other,g7->zero_diff_or_mask);
                    if(g7->zchg_sample.valid || g7->d19_sample.valid || g7->ui_last_sid){
                        say("p1607-gl-draw: ctx=%p zchg_idx=%u(v=%u,p=%u,t=%u,sid=%u,fmt=%08x,%ux%u,tri=%u) d19=(v=%u,p=%u,t=%u,sid=%u,fmt=%08x,%ux%u,tri=%u) ui_last=(sid=%u,fmt=%08x,%ux%u)\n",
                            (void*)e,g7->zchg_sample_idx,(unsigned)g7->zchg_sample.valid,
                            g7->zchg_sample.prog,g7->zchg_sample.tex0,g7->zchg_sample.sid0,
                            g7->zchg_sample.pixfmt0,(unsigned)g7->zchg_sample.w0,(unsigned)g7->zchg_sample.h0,
                            (unsigned)g7->zchg_sample.tris,(unsigned)g7->d19_sample.valid,
                            g7->d19_sample.prog,g7->d19_sample.tex0,g7->d19_sample.sid0,
                            g7->d19_sample.pixfmt0,(unsigned)g7->d19_sample.w0,(unsigned)g7->d19_sample.h0,
                            (unsigned)g7->d19_sample.tris,g7->ui_last_sid,g7->ui_last_fmt,
                            (unsigned)g7->ui_last_w,(unsigned)g7->ui_last_h);
                    }
                    s9_p1607_reset_window(g7);
                }
                p1524_gl_flush(e,"periodic");
                s9_p1279_reset(p,after);
            }
            e->p1279_sample=false;
        }
		s9_p122_frame_add(&e->p122_window,wall,e->draws,e->uploads,e->calls,
		    cpu_valid,cpu_valid?cpu_now-e->p122_cpu_began_us:0);
		if(e->p122_window.frames==60){
			p122_completed_window=true;
			struct s9_p122_frame_window *w=&e->p122_window;
			say("p122-gl-window: mode=%u frames=%u wall_mean_us=%llu wall_max_us=%llu "
			    "p50bin=%u p95bin=%u p99bin=%u cpu_samples=%u cpu_sample_us=%llu "
			    "wall_sample_us=%llu draws=%llu uploads=%llu calls=%llu "
			    "wall_not_GPU_time=1 thread_cpu_best_effort=1\n",
			    e->p122_mode_seen?e->p122_mode_seen-1:0,w->frames,
			    (unsigned long long)(w->wall_us/w->frames),
			    (unsigned long long)w->max_us,
			    s9_p122_frame_percentile_bin(w,50),
			    s9_p122_frame_percentile_bin(w,95),
			    s9_p122_frame_percentile_bin(w,99),w->cpu_samples,
			    (unsigned long long)w->sampled_cpu_us,
			    (unsigned long long)w->sampled_wall_us,
			    (unsigned long long)w->draws,(unsigned long long)w->uploads,
			    (unsigned long long)w->calls);
			say("p123-gl-window: first_ticks=%llu last_ticks=%llu frames=60 mode=%u "
			    "shadow_bind_attempts=%u cache_same=%u cache_invalid=%u raw_binds=%u "
			    "native_skipped=%u source=window_not_frame_id\n",
			    (unsigned long long)e->p123_first_ticks,(unsigned long long)mach_absolute_time(),
			    e->p122_mode_seen?e->p122_mode_seen-1:0,e->g2.attempts,
			    e->g2.cache_same,e->g2.cache_invalid,e->g2.raw_binds,e->g2.skipped);
			s9_p122_frame_reset(w);
		}
	}
	e->all_calls += e->calls;
	e->all_draws += e->draws;
	e->all_triangles += e->triangles;
	e->wait_us += waited - before;
	e->readback_us += after - waited;
	e->attach_us += e->attaching;
	e->flush_us += e->flushing;
	e->frame_us += after - e->began;
	if (glstage_on) {
		/* Monotonic mach time. Draw includes IOSurface import; pre_sync includes
		 * handing mirrored surfaces to the host; sync includes pace/finish/fence;
		 * copy includes the post-sync surface updates. No extra GL calls. */
		struct s9_gl_stage_stats *s = &e->glstage;
		s9_gl_stage_add(s, before - e->began, sync_began - before,
		    waited - sync_began, after - waited, e->flushing,
		    after - e->began, presented);
		if (s->n == 60) {
			say("hakios-gl-stage: up=%llu.%03llus frames=%u..%u n=%u "
			    "draw=%lluus present=%lluus sync=%lluus copy=%lluus flush=%lluus total=%lluus "
			    "p95bin=%u slow16=%u slow33=%u max=%lluus shown=%u\n",
			    after / 1000000, (after / 1000) % 1000, e->frames - s->n + 1, e->frames, s->n,
			    s->draw_us / s->n, s->present_us / s->n, s->sync_us / s->n,
			    s->copy_us / s->n, s->flush_us / s->n, s->total_us / s->n,
			    s9_gl_stage_p95_bucket(s), s->slow16, s->slow33, s->max_us, s->presented);
			s9_gl_stage_reset(s);
		}
	}
	if ((glcost_on || p1279_gl_on || __atomic_load_n(&p67_mode_cached,__ATOMIC_RELAXED)) &&
	    (p122_enabled ? p122_completed_window : e->frames % 60 == 0)) {
		uint64_t us[S9_GL_GROUPS];uint32_t count[S9_GL_GROUPS];unsigned top[3];
		s9_gl_cost_summary(&e->glcost, us, count, top);
		uint64_t sum=0;uint32_t calls=0;
		for(unsigned g=0;g<S9_GL_GROUPS;++g){sum+=us[g];calls+=count[g];}
		say("hakios-gl-cost: up=%llu.%03llus frames=%u..%u calls=%u measured=%lluus "
		    "draw=%llu/%u texture=%llu/%u uniform=%llu/%u shader=%llu/%u "
		    "state=%llu/%u vertex=%llu/%u target=%llu/%u other=%llu/%u\n",
		    after/1000000,(after/1000)%1000,e->frames-59,e->frames,calls,(unsigned long long)sum,
		    (unsigned long long)us[S9_GL_DRAW],count[S9_GL_DRAW],
		    (unsigned long long)us[S9_GL_TEXTURE],count[S9_GL_TEXTURE],
		    (unsigned long long)us[S9_GL_UNIFORM],count[S9_GL_UNIFORM],
		    (unsigned long long)us[S9_GL_SHADER],count[S9_GL_SHADER],
		    (unsigned long long)us[S9_GL_STATE],count[S9_GL_STATE],
		    (unsigned long long)us[S9_GL_VERTEX],count[S9_GL_VERTEX],
		    (unsigned long long)us[S9_GL_TARGET],count[S9_GL_TARGET],
		    (unsigned long long)us[S9_GL_OTHER],count[S9_GL_OTHER]);
        if(__atomic_load_n(&p67_mode_cached,__ATOMIC_RELAXED)) {
            say("p67-cost: up=%llu.%03llus phase=%u n=60 calls=%u total_wall_us=%llu draw_us=%llu texture_us=%llu target_us=%llu shader_us=%llu state_us=%llu other_us=%llu top_slot=%#x top_us=%llu source=EAGL_CPU_wall_slot_inclusive_not_GPU_time\n",
                after/1000000,(after/1000)%1000,
                __atomic_load_n(&p6_phase_cached,__ATOMIC_RELAXED),
                calls,(unsigned long long)sum,
                (unsigned long long)us[S9_GL_DRAW],
                (unsigned long long)us[S9_GL_TEXTURE],
                (unsigned long long)us[S9_GL_TARGET],
                (unsigned long long)us[S9_GL_SHADER],
                (unsigned long long)us[S9_GL_STATE],
                (unsigned long long)us[S9_GL_OTHER],
                top[0]==UINT_MAX?0u:top[0]*8,
                (unsigned long long)(top[0]==UINT_MAX?0:e->glcost.us[top[0]]));
        }
		for(unsigned k=0;k<3;++k) if(top[k]!=UINT_MAX)
			say("hakios-gl-cost-top: up=%llu.%03llus rank=%u slot=%#x name=%s calls=%u us=%llu\n",
			    after/1000000,(after/1000)%1000,k+1,top[k]*8,eagl_slot_name(top[k]*8),
			    e->glcost.count[top[k]],(unsigned long long)e->glcost.us[top[k]]);
		s9_gl_cost_reset(&e->glcost);
	}
	if ((g2_bind_on || e->p127542_g2) && e->frames % 60 == 0) {
		say("hakios-gl-g2: up=%llu.%03llus frames=%u..%u attempted=%u skipped=%u driver=%u invalidated=%u fault=%u verify=%d\n",
		    after/1000000,(after/1000)%1000,e->frames-59,e->frames,e->g2.attempts,
		    e->g2.skipped,e->g2.executed,e->g2.invalidations,e->g2_fault?1:0,g2_verify_on || e->p127542_g2);
	}
	if (g21_diag_on && e->frames % 60 == 0) {
		say("hakios-gl-g21: up=%llu.%03llus frames=%u..%u attempted=%u client_same=%u client_diff=%u cache_same=%u cache_diff=%u cache_invalid=%u raw=%u forwarded=%u deletes=%u other=%u native_mismatch=%u\n",
		    after/1000000,(after/1000)%1000,e->frames-59,e->frames,e->g2.attempts,
		    e->g2.client_same,e->g2.client_different,e->g2.cache_same,e->g2.cache_different,
		    e->g2.cache_invalid,e->g2.raw_binds,e->g2.forwarded_binds,e->g2.raw_deletes,
		    e->g2.other_target_or_unit,e->g2.native_unit_mismatch);
	}
	if (g2_track_on && (p122_enabled ? p122_completed_window : e->frames % 60 == 0)) s9_g2_reset_counters(&e->g2);
	if ((p0hash_on && e->frames % 60 == 0) || (p122_enabled && (e->p122_mode_seen==3 || p1279_gl_on) && p122_completed_window)) {
		say("hakios-gl-p0: up=%llu.%03llus frames=%u..%u fast=%u scalar=%u verified=%u mismatch=%u fallback=%d\n",
		    after/1000000,(after/1000)%1000,e->frames-59,e->frames,
		    e->p0_hashes,e->p0_scalar,e->p0_verified,e->p0_mismatch,
		    __atomic_load_n(&p0hash_disabled,__ATOMIC_RELAXED));
		if(e->p1231_hash_mode)say("p1231-hash: window mode=%u fallback=%d context=%p frames_end=%u\n",e->p1231_hash_mode,__atomic_load_n(&p0hash_disabled,__ATOMIC_RELAXED),(void*)e,e->frames);
        say("p124-hash: mode=%u migrations=%u verify_budget_skipped=%u fallback=%d images=%u bytes=%llu\n",
            e->p1231_hash_mode,e->p124_migrations,e->p124_verify_skipped,
            __atomic_load_n(&p0hash_disabled,__ATOMIC_RELAXED),e->image_count,(unsigned long long)e->image_bytes);
        e->p124_migrations=e->p124_verify_skipped=0;
        say("p124-texture: create=%u remove=%u sampled_create=%u sampled_remove=%u create_wall_us=%llu remove_wall_us=%llu images=%u bytes=%llu inclusive_not_GPU_time=1\n",
            e->p124_create_n,e->p124_remove_n,e->p124_create_samples,e->p124_remove_samples,
            (unsigned long long)e->p124_create_us,(unsigned long long)e->p124_remove_us,e->image_count,(unsigned long long)e->image_bytes);
        e->p124_create_n=e->p124_remove_n=e->p124_create_samples=e->p124_remove_samples=0;
        e->p124_create_us=e->p124_remove_us=0;
		e->p0_hashes=e->p0_scalar=e->p0_verified=e->p0_mismatch=0;
	}
	if (glpath_on || e->p122_mode_seen==3 || __atomic_load_n(&p67_mode_cached,__ATOMIC_RELAXED)) e->diag.flush_raw_us += e->flushing; /* already-timed real glFlush, no extra GPU calls */
	if ((e->p122_mode_seen==3 && p122_completed_window) ||
	    ((glpath_on || glhash_on || __atomic_load_n(&p67_mode_cached,__ATOMIC_RELAXED)) && e->frames % 60 == 0)) {
		const struct s9_gl_diag *d=&e->diag;
		say("hakios-gl-path: up=%llu.%03llus frames=%u..%u bind_samples=%u bind_images=%u bind_checks=%u bind_dirty=%u native=%lluus lookup=%lluus check=%lluus upload=%lluus draw_samples=%u draw_native_calls=%u draw_native=%lluus draw_other=%lluus flush_raw=%lluus hash_samples=%u hash_bytes=%llu hash_us=%lluus hash_same=%u hash_changed=%u hash_skipped=%u\n",
		    after/1000000,(after/1000)%1000,e->frames-59,e->frames,
		    d->bind_samples,d->bind_with_image,d->bind_checks,d->bind_dirty,
		    (unsigned long long)d->bind_native_us,(unsigned long long)d->bind_lookup_us,
		    (unsigned long long)d->bind_check_us,(unsigned long long)d->bind_upload_us,
		    d->draw_samples,d->draw_native_calls,(unsigned long long)d->draw_native_us,
		    (unsigned long long)d->draw_other_us,(unsigned long long)d->flush_raw_us,
		    d->hash_samples,(unsigned long long)d->hash_bytes,(unsigned long long)d->hash_us,
		    d->hash_same,d->hash_changed,d->hash_not_checked);
        if(__atomic_load_n(&p67_mode_cached,__ATOMIC_RELAXED)){
            say("p67-path: up=%llu.%03llus phase=%u bind_samples=%u bind_images=%u bind_checks=%u bind_dirty=%u bind_native_us=%llu bind_lookup_us=%llu bind_check_us=%llu bind_upload_us=%llu draw_samples=%u draw_native_us=%llu draw_other_us=%llu flush_raw_us=%llu source=sampled_1in16_no_extra_GL_calls\n",
                after/1000000,(after/1000)%1000,
                __atomic_load_n(&p6_phase_cached,__ATOMIC_RELAXED),
                d->bind_samples,d->bind_with_image,d->bind_checks,d->bind_dirty,
                (unsigned long long)d->bind_native_us,
                (unsigned long long)d->bind_lookup_us,
                (unsigned long long)d->bind_check_us,
                (unsigned long long)d->bind_upload_us,
                d->draw_samples,(unsigned long long)d->draw_native_us,
                (unsigned long long)d->draw_other_us,
                (unsigned long long)d->flush_raw_us);
        }
		s9_gl_diag_reset_window(&e->diag);
	}
	if (e->calls > e->most_calls) {
		e->most_calls = e->calls;
	}
	if (e->triangles > e->most_triangles) {
		e->most_triangles = e->triangles;
	}
	if (e->frames <= 40 || e->frames % 20 == 0) {
		say("hakios-gl: frame %u: %u GL calls, %u draws, %u triangles, %u clears; %u textures refilled from IOSurfaces "
		    "(%llu KB); %u picture%s copied out, %u drawn in place, %u shown by the host; %llu us (%llu handing on, %llu "
		    "waiting, %llu copying out), %llu before it for the IOSurfaces\n", e->frames, e->calls, e->draws, e->triangles,
		    e->clears, e->uploads, e->upload_bytes >> 10, copied, copied == 1 ? "" : "s", in_place, presented,
		    after - e->began, e->flushing, waited - before, after - waited, e->attaching);
	}
	if (e->frames == 30 || e->frames % 200 == 0) {
		summary(e);
	}
	census_report();
	image_report(e);
	/*
	 * Each check is a round trip to the host (about 1,000 a second while a video plays), so they
	 * stop after the first 600 frames of any context, errors or not: those are told above.
	 */
	if (e->frames == 600 && check_errors && !keep_checking) {
		check_errors = 0;
		say("hakios-gl: after 600 frames, %u errors; no longer asked for after every call\n", e->errors);
	}
	e->last_draws = e->draws;
	e->calls = e->draws = e->triangles = e->uploads = e->clears = 0;
	e->upload_bytes = e->attaching = e->flushing = 0;
	e->p1607_mat_valid = 0;
}

#ifndef GL_BLEND
#define GL_BLEND                        0x0be2
#endif
/* (glframes=1) a draw of lines, into the display's picture or another: CoreAnimation fills glyphs span by span */
static void
count_spans(struct eagl *e, GLenum mode, GLsizei count)
{
	struct image *image;

	if (!frame_lines || mode != GL_LINES) {
		return;
	}
	if (e->framebuffer == 0 || e->colour == 0 || (image = image_of(e, e->colour)) == NULL || !image->target ||
	    image->width < 1000 || image->height < 2000) {
		e->line.other_spans++;
		e->line.other_ends += (unsigned)count;
		return;
	}
	if (glIsEnabled(GL_BLEND)) {
		e->line.blended_spans++;
		e->line.blended_ends += (unsigned)count;
	} else {
		e->line.solid_spans++;
		e->line.solid_ends += (unsigned)count;
	}
}

/* Something is about to be drawn into the framebuffer that is bound. */
static void
drawing(struct eagl *e)
{
	struct image *image;

	frame_begin(e);
	if (e->framebuffer != 0 && e->colour != 0 && (image = image_of(e, e->colour)) != NULL && image->target) {
		/* Reuse the target lookup already required by drawing(), avoiding
		 * a second image_of() call per draw in the hot path. */
		if (__atomic_load_n(&p5_mode_cached,__ATOMIC_RELAXED) ||
            __atomic_load_n(&p6_ca_cached,__ATOMIC_RELAXED)) {
			if (image->width >= 1000 && image->height >= 2000)
				e->p5_large_target_draws++;
			else
				e->p5_other_draws++;
		}
		image->drawn = image->painted = true;
		if (frame_lines && image->width >= 1000 && image->height >= 2000) {
			/* the display's picture (a surface of its size): where this frame first draws into it */
			e->line.into_display++;
			if (!e->line.taken) {
				e->line.taken = true;
				e->line.boxed = glIsEnabled(GL_SCISSOR_TEST);
				glGetIntegerv(GL_SCISSOR_BOX, e->line.box);
				e->line.surface = IOSurfaceGetID(image->surface);
			}
		}
	} else if (__atomic_load_n(&p5_mode_cached,__ATOMIC_RELAXED) ||
            __atomic_load_n(&p6_ca_cached,__ATOMIC_RELAXED)) {
		e->p5_other_draws++;
	}
}

/* ---- the entries written by hand ---------------------------------------------------------------- */

static void
my_glBindTexture(void *context, GLenum target, GLuint texture)
{
	struct eagl *e = context;
	struct image *image;

	EAGL_ENTER(e, 0x30);
	bool path_sample = (glpath_on || e->p122_mode_seen==3 || __atomic_load_n(&p67_mode_cached,__ATOMIC_RELAXED)) &&
	    (e->p122_mode_seen==3?s9_gl_diag_sample16_rotating(&e->diag.bind_serial):s9_gl_diag_sample16(&e->diag.bind_serial));
	if (path_sample) e->diag.bind_samples++;
	if (eagl_tracing) {
		eagl_trace("glBindTexture(%#x, %u)\n", target, texture);
	}
	if (p1279_gl_on){
        uint64_t epoch=__atomic_load_n(&p1279_delete_epoch,__ATOMIC_ACQUIRE);
        if(epoch!=e->p1279_delete_seen){s9_g2_invalidate(&e->g2);e->p1279_delete_seen=epoch;}
    }
    if (g2_track_on) {
		if (target == GL_TEXTURE_2D && e->unit < S9_G2_UNITS) {
			e->g2.attempts++;
            if(p1279_gl_on && e->p1279_native_unit!=e->unit)e->g2.native_unit_mismatch++;
			if (e->bound[e->unit] == texture) e->g2.client_same++;
			else e->g2.client_different++;
			if (!e->g2.valid[e->unit]) e->g2.cache_invalid++;
			else if (e->g2.name[e->unit] == texture) e->g2.cache_same++;
			else e->g2.cache_different++;
		} else e->g2.other_target_or_unit++;
	}
	bool skip = (g2_bind_on || e->p127542_g2) && !e->g2_fault &&
	    s9_g2_redundant(&e->g2,e->unit,target,texture,GL_TEXTURE_2D) &&
        (!p1279_gl_on || e->p1279_native_unit==e->unit);
	if (skip && (g2_verify_on || e->p127542_g2) && ((++e->g2.verify_serial % 128u) == 0 || (e->p127542_g2 && e->g2.verify_serial==1) ||
        (p1279_gl_on && !e->g2.verified[e->unit]))) {
		GLint actual = -1;
		glGetIntegerv(GL_TEXTURE_BINDING_2D,&actual);
		GLint active=0;
        if(p1279_gl_on)glGetIntegerv(GL_ACTIVE_TEXTURE,&active);
        if (actual < 0 || (GLuint)actual != texture || (p1279_gl_on && active!=(GLint)(GL_TEXTURE0+e->unit))) {
			e->g2_fault = true;
			s9_g2_invalidate(&e->g2);
			say("hakios-gl-g2: BINDING MISMATCH unit=%u expected=%u actual=%d; disabled optimization for context\n",
			    e->unit,texture,actual);
			skip = false;
		}else if(p1279_gl_on)e->g2.verified[e->unit]=1;
	}
	if (skip) e->g2.skipped++;
	else {
		uint64_t native_began = path_sample ? now_us() : 0;
		if (g2_track_on) g2_forwarding++;
		glBindTexture(target, texture);  /* native call unchanged, all IOSurface checks still run */
		if (g2_track_on) g2_forwarding--;
		if (path_sample) e->diag.bind_native_us += now_us() - native_began;
		if (g2_track_on) {
			e->g2.executed++;
			if (!e->g2_fault && (!p1279_gl_on || e->p1279_native_unit==e->unit))s9_g2_record(&e->g2,e->unit,target,texture,GL_TEXTURE_2D);
            else if(p1279_gl_on)s9_g2_invalidate(&e->g2);
		}
	}
	if (target == GL_TEXTURE_2D && e->unit < 8) {
		e->bound[e->unit] = texture;
	}
	if (texture != 0 && e->image_count != 0) {
		uint64_t looked_at = path_sample ? now_us() : 0;
		image = image_of(e, texture);
		if (path_sample) e->diag.bind_lookup_us += now_us() - looked_at;
		if (image != NULL) {
			if (path_sample) e->diag.bind_with_image++;
			image->used = e->frames + 1;
			uint64_t checked_at = path_sample ? now_us() : 0;
			/* Identical short-circuit logic to the pre-diagnostic renderer. */
            bool dirty=false;
            if(!image->shared){
                if(!image->target){
                    if(IOSurfaceGetSeed(image->surface)!=image->seed){
                        dirty=true;
                        if(p1279_gl_on){e->p1279.seed_changed_refill++;image->p12710_baseline_stale=true;s9_p11_reset(&image->p11_history);image->unchanged=0;}
                    }else dirty=surface_changed(e,image);
                }else if(image->wrapped && !image->painted)dirty=surface_changed(e,image);
            }
			if (path_sample) { e->diag.bind_check_us += now_us() - checked_at; e->diag.bind_checks++; }
			if (dirty) {
				uint64_t filled_at = path_sample ? now_us() : 0;
				e->p1607_upload_src = P1607_UPLOAD_SRC_BIND;
				surface_to_texture(e, image);
				e->p1607_upload_src = P1607_UPLOAD_SRC_ATTACH;
				if (path_sample) { e->diag.bind_upload_us += now_us() - filled_at; e->diag.bind_dirty++; }
				e->image_counts.refills++;
				e->image_counts.refill_bytes += IOSurfaceGetBytesPerRow(image->surface) * (size_t)image->height;
			}
		}
	}
	EAGL_LEAVE(e, 0x30);
}

static void
my_glClear(void *context, GLbitfield mask)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x58);
	drawing(e);
	e->clears++;
	if (eagl_tracing) {
		eagl_trace("glClear(%#x)\n", mask);
	}
	clear_now(e);
	if ((mask & GL_COLOR_BUFFER_BIT) && e->colour != 0) {
		struct group_texture *g = group_of(e, e->colour);

		if (g != NULL) {
			g->state = GROUP_FRESH;         /* (a group about to be drawn: see group_draw_begin()) */
		}
	}
	if (e->colour != 0) {
		/* what is about to be cleared may be what the next draw reads: see reads_what_it_writes() */
		e->unclear = mask;
		e->unclear_boxed = glIsEnabled(GL_SCISSOR_TEST);
		glGetIntegerv(GL_SCISSOR_BOX, e->unclear_box);
		glGetFloatv(GL_COLOR_CLEAR_VALUE, e->unclear_colour);
	} else {
		glClear(mask);
	}
	EAGL_LEAVE(e, 0x58);
}

/* While calls are written down: what a draw has left in the middle of what it drew into, and near its top. */
#define GL_VIEWPORT             0x0ba2

static void
trace_pixels(struct eagl *e)
{
	GLint view[4] = { 0, 0, 0, 0 };
	uint8_t middle[4] = { 0, 0, 0, 0 }, low[4] = { 0, 0, 0, 0 }, *all;
	unsigned lit = 0, left = ~0u, bottom = ~0u, right = 0, top = 0;

	glGetIntegerv(GL_VIEWPORT, view);
	glReadPixels(view[0] + view[2] / 2, view[1] + view[3] / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, middle);
	glReadPixels(view[0] + view[2] / 2, view[1] + view[3] / 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, low);
	/* ... and how much of the picture is anything but black, and where */
	if (trace_lit && view[2] > 0 && view[3] > 0 && (all = malloc((size_t)view[2] * (size_t)view[3] * 4)) != NULL) {
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(view[0], view[1], view[2], view[3], GL_RGBA, GL_UNSIGNED_BYTE, all);
		glPixelStorei(GL_PACK_ALIGNMENT, 4);
		for (unsigned y = 0; y < (unsigned)view[3]; y++) {
			const uint8_t *row = all + (size_t)y * (size_t)view[2] * 4;

			for (unsigned x = 0; x < (unsigned)view[2]; x++) {
				if (row[4 * x] | row[4 * x + 1] | row[4 * x + 2]) {
					lit++;
					left = x < left ? x : left;
					right = x > right ? x : right;
					bottom = y < bottom ? y : bottom;
					top = y > top ? y : top;
				}
			}
		}
		free(all);
	}
	eagl_trace("    framebuffer %u (%d x %d): middle %u %u %u %u, an eighth up %u %u %u %u (red green blue alpha); %u pixels "
	    "not black, within %d,%d to %d,%d%s\n", e->framebuffer, view[2], view[3], middle[0], middle[1], middle[2], middle[3],
	    low[0], low[1], low[2], low[3], lit, lit ? (int)left : 0, lit ? (int)bottom : 0, (int)right, (int)top,
	    glGetError() ? " (not readable)" : "");
}

#define GL_TEXTURE_INTERNAL_FORMAT      0x1003
#define GL_TEXTURE_WRAP_S               0x2802
#define GL_TEXTURE_WRAP_T               0x2803
#define GL_TEXTURE_MAG_FILTER           0x2800
#define GL_UNSIGNED_SHORT               0x1403
#define GL_FLOAT                        0x1406
#define GL_HALF_FLOAT                   0x140b

static float half_float(uint16_t half);

#define GL_ACTIVE_UNIFORMS              0x8b86
#define GL_ACTIVE_UNIFORM_MAX_LENGTH    0x8b87
#define GL_FLOAT_VEC2                   0x8b50
#define GL_FLOAT_VEC3                   0x8b51
#define GL_FLOAT_VEC4                   0x8b52
#define GL_FLOAT_MAT2                   0x8b5a
#define GL_FLOAT_MAT3                   0x8b5b
#define GL_FLOAT_MAT4                   0x8b5c

/* How many numbers a uniform of this type is made of (0: not one of floats). */
static unsigned
uniform_floats(GLenum type)
{
	switch (type) {
	case GL_FLOAT:          return 1;
	case GL_FLOAT_VEC2:     return 2;
	case GL_FLOAT_VEC3:     return 3;
	case GL_FLOAT_VEC4:     return 4;
	case GL_FLOAT_MAT2:     return 4;
	case GL_FLOAT_MAT3:     return 9;
	case GL_FLOAT_MAT4:     return 16;
	default:                return 0;
	}
}

/*
 * gltrace_uniforms=1: what the program of a traced draw was given, by the names its shaders use
 * (coord_arg, texmat0, ...). CoreAnimation sets them by number, and a number says nothing; this
 * asks the program itself what it has and what is in it.
 */
static void
trace_uniforms(struct eagl *e)
{
	GLint count = 0, longest = 0;

	glGetProgramiv(e->program, GL_ACTIVE_UNIFORMS, &count);
	glGetProgramiv(e->program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &longest);
	for (GLint i = 0; i < count; i++) {
		char name[128] = "", line[400] = "";
		GLint size = 0, place;
		GLenum type = 0;
		unsigned floats;
		size_t used = 0;

		if (longest >= (GLint)sizeof(name)) {
			break;
		}
		glGetActiveUniform(e->program, (GLuint)i, (GLsizei)sizeof(name), NULL, &size, &type, name);
		place = glGetUniformLocation(e->program, name);
		if (place < 0) {
			continue;
		}
		if ((floats = uniform_floats(type)) == 0) {
			GLint whole[16] = { 0 };       /* (room for the biggest: see group_uniform()) */

			glGetUniformiv(e->program, place, whole);
			eagl_trace("      %s (%d) = %d\n", name, place, whole[0]);
			continue;
		}
		for (GLint k = 0; k < size && k < 8 && used < sizeof(line) - 80; k++) {
			GLfloat values[16] = { 0 };

			glGetUniformfv(e->program, place + k, values);
			if (size > 1) {
				used += (size_t)snprintf(line + used, sizeof(line) - used, " [%d]", k);
			}
			for (unsigned c = 0; c < floats; c++) {
				used += (size_t)snprintf(line + used, sizeof(line) - used, " %.6g", (double)values[c]);
			}
		}
		eagl_trace("      %s (%d) =%s\n", name, place, line);
	}
}

/*
 * gltrace_shaders=1: the text of the shaders the program of a traced draw is made of, the first
 * time that program draws. A program's number says nothing by itself, and CoreAnimation's own
 * shaders are what tells what a draw means; the text is the one my_glShaderSource() kept.
 */
static void
trace_program(struct eagl *e)
{
	static GLuint told[64];
	static unsigned telling;
	GLuint shaders[8] = { 0 };
	GLsizei count = 0;

	for (unsigned i = 0; i < telling; i++) {
		if (told[i] == e->program) {
			return;
		}
	}
	if (telling < sizeof(told) / sizeof(told[0])) {
		told[telling++] = e->program;
	}
	glGetAttachedShaders(e->program, (GLsizei)(sizeof(shaders) / sizeof(shaders[0])), &count, shaders);
	for (GLsizei i = 0; i < count; i++) {
		const char *text = e->sources[shaders[i] % 256];
		size_t length = text != NULL ? strlen(text) : 0;

		eagl_trace("    program %u, shader %u, %zu characters:\n", e->program, shaders[i], length);
		for (size_t at = 0; at < length; at += 900) {
			write(2, text + at, length - at < 900 ? length - at : 900);
		}
		if (length > 0 && text[length - 1] != '\n') {
			write(2, "\n", 1);
		}
	}
}

/*
 * What a draw that is being written down is made of: the texture on the first unit, and the
 * first corners as CoreAnimation has them in its arrays (place, colour, place in the texture).
 */
static void
trace_draw(struct eagl *e, GLenum type, const void *indices, GLint first, GLsizei count)
{
	char textures[160] = "";
	size_t used = 0;

	if (trace_shaders) {
		trace_program(e);
	}
	if (trace_uniforms_on) {
		trace_uniforms(e);
	}

	for (unsigned unit = 0; unit < 4; unit++) {
		GLint width = 0, height = 0, format = 0, wrap_s = 0, wrap_t = 0, filter = 0;

		if (e->bound[unit] == 0) {
			continue;
		}
		glActiveTexture(GL_TEXTURE0 + unit);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
		/* ... and how it is read past its edges and between its pixels, which is where a picture
		   taken from the edge of another goes wrong */
		glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &wrap_s);
		glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &wrap_t);
		glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &filter);
		used += (size_t)snprintf(textures + used, sizeof(textures) - used, " [%u] %u (%d x %d, %#x, wrap %#x/%#x, mag %#x)",
		    unit, e->bound[unit], width, height, (unsigned)format, (unsigned)wrap_s, (unsigned)wrap_t, (unsigned)filter);
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	eagl_trace("    program %u, framebuffer %u (into texture %u), textures%s\n", e->program, e->framebuffer, e->colour, textures);
	for (GLsizei i = 0; i < count && i < trace_corners; i++) {
		unsigned vertex = indices == NULL ? (unsigned)(first + i) : type == GL_UNSIGNED_SHORT ?
		    ((const uint16_t *)indices)[i] : type == GL_UNSIGNED_BYTE ? ((const uint8_t *)indices)[i] :
		    ((const uint32_t *)indices)[i];
		char line[200] = "";
		size_t used = 0;

		for (unsigned a = 0; a < 3 && used < sizeof(line) - 60; a++) {
			const uint8_t *at = e->arrays[a].pointer;
			GLint size = e->arrays[a].size > 4 ? 4 : e->arrays[a].size;

			if (at == NULL || size <= 0) {
				continue;
			}
			at += (size_t)vertex * (size_t)(e->arrays[a].stride ? e->arrays[a].stride :
			    size * (e->arrays[a].type == GL_FLOAT ? 4 : e->arrays[a].type == GL_HALF_FLOAT ? 2 : 1));
			used += (size_t)snprintf(line + used, sizeof(line) - used, " [%u]", a);
			for (GLint c = 0; c < size; c++) {
				if (e->arrays[a].type == GL_FLOAT) {
					float value;

					memcpy(&value, at + 4 * c, 4);
					used += (size_t)snprintf(line + used, sizeof(line) - used, " %.5g", (double)value);
				} else if (e->arrays[a].type == GL_HALF_FLOAT) {
					/* (a layer's colour comes this way: four half floats, not four bytes) */
					uint16_t half;

					memcpy(&half, at + 2 * c, 2);
					used += (size_t)snprintf(line + used, sizeof(line) - used, " %.4g",
					    (double)half_float(half));
				} else {
					used += (size_t)snprintf(line + used, sizeof(line) - used, " %u", at[c]);
				}
			}
		}
		eagl_trace("    corner %u:%s\n", vertex, line);
	}
}

#define GL_BLEND                        0x0be2
#define GL_BLEND_DST_RGB                0x80c8
#define GL_BLEND_SRC_RGB                0x80c9

static float
half_float(uint16_t half)
{
	int exponent = half >> 10 & 31;
	float value = exponent == 0 ? (float)(half & 1023) / 1024 / 16384 :
	    (1 + (float)(half & 1023) / 1024) * (exponent >= 15 ? (float)(1u << (exponent - 15)) : 1 / (float)(1u << (15 - exponent)));

	return half & 0x8000 ? -value : value;
}

/* gltrace_place: a line about a draw, if any of its first corners is inside the rectangle (or the rectangle inside them). */
static void
trace_placed_draw(struct eagl *e, GLenum mode, GLenum type, const void *indices, GLint first, GLsizei count)
{
	float low[2] = { 1e9f, 1e9f }, high[2] = { -1e9f, -1e9f }, colour[4] = { 0, 0, 0, 0 }, where[2] = { 0, 0 };
	GLint blend[2] = { 0, 0 }, scissor[4] = { 0, 0, 0, 0 };
	char textures[160] = "";
	size_t used = 0;

	if (trace_shaders) {
		trace_program(e);               /* (gltrace_shaders=1: the text of each program as it first draws here) */
	}
	if (trace_uniforms_on) {
		trace_uniforms(e);              /* (gltrace_uniforms=1: and what it was given) */
	}

	if (e->arrays[0].pointer == NULL || e->arrays[0].type != GL_FLOAT) {
		return;
	}
	for (GLsizei i = 0; i < count && i < 96; i++) {
		unsigned vertex = indices == NULL ? (unsigned)(first + i) : type == GL_UNSIGNED_SHORT ?
		    ((const uint16_t *)indices)[i] : type == GL_UNSIGNED_BYTE ? ((const uint8_t *)indices)[i] :
		    ((const uint32_t *)indices)[i];
		const uint8_t *at = (const uint8_t *)e->arrays[0].pointer + (size_t)vertex * (size_t)e->arrays[0].stride;
		float place[2];

		memcpy(place, at, sizeof(place));
		for (unsigned axis = 0; axis < 2; axis++) {
			low[axis] = place[axis] < low[axis] ? place[axis] : low[axis];
			high[axis] = place[axis] > high[axis] ? place[axis] : high[axis];
		}
		if (i == 0) {
			if (e->arrays[1].pointer != NULL && e->arrays[1].type == GL_HALF_FLOAT) {
				uint16_t halves[4];

				memcpy(halves, (const uint8_t *)e->arrays[1].pointer + (size_t)vertex * (size_t)e->arrays[1].stride, 8);
				for (unsigned part = 0; part < 4; part++) {
					colour[part] = half_float(halves[part]);
				}
			}
			if (e->arrays[2].pointer != NULL && e->arrays[2].type == GL_FLOAT) {
				memcpy(where, (const uint8_t *)e->arrays[2].pointer + (size_t)vertex * (size_t)e->arrays[2].stride, 8);
			}
		}
	}
	if (low[0] > trace_place[2] || high[0] < trace_place[0] || low[1] > trace_place[3] || high[1] < trace_place[1]) {
		return;
	}
	trace_listed = 1;
	trace_middle[0] = (low[0] + high[0]) / 2;
	trace_middle[1] = (low[1] + high[1]) / 2;
	for (unsigned unit = 0; unit < 4; unit++) {
		GLint width = 0, height = 0, format = 0;
		struct image *image;

		if (e->bound[unit] == 0) {
			continue;
		}
		glActiveTexture(GL_TEXTURE0 + unit);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
		image = image_of(e, e->bound[unit]);
		used += (size_t)snprintf(textures + used, sizeof(textures) - used, " [%u] %u (%d x %d, %#x%s)", unit, e->bound[unit],
		    width, height, (unsigned)format, image == NULL ? "" : image->shared ? ", a surface's memory" :
		    image->wrapped ? ", a copy of wrapped memory" : ", a copy of a surface");
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	glGetIntegerv(GL_BLEND_SRC_RGB, &blend[0]);
	glGetIntegerv(GL_BLEND_DST_RGB, &blend[1]);
	glGetIntegerv(GL_SCISSOR_BOX, scissor);
	say("gl-at: frame %u draw %u into %u (texture %u): %s of %d from %g,%g to %g,%g; program %u; textures%s; colour %g %g %g "
	    "%g; in the texture at %g,%g; blend %s %#x %#x; scissor %s %d,%d %dx%d\n", e->frames + 1, e->draws, e->framebuffer,
	    e->colour, mode == GL_TRIANGLES ? "triangles" : mode == 1 ? "lines" : "strips", count, (double)low[0], (double)low[1],
	    (double)high[0], (double)high[1], e->program, textures, (double)colour[0], (double)colour[1], (double)colour[2],
	    (double)colour[3], (double)where[0], (double)where[1], glIsEnabled(GL_BLEND) ? "on" : "off", blend[0], blend[1],
	    glIsEnabled(GL_SCISSOR_TEST) ? "on" : "off", scissor[0], scissor[1], scissor[2], scissor[3]);
}

/* gltrace_look: the pixel a listed draw has left in the middle of itself (the matrix is CoreAnimation's, the last it gave). */
static void
trace_placed_look(struct eagl *e)
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	const GLfloat *m = e->matrix != NULL ? e->matrix : identity;
	float x = m[0] * trace_middle[0] + m[4] * trace_middle[1] + m[12];
	float y = m[1] * trace_middle[0] + m[5] * trace_middle[1] + m[13];
	float w = m[3] * trace_middle[0] + m[7] * trace_middle[1] + m[15];
	GLint view[4] = { 0, 0, 0, 0 };
	uint8_t pixel[4] = { 0, 0, 0, 0 };
	int px, py;

	trace_listed = 0;
	if (!trace_look || w == 0) {
		return;
	}
	glGetIntegerv(GL_VIEWPORT, view);
	px = view[0] + (int)((x / w + 1) / 2 * (float)view[2]);
	py = view[1] + (int)((y / w + 1) / 2 * (float)view[3]);
	glReadPixels(px, py, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
	say("gl-at:     it left %u %u %u %u (red green blue alpha) at %d,%d of the framebuffer%s\n", pixel[0], pixel[1], pixel[2],
	    pixel[3], px, py, glGetError() ? " (not readable)" : "");
}

static unsigned
triangles_of(GLenum mode, GLsizei count)
{
	return mode == GL_TRIANGLES ? (unsigned)count / 3 : (mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN) &&
	       count > 2 ? (unsigned)count - 2 : 0;
}

/*
 * CoreAnimation's OpenGL ES renderer draws the last of its ninety "functions" (0x59, "cst" in the
 * table its Metal renderer names its shaders by; no textures of its own by that table) with no
 * program at all: glUseProgram(0), and then the draw. On Darwin's library that may have meant
 * something; in OpenGL ES it draws nothing, and what goes that way is missing from the picture:
 * the lock screen's wallpaper, and the clock that is that wallpaper seen through its digits.
 * Here such a draw is made with a program of ours, the plainest there could be: CoreAnimation's
 * own vertex arrays (position 0, colour 1, texture coordinates 2, the latter in the texture's
 * pixels), the matrix it gives every program of its own (always from one place of its: that
 * place is read), and the colour times the texture on the first unit. With that the lock screen
 * has its wallpaper and its clock, and the home screen is as it was.
 * Only draws with a texture bound are treated so. CoreAnimation also makes draws with no program
 * and no texture, over the whole of a surface, several a frame: given the colour alone
 * (glplain=2) they paint the screen white, so whatever they are for, it is not that; they are
 * left to draw nothing, as before. What the function is on the Metal side was not found out.
 */
#define GL_VERTEX_SHADER                0x8b31
#define GL_VERTEX_ATTRIB_ARRAY_ENABLED  0x8622

static const char plain_vertex[] =
    "#version 300 es\n"
    "uniform highp mat4 vertex_matrix;\n"
    "in highp vec4 vertex_position;\n"
    "in lowp vec4 vertex_color;\n"
    "in highp vec2 vertex_texcoord0;\n"
    "out lowp vec4 color;\n"
    "out highp vec2 texcoord;\n"
    "void main() {\n"
    "  gl_Position = vertex_matrix * vertex_position;\n"
    "  color = vertex_color;\n"
    "  texcoord = vertex_texcoord0;\n"
    "}\n";
static const char plain_fragment[] =
    "#version 300 es\n"
    "uniform lowp sampler2D texture0;\n"
    "uniform lowp float textured;\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "out lowp vec4 result;\n"
    "void main() {\n"
    "  result = textured > 0.5 ? color * texture(texture0, texcoord / vec2(textureSize(texture0, 0))) : color;\n"
    "}\n";

/*
 * One kind of them has a second texture, on the second unit: a table, one row of pixels (seen:
 * 256 of two parts, brightness and opacity). What is drawn so is the home indicator, the bar at
 * the bottom of the screen that is light over dark pictures and dark over light ones. It is a
 * filter of CoreAnimation's own, "homeAffordanceBase", which its OpenGL ES renderer has no
 * program for: it binds what is behind the bar and the table, and draws with none; the filter's
 * three numbers (inputAddWhite, inputAmount, inputOverlayOpacity) it hands to no one. What the
 * filter does is CoreAnimation's software renderer's to say, and this is the same arithmetic:
 *   the table's entry for the brightness of what is behind, plus the white added, times the
 *   amount; that over what is behind; and the result laid over itself in "overlay" mode at the
 *   overlay's opacity.
 * The three numbers are the ones with which this gives the software renderer's bar on the
 * phone, 153 of 255 over black and 63 over white: 0.284, 1 and 0.31. (MaterialKit's defaults
 * for its "thin" bar would be 0.373, 0.31 and 0.4, and give neither.)
 */
static const char table_fragment[] =
    "#version 300 es\n"
    "uniform lowp sampler2D texture0;\n"
    "uniform lowp sampler2D table;\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "out lowp vec4 result;\n"
    "const mediump float white = .284, amount = 1., overlay = .31;\n"
    "void main() {\n"
    "  mediump vec4 behind = texture(texture0, texcoord / vec2(textureSize(texture0, 0)));\n"
    "  mediump vec4 entry = texture(table, vec2(dot(behind.rgb, vec3(.2125, .7154, .0721)), .5));\n"
    "  mediump vec4 bar = clamp(entry + vec4(vec3(white), 1.), 0., 1.) * amount;\n"
    "  mediump vec4 under = behind * (1. - bar.a) + bar;\n"
    "  mediump vec4 over = under * overlay;\n"
    "  mediump vec3 dark = 2. * under.rgb * over.rgb;\n"
    "  mediump vec3 light = over.a * under.a - 2. * (under.a - under.rgb) * (over.a - over.rgb);\n"
    "  mediump vec3 both = mix(dark, light, step(under.a * .5, under.rgb));\n"
    "  mediump float opacity = over.a + under.a * (1. - over.a);\n"
    "  result = vec4(clamp(both + over.rgb * (1. - under.a) + under.rgb * (1. - over.a), 0., opacity), opacity);\n"
    "}\n";

/*
 * Two more are told apart by the "function" itself, which CoreAnimation's context has in a known
 * place while it draws (and which our library in the window server hands over with the context:
 * hakios_gl_function_values() below, called from inject.c). Both take a colour matrix, four
 * columns and what is added, the numbers function_values[] keeps.
 *
 *   "vcm" (45), the filter vibrantColorMatrix: the layer is not drawn, it says how much of the
 *   matrix is applied to what is behind it. The lock screen has two: a gradient over the whole
 *   screen, opaque red at the top and clear at the bottom, under which the wallpaper is toned
 *   down for the clock to be read; and the clock itself, through whose digits the wallpaper
 *   comes out nearly white. Drawn as a picture, the first was a red veil over the wallpaper.
 *   What the filter does is CoreAnimation's software renderer's to say (tex_vibrant_color_matrix:
 *   the matrix over what is there, tex_color_matrix_4x4_bias, and tex_mix by the layer's alpha);
 *   the matrix arithmetic is also in the OpenGL ES renderer's own shaders, colorMatrix4x4Bias.
 *   What is there is read with EXT_shader_framebuffer_fetch.
 *
 *   "c4p" (20), the filter colorMatrix told that its input is premultiplied
 *   (inputPremultipliedValues): the matrix over the layer's pixels as they are. The clock's
 *   digits pass through one that keeps nothing but red as alpha ("colorToAlphaMask") before they
 *   are that mask; drawn as they were, they stayed white.
 */
#define FUNCTION_MATRIX_PREMULTIPLIED   20
#define FUNCTION_DOWNSAMPLE_8           28
#define FUNCTION_VARIABLE_DOWNSAMPLE    38
#define FUNCTION_VARIABLE_BLUR          39
#define FUNCTION_SHADOW_BLUR            40
#define FUNCTION_VIBRANT_MATRIX         45

static const char vibrant_fragment[] =
    "#version 300 es\n"
    "#extension GL_EXT_shader_framebuffer_fetch : require\n"
    "uniform lowp sampler2D texture0;\n"
    "uniform mediump vec4 colours[5];\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "layout(location = 0) inout highp vec4 result;\n"
    "void main() {\n"
    "  mediump vec4 layer = color * texture(texture0, texcoord / vec2(textureSize(texture0, 0)));\n"
    "  mediump vec4 behind = result, s = behind;\n"
    "  s.rgb = s.rgb / max(s.a, .005);\n"
    "  s = s.r * colours[0] + s.g * colours[1] + s.b * colours[2] + s.a * colours[3] + colours[4];\n"
    "  s.a = clamp(s.a, 0., 1.);\n"
    "  s.rgb = clamp(s.rgb * s.a, 0., 1.);\n"
    "  result = mix(behind, s, layer.a);\n"
    "}\n";
static const char masking_fragment[] =
    "#version 300 es\n"
    "uniform lowp sampler2D texture0;\n"
    "uniform mediump vec4 colours[5];\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "out lowp vec4 result;\n"
    "void main() {\n"
    "  mediump vec4 s = color * texture(texture0, texcoord / vec2(textureSize(texture0, 0)));\n"
    "  result = clamp(s.r * colours[0] + s.g * colours[1] + s.b * colours[2] + s.a * colours[3] + colours[4], 0., 1.);\n"
    "}\n";

/*
 *   "ds8" (28): a picture made eight times smaller in one go, the first step of a blur of what is
 *   behind a layer (capture_backdrop()). Its numbers are four places, one and three pixels of the
 *   picture away each way: with the four of them mirrored in both directions, sixteen samples of
 *   four pixels each, they are the sixty-four pixels that become one. (CoreAnimation's own shaders
 *   for four and for six samples are of that kind; for this one the OpenGL ES renderer has none.)
 *   Drawn as it was given, one sample in the middle, four pixels of the sixty-four made the one:
 *   what is blurred after that shimmers when it moves.
 *   The colour of the corners is not the picture's to take: CoreAnimation's own shaders for four
 *   and for six samples do not touch it, and it is the layer's opacity, which it applies where the
 *   layer is laid on the screen. Multiplied in here, what was captured came out at the opacity of
 *   the layer that asked for it -- 0.45 for the translucent minus on a jiggling icon -- and
 *   everything made of it after, the blur, the curve of brightness and the colour matrix, worked
 *   on a picture too dark: the minus came out stained with what was behind it instead of the
 *   light grey it is on a phone.
 */
/*
 *   "sb3" (40): four samples around a point, averaged -- the same four places as "ds4" is given,
 *   one pixel out each way, with no weights of its own. It is asked for where a shadow is laid
 *   over what is behind it (the cards of the switcher of running applications) and in the home
 *   screen's edit mode. CoreAnimation's OpenGL ES renderer has no shader for it and, unlike the
 *   ones it never asks about, it asks and is told no -- and then what needs it is not drawn at
 *   all, so the shadow is missing. This waits for a way to hand CoreAnimation a program where it
 *   looks for one: answering that the renderer has the function (src/inject.c, glyes=40) only
 *   kills the window server, and no draw with no program ever arrives here (see there).
 */
static const char blur4_fragment[] =
    "#version 300 es\n"
    "uniform lowp sampler2D texture0;\n"
    "uniform highp vec2 places[4];\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "out lowp vec4 result;\n"
    "void main() {\n"
    "  highp vec2 middle = texcoord / vec2(textureSize(texture0, 0));\n"
    "  result = .25 * (texture(texture0, middle + places[0]) + texture(texture0, middle + places[1]) +\n"
    "      texture(texture0, middle + places[2]) + texture(texture0, middle + places[3]));\n"
    "}\n";

static const char box_fragment[] =
    "#version 300 es\n"
    "uniform lowp sampler2D texture0;\n"
    "uniform highp vec2 places[4];\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "out lowp vec4 result;\n"
    "void main() {\n"
    "  highp vec2 middle = texcoord / vec2(textureSize(texture0, 0));\n"
    "  highp vec4 sum = vec4(0.);\n"
    "  for (int i = 0; i < 4; i++) {\n"
    "    sum += texture(texture0, middle + places[i]) + texture(texture0, middle - places[i]);\n"
    "    sum += texture(texture0, middle + places[i] * vec2(1., -1.)) + texture(texture0, middle + places[i] * vec2(-1., 1.));\n"
    "  }\n"
    "  result = sum * .0625;\n"
    "}\n";

static int function_numbers;            /* boot-arg glnumbers=1 */

/* Four of a function's numbers at a time, for the line above (one of a few buffers in turn). */
static const char *
number_text(const float *values, size_t from, size_t count)
{
	static char texts[5][80];
	static unsigned which;
	char *text = texts[which++ % (sizeof(texts) / sizeof(texts[0]))];

	if (from >= count) {
		return "";
	}
	snprintf(text, sizeof(texts[0]), " [%g %g %g %g]", (double)values[from],
	    from + 1 < count ? (double)values[from + 1] : 0.0, from + 2 < count ? (double)values[from + 2] : 0.0,
	    from + 3 < count ? (double)values[from + 3] : 0.0);
	return text;
}

static void *ca_context;                /* CoreAnimation's GLContext */
static GLfloat function_values[90][20];
static uint8_t function_given[90];

/* From inject.c, at every GLContext::function_uniform(): the numbers a function is given, which no shader of CoreAnimation's takes. */
void
hakios_gl_function_values(void *context, unsigned function, unsigned index, size_t components, size_t count, const float *values)
{
	static uint8_t said[90];

	ca_context = context;
	if (function >= 90 || index != 0 || components * count > 20) {
		return;
	}
	/* (boot-arg glnumbers=1: every set of numbers a function is given that is not the one before,
	   up to a dozen of them -- the same function serves many a layer, with a matrix of its own) */
	if (!said[function] || (function_numbers && said[function] < 12 &&
	    memcmp(function_values[function], values, components * count * sizeof(values[0])) != 0)) {
		said[function]++;
		say("hakios-gl: CoreAnimation gives its function %u numbers: %zu of %zu:%s%s%s%s%s%s%s%s%s%s\n", function, count,
		    components, number_text(values, 0, components * count), number_text(values, 4, components * count),
		    number_text(values, 8, components * count), number_text(values, 12, components * count),
		    number_text(values, 16, components * count), "", "", "", "", "");
	}
	memcpy(function_values[function], values, components * count * sizeof(values[0]));
	function_given[function] = (uint8_t)(components * count);
}

/* boot-arg glplain=0: leave such draws as they are; 2: also those without a texture; 3: the two with a colour matrix drawn plainly too */
static int plain_draws = 1;

/*
 * The blur whose radius varies over the picture (the filter variableBlur with a mask: the strip
 * under the status bar in Search, through which what scrolls up fades into a blur) is made of two
 * functions, "vrd" (38) and "vrb" (39): the first, four times over, is to make of a picture its
 * smaller copies, each from the one before, and the second reads among them by the mask. In the
 * Metal renderer the copies are the levels of one texture. The OpenGL ES renderer has neither
 * shader, and nothing that says which level is drawn into: what it does, four times, is to clear
 * the texture and draw into it with that same texture as the source. What that leaves is the
 * driver's to decide (here now the picture, now nothing: the strip came out black after one
 * route to Search and right after another).
 * Here the levels are textures of our own, each half the size of the one before, one chain of
 * them for each picture blurred so: "vrd", whose one number is the level it reads, makes level
 * L + 1 of level L instead of drawing the picture into itself (vblur_level()), and "vrb" reads
 * the chain by the mask (vblur_draw_begin()). Boot-arg vblur=0 leaves it as it was before: no
 * level made, the picture not drawn from itself nor cleared for it, and "vrb" copying it out
 * plainly -- the strip unblurred. That stand-in had a fault of its own: it showed whatever the
 * picture last held, and once in a few dozen times in Search that was the wallpaper half dimmed
 * as it had been in the middle of Search's coming in, until something drew the strip again.
 *
 * Which function a draw is can be asked of CoreAnimation's context only while it draws (between
 * frames the place it is read from may be gone: the window server died of being asked at a
 * glClear). So every clear of a texture is put off, with the scissor and the colour it was to be
 * made with, until the next draw says what it is: that function, and the clear is dropped with
 * the draw; anything else, and it is made first (as it is before anything else that could tell
 * the difference: another framebuffer, another attachment, a texture deleted or filled, the end
 * of a frame). Only the clears of a texture that was also bound to be read used to be put off,
 * but CoreAnimation clears a surface as it makes it the target (GLESContext::set_surface: the
 * framebuffer, the viewport, the clear), before it binds the textures of the draw that follows:
 * the first of the four clears found the picture of the step before on the first unit, was
 * made, and left the strip black -- now in the first Search of a run, now from the second on,
 * by what had been drawn before.
 */
/*
 * Boot-arg vblur=0: the stand-in. vblur=2, for checking: the strip painted by its mask instead of
 * blurred, red where the radius is whole, blue where there is none, and the mask's pixels in the log.
 */
static int vblur_on = 1;

/*
 * Halving: a pixel of the level made is the average of the sixteen of the level it is made of
 * around it, by weight (four samples, each the GPU's own average of four pixels), which is what
 * makes a chain of such levels look blurred rather than coarse when it is read back enlarged.
 */
static const char vblur_vertex[] =
    "#version 300 es\n"
    "void main() {\n"
    "  vec2 corner = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);\n"
    "  gl_Position = vec4(corner, 0.0, 1.0);\n"
    "}\n";
static const char halve_fragment[] =
    "#version 300 es\n"
    "uniform highp sampler2D source;\n"
    "uniform highp vec2 texel;\n"
    "out highp vec4 result;\n"
    "void main() {\n"
    "  highp vec2 at = gl_FragCoord.xy * 2.0 * texel;\n"
    "  result = 0.25 * (texture(source, at + texel * vec2(-1.0, -1.0)) + texture(source, at + texel * vec2(1.0, -1.0)) +\n"
    "      texture(source, at + texel * vec2(-1.0, 1.0)) + texture(source, at + texel * vec2(1.0, 1.0)));\n"
    "}\n";
/*
 * Reading the chain: the mask (its opacity, on the second unit, at CoreAnimation's second texture
 * coordinates) says how much of the radius (the function's first number, in pixels of the
 * picture) is wanted at each pixel; a radius of r is read at level log2(r), between two levels
 * mixed. The mask's coordinates run past its ends (above the strip's top, below its bottom) and
 * the texture repeats: unheld, the last row of the strip read the mask's first, the whole radius,
 * and came out a line blurred darker than what it lay on. They are held to the mask's ends.
 * With the function's second number set (inputNormalizeEdges, it seems), what the blur drew in
 * from outside the picture -- nothing, transparent -- is made up for by dividing by the opacity,
 * as the edges of an ordinary blur are.
 * The colour's opacity is the blurring layer's (Spotlight's strip fades so while the gesture that
 * dismisses Search is under way), and CoreAnimation puts what this draws on the screen as it is,
 * without blending: so the opacity is how much of the blur is shown over the picture itself, not a
 * darkening. Multiplied in, the strip went dark with it -- to a quarter, in four frames, at each
 * start of that gesture -- and stayed dark whenever the gesture ended between two of the window
 * server's renderings of the strip: it reuses the last one until what is behind the strip changes
 * (the dark strip in Search, rc.jobs.strip).
 */
static const char vblur_draw_vertex[] =
    "#version 300 es\n"
    "uniform highp mat4 vertex_matrix;\n"
    "in highp vec4 vertex_position;\n"
    "in lowp vec4 vertex_color;\n"
    "in highp vec2 vertex_texcoord0;\n"
    "in highp vec2 vertex_texcoord1;\n"
    "out lowp vec4 color;\n"
    "out highp vec2 texcoord;\n"
    "out highp vec2 maskcoord;\n"
    "void main() {\n"
    "  gl_Position = vertex_matrix * vertex_position;\n"
    "  color = vertex_color;\n"
    "  texcoord = vertex_texcoord0;\n"
    "  maskcoord = vertex_texcoord1;\n"
    "}\n";
static const char vblur_fragment[] =
    "#version 300 es\n"
    "uniform highp sampler2D level0;\n"
    "uniform highp sampler2D mask;\n"
    "uniform highp sampler2D level1;\n"
    "uniform highp sampler2D level2;\n"
    "uniform highp sampler2D level3;\n"
    "uniform highp sampler2D level4;\n"
    "uniform highp float radius;\n"
    "uniform int levels;\n"
    "uniform highp float normalize_edges;\n"
    "uniform int paint;\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "in highp vec2 maskcoord;\n"
    "out highp vec4 result;\n"
    "highp vec4 level(int k, highp vec2 at) {\n"
    "  if (k <= 0) return texture(level0, at);\n"
    "  if (k == 1) return texture(level1, at);\n"
    "  if (k == 2) return texture(level2, at);\n"
    "  if (k == 3) return texture(level3, at);\n"
    "  return texture(level4, at);\n"
    "}\n"
    "void main() {\n"
    "  highp vec2 at = texcoord / vec2(textureSize(level0, 0));\n"
    "  highp vec2 mask_size = vec2(textureSize(mask, 0));\n"
    "  highp vec2 m_at = maskcoord.x > 1.5 || maskcoord.y > 1.5 ? maskcoord / mask_size : maskcoord;\n"
    "  m_at = clamp(m_at, 0.5 / mask_size, 1.0 - 0.5 / mask_size);\n"
    "  highp float m = texture(mask, m_at).a;\n"
    "  highp float lod = clamp(log2(max(m * radius, 1.0)), 0.0, float(levels - 1));\n"
    "  int k = int(floor(lod));\n"
    "  highp vec4 c = mix(level(k, at), level(min(k + 1, levels - 1), at), lod - float(k));\n"
    "  if (normalize_edges > 0.5) {\n"
    "    c = c.a > 0.004 ? vec4(c.rgb / c.a, 1.0) : vec4(0.0);\n"
    "    highp vec4 sharp = texture(level0, at);\n"
    "    sharp = sharp.a > 0.004 ? vec4(sharp.rgb / sharp.a, 1.0) : c;\n"
    "    result = vec4(mix(sharp.rgb, c.rgb, color.a), 1.0);\n"
    "  } else {\n"
    "    result = color * c;\n"
    "  }\n"
    "  if (paint != 0) {\n"
    "    highp float t = m;\n"
    "    result = vec4(t, 0.25 * c.g, 1.0 - t, 1.0);\n"
    "  }\n"
    "}\n";

static GLuint
vblur_program(const char *vertex, const char *fragment, const char *what)
{
	GLuint program = glCreateProgram(), shader;
	const GLchar *text;
	GLint good = 0;
	char said[512] = "";

	shader = glCreateShader(GL_VERTEX_SHADER);
	text = vertex;
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	glAttachShader(program, shader);
	shader = glCreateShader(GL_FRAGMENT_SHADER);
	text = fragment;
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &good);
	if (!good) {
		glGetShaderInfoLog(shader, sizeof(said), NULL, said);
	}
	glAttachShader(program, shader);
	glBindAttribLocation(program, 0, "vertex_position");
	glBindAttribLocation(program, 1, "vertex_color");
	glBindAttribLocation(program, 2, "vertex_texcoord0");
	glBindAttribLocation(program, 3, "vertex_texcoord1");
	glLinkProgram(program);
	glGetProgramiv(program, GL_LINK_STATUS, &good);
	say("hakios-gl: a program of ours for the blur whose radius varies (%s): %s %s\n", what, good ? "made" : "NOT MADE", said);
	return good ? program : 0;
}

static struct vblur_chain *
vblur_chain_of(struct eagl *e, GLuint picture, bool make)
{
	struct vblur_chain *oldest = &e->chains[0];

	for (unsigned i = 0; i < VBLUR_CHAINS; i++) {
		if (e->chains[i].picture == picture && picture != 0) {
			return &e->chains[i];
		}
		if (e->chains[i].used < oldest->used) {
			oldest = &e->chains[i];
		}
	}
	if (!make) {
		return NULL;
	}
	/* (the one least lately used gives its textures up; they are made again at the sizes wanted) */
	oldest->picture = picture;
	oldest->made = 0;
	oldest->width = oldest->height = 0;
	return oldest;
}

static void
vblur_forget(struct eagl *e, GLuint picture)
{
	struct vblur_chain *chain = vblur_chain_of(e, picture, false);

	if (chain != NULL) {
		chain->picture = 0;
		chain->made = 0;
	}
}

/*
 * A draw of "vrd" (function 38) that reads level `from`: level from + 1 is made of it, in a
 * texture of ours. Every bit of state touched is put back as CoreAnimation had it.
 */
static void
vblur_level(struct eagl *e, int from)
{
	GLuint picture = e->bound[0];
	struct vblur_chain *chain;
	GLint view[4], box[4], width = 0, height = 0, to = from + 1;
	GLboolean scissored, blended;
	GLuint source;

	if (from < 0 || to >= VBLUR_LEVELS || picture == 0) {
		return;
	}
	if (e->halve == 0) {
		e->halve = vblur_program(vblur_vertex, halve_fragment, "halving");
		if (e->halve != 0) {
			glUseProgram(e->halve);
			glUniform1i(glGetUniformLocation(e->halve, "source"), 0);
			e->halve_texel = glGetUniformLocation(e->halve, "texel");
			glUseProgram(0);
		}
	}
	if (e->halve == 0) {
		return;
	}
	glActiveTexture(GL_TEXTURE0);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
	chain = vblur_chain_of(e, picture, true);
	chain->used = e->frames + 1;
	if (chain->width != width || chain->height != height) {
		chain->width = width;
		chain->height = height;
		chain->made = 1;
		for (int k = 1; k < VBLUR_LEVELS; k++) {
			chain->level_width[k] = 0;
		}
	}
	if (from == 0) {
		chain->made = 1;                        /* (the picture is new: the levels made of the one before are not of it) */
	}
	if (from >= chain->made) {
		glActiveTexture(GL_TEXTURE0 + e->unit);
		return;                                 /* (the level it is to be made of is not there) */
	}
	if (chain->level_width[to] == 0) {
		GLsizei w = chain->width, h = chain->height;

		for (int k = 0; k < to; k++) {
			w = w / 2 > 1 ? w / 2 : 1;
			h = h / 2 > 1 ? h / 2 : 1;
		}
		if (chain->level[to] == 0) {
			glGenTextures(1, &chain->level[to]);
			glGenFramebuffers(1, &chain->framebuffer[to]);
		}
		glBindTexture(GL_TEXTURE_2D, chain->level[to]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri(GL_TEXTURE_2D, 0x2801, 0x2601);         /* min filter: linear */
		glTexParameteri(GL_TEXTURE_2D, 0x2800, 0x2601);         /* mag filter: linear */
		glTexParameteri(GL_TEXTURE_2D, 0x2802, 0x812f);         /* clamp to edge */
		glTexParameteri(GL_TEXTURE_2D, 0x2803, 0x812f);
		glBindFramebuffer(GL_FRAMEBUFFER, chain->framebuffer[to]);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, chain->level[to], 0);
		chain->level_width[to] = w;
		chain->level_height[to] = h;
	}
	source = from == 0 ? picture : chain->level[from];
	glGetIntegerv(GL_VIEWPORT, view);
	glGetIntegerv(GL_SCISSOR_BOX, box);
	scissored = glIsEnabled(GL_SCISSOR_TEST);
	blended = glIsEnabled(GL_BLEND);
	glBindFramebuffer(GL_FRAMEBUFFER, chain->framebuffer[to]);
	glViewport(0, 0, chain->level_width[to], chain->level_height[to]);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);
	glUseProgram(e->halve);
	glBindTexture(GL_TEXTURE_2D, source);
	glUniform2f(e->halve_texel, 1.0f / (float)(from == 0 ? chain->width : chain->level_width[from]),
	    1.0f / (float)(from == 0 ? chain->height : chain->level_height[from]));
	glDrawArrays(GL_TRIANGLES, 0, 3);
	chain->made = to + 1;
	/* back as it was */
	glBindTexture(GL_TEXTURE_2D, picture);
	glUseProgram(0);
	(blended ? glEnable : glDisable)(GL_BLEND);
	(scissored ? glEnable : glDisable)(GL_SCISSOR_TEST);
	glScissor(box[0], box[1], box[2], box[3]);
	glViewport(view[0], view[1], view[2], view[3]);
	glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
	glActiveTexture(GL_TEXTURE0 + e->unit);
}

static bool
reads_what_it_writes(struct eagl *e)
{
	return e->program == 0 && e->colour != 0 && e->colour == e->bound[0] && ca_context != NULL &&
	       *(*(uint8_t **)((char *)ca_context + 0x10) + 0x10) == FUNCTION_VARIABLE_DOWNSAMPLE;
}

static void
clear_now(struct eagl *e)
{
	GLint box[4] = { 0, 0, 0, 0 };
	GLfloat colour[4] = { 0, 0, 0, 0 };
	GLboolean boxed;

	if (e->unclear == 0) {
		return;
	}
	boxed = glIsEnabled(GL_SCISSOR_TEST);
	glGetIntegerv(GL_SCISSOR_BOX, box);
	glGetFloatv(GL_COLOR_CLEAR_VALUE, colour);
	(e->unclear_boxed ? glEnable : glDisable)(GL_SCISSOR_TEST);
	glScissor(e->unclear_box[0], e->unclear_box[1], e->unclear_box[2], e->unclear_box[3]);
	glClearColor(e->unclear_colour[0], e->unclear_colour[1], e->unclear_colour[2], e->unclear_colour[3]);
	glClear(e->unclear);
	e->unclear = 0;
	(boxed ? glEnable : glDisable)(GL_SCISSOR_TEST);
	glScissor(box[0], box[1], box[2], box[3]);
	glClearColor(colour[0], colour[1], colour[2], colour[3]);
}

/* One of our programs, made: CoreAnimation's own vertex arrays go in at the places it has them. */
static GLuint
plain_program(const char *fragment, const char *what)
{
	GLuint program = glCreateProgram(), shader;
	const GLchar *text;
	GLint good = 0;

	shader = glCreateShader(GL_VERTEX_SHADER);
	text = plain_vertex;
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	glAttachShader(program, shader);
	shader = glCreateShader(GL_FRAGMENT_SHADER);
	text = fragment;
	glShaderSource(shader, 1, &text, NULL);
	glCompileShader(shader);
	glAttachShader(program, shader);
	glBindAttribLocation(program, 0, "vertex_position");
	glBindAttribLocation(program, 1, "vertex_color");
	glBindAttribLocation(program, 2, "vertex_texcoord0");
	glLinkProgram(program);
	glGetProgramiv(program, GL_LINK_STATUS, &good);
	say("hakios-gl: a program of ours for the draws CoreAnimation makes with none (%s): %s\n", what, good ? "made" : "NOT MADE");
	return program;
}

/*
 * A census (boot-arg glcensus=1) of what CoreAnimation's OpenGL ES renderer has no shader for and
 * meets all the same: every draw it makes with no program, by function, and every time it asks
 * for a function and is told there is none (it then draws the thing another way, or not at
 * all). Written down: each case the first time it is met, with what it is made of -- where on
 * which framebuffer, the textures, the blending, the numbers CoreAnimation has for the function
 * (a filter's inputs) and how the draw is made here; every ten seconds, what there was of each
 * in those seconds (which is what tells the screens of a scenario apart); and with that the
 * count of each since the start.
 */
enum { CENSUS_NOT_DRAWN, CENSUS_PLAIN, CENSUS_TABLE, CENSUS_VIBRANT, CENSUS_MASKING, CENSUS_BOX, CENSUS_BLUR4, CENSUS_LEVEL,
       CENSUS_VBLUR, CENSUS_KINDS };
static const char *const census_kinds[CENSUS_KINDS] = {
	"NOT DRAWN (no program, and no texture, or nothing of ours to draw it with, or it would read what it writes)", "drawn as the picture it is given (colour times texture)",
	"drawn through a table (ours, for the home indicator)", "drawn with our program for a colour matrix over what is behind",
	"drawn with our program for a colour matrix over premultiplied pixels",
	"drawn with our program that makes a picture eight times smaller",
	"drawn with our program that averages four samples around a point (a shadow's blur)",
	"made into a level of ours, half the size of the one before (a blur whose radius varies)",
	"drawn with our program that reads the levels by the mask (a blur whose radius varies)",
};
static int census_on;
static struct census {
	unsigned draws[CENSUS_KINDS], lately[CENSUS_KINDS];
	unsigned refused, refused_lately;
	uint8_t said;                   /* a bit for each kind met */
} census[90];
static uint64_t census_told;

static const char *
census_name(unsigned function)
{
	static const char names[] = HAKIOS_CA_FUNCTIONS;
	static char name[4];

	memcpy(name, function < 90 ? names + 4 * function : "?  ", 3);
	return name;
}

/* From inject.c: CoreAnimation asked whether the function it is about to use exists, and was told no. */
static uint16_t frame_refused[90], frame_noprog[90][CENSUS_KINDS];     /* (glframes=1) this frame's, by function */

void
hakios_gl_function_refused(unsigned function)
{
	if (frame_lines && function < 90) {
		frame_refused[function]++;
	}
	if (census_on && function < 90) {
		census[function].refused++;
		census[function].refused_lately++;
	}
}

static void
census_draw(struct eagl *e, unsigned function, unsigned kind)
{
	char textures[200] = "", numbers[200] = "";
	GLint source = 0, destination = 0, viewport[4] = { 0, 0, 0, 0 };
	float low[2] = { 0, 0 }, high[2] = { 0, 0 };
	size_t used = 0;

	if (frame_lines && function < 90) {
		frame_noprog[function][kind]++;
	}
	if (!census_on || function >= 90) {
		return;
	}
	census[function].draws[kind]++;
	census[function].lately[kind]++;
	if (census[function].said & (1u << kind)) {
		return;
	}
	census[function].said |= (uint8_t)(1u << kind);
	for (unsigned unit = 0; unit < 4; unit++) {
		GLint width = 0, height = 0, format = 0;

		if (e->bound[unit] == 0) {
			continue;
		}
		glActiveTexture(GL_TEXTURE0 + unit);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &format);
		used += (size_t)snprintf(textures + used, sizeof(textures) - used, " [%u] %d x %d (%#x)", unit, width, height,
		    (unsigned)format);
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	for (unsigned i = 0; i < 4 && e->arrays[0].pointer != NULL && e->arrays[0].type == GL_FLOAT && e->arrays[0].size >= 2; i++) {
		float place[2];

		memcpy(place, (const uint8_t *)e->arrays[0].pointer + i * (size_t)(e->arrays[0].stride ? e->arrays[0].stride :
		    4 * e->arrays[0].size), sizeof(place));
		for (unsigned c = 0; c < 2; c++) {
			low[c] = i == 0 || place[c] < low[c] ? place[c] : low[c];
			high[c] = i == 0 || place[c] > high[c] ? place[c] : high[c];
		}
	}
	used = 0;
	for (unsigned i = 0; i < function_given[function] && used < sizeof(numbers) - 16; i++) {
		used += (size_t)snprintf(numbers + used, sizeof(numbers) - used, " %.3g", (double)function_values[function][i]);
	}
	glGetIntegerv(GL_BLEND_SRC_RGB, &source);
	glGetIntegerv(GL_BLEND_DST_RGB, &destination);
	glGetIntegerv(GL_VIEWPORT, viewport);
	say("hakios-gl: census: function %u (\"%s\") with no program, %s: first at %g,%g to %g,%g of framebuffer %u (%d x %d); "
	    "textures%s; blending %s (%#x, %#x); its numbers:%s\n", function, census_name(function), census_kinds[kind], (double)low[0],
	    (double)low[1], (double)high[0], (double)high[1], e->framebuffer, viewport[2], viewport[3], textures[0] ? textures : " none",
	    glIsEnabled(GL_BLEND) ? "on" : "off", (unsigned)source, (unsigned)destination, numbers[0] ? numbers : " none");
}

/* Every ten seconds: what there was since the last time, and in all. */
/*
 * (glframes=1) after a frame's line, when it is not what the frame before had: the functions
 * CoreAnimation was refused in it, its draws with no program by function and kind (census_kinds[]),
 * and what was done with groups that hold a vibrant layer (group_draw_begin()).
 */
static void
frame_functions(struct eagl *e)
{
	static char said[600];
	char text[600] = "";
	size_t used = 0;

	for (unsigned f = 0; f < 90 && used < sizeof(text) - 40; f++) {
		if (frame_refused[f] != 0) {
			used += (size_t)snprintf(text + used, sizeof(text) - used, " refused %u %s x%u;", f, census_name(f), frame_refused[f]);
		}
		for (unsigned k = 0; k < CENSUS_KINDS; k++) {
			if (frame_noprog[f][k] != 0 && used < sizeof(text) - 40) {
				used += (size_t)snprintf(text + used, sizeof(text) - used, " %u %s kind %u x%u;", f, census_name(f), k,
				    frame_noprog[f][k]);
			}
		}
	}
	if (group_covered + group_laid + group_flattened != 0 && used < sizeof(text) - 60) {
		used += (size_t)snprintf(text + used, sizeof(text) - used, " groups: %u covered, %u laid, %u flattened;", group_covered,
		    group_laid, group_flattened);
	}
	group_covered = group_laid = group_flattened = 0;
	if (used != 0 && strcmp(text, said) != 0) {
		say("hakios-gl: f %u functions:%s\n", e->frames, text);
	}
	memcpy(said, text, used + 1);
	bzero(frame_refused, sizeof(frame_refused));
	bzero(frame_noprog, sizeof(frame_noprog));
}

static void
census_report(void)
{
	char lately[900] = "", all[900] = "";
	size_t used_lately = 0, used_all = 0;
	uint64_t now = now_us();

	if (!census_on || now - census_told < 10000000) {
		return;
	}
	census_told = now;
	for (unsigned f = 0; f < 90; f++) {
		struct census *c = &census[f];
		unsigned drawn = 0, drawn_lately = 0;

		for (unsigned k = 0; k < CENSUS_KINDS; k++) {
			drawn += c->draws[k];
			drawn_lately += c->lately[k];
			c->lately[k] = 0;
		}
		if ((drawn_lately != 0 || c->refused_lately != 0) && used_lately < sizeof(lately) - 40) {
			used_lately += (size_t)snprintf(lately + used_lately, sizeof(lately) - used_lately, " %u %s x%u", f, census_name(f),
			    drawn_lately);
			if (c->refused_lately != 0) {
				used_lately += (size_t)snprintf(lately + used_lately, sizeof(lately) - used_lately, " (refused x%u)", c->refused_lately);
			}
		}
		if ((drawn != 0 || c->refused != 0) && used_all < sizeof(all) - 60) {
			used_all += (size_t)snprintf(all + used_all, sizeof(all) - used_all, " %u %s x%u", f, census_name(f), drawn);
			if (c->draws[CENSUS_NOT_DRAWN] != 0) {
				used_all += (size_t)snprintf(all + used_all, sizeof(all) - used_all, " (x%u not drawn)", c->draws[CENSUS_NOT_DRAWN]);
			}
			if (c->refused != 0) {
				used_all += (size_t)snprintf(all + used_all, sizeof(all) - used_all, " (refused x%u)", c->refused);
			}
		}
		c->refused_lately = 0;
	}
	if (lately[0] != 0) {
		say("hakios-gl: census: in the last ten seconds:%s\n", lately);
		say("hakios-gl: census: since the start:%s\n", all);
	}
}

/* A draw of "vrb" (function 39) made with our program over the chain: true if it can be. */
static bool
vblur_draw_begin(struct eagl *e, struct vblur_chain *chain, GLint enabled[4])
{
    if(e->p1543.frame_live)e->p1543.extra[W_BLUR]++;
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static unsigned told;
	int levels = chain->made < 5 ? chain->made : 5;

	if (e->vblur == 0) {
		e->vblur = vblur_program(vblur_draw_vertex, vblur_fragment, "reading the levels by the mask");
		if (e->vblur == 0) {
			vblur_on = 0;                   /* (better the stand-in than nothing) */
			return false;
		}
		glUseProgram(e->vblur);
		glUniform1i(glGetUniformLocation(e->vblur, "level0"), 0);
		glUniform1i(glGetUniformLocation(e->vblur, "mask"), 1);
		for (int k = 1; k < 5; k++) {
			char name[8] = "levelN";

			name[5] = (char)('0' + k);
			glUniform1i(glGetUniformLocation(e->vblur, name), k + 1);
		}
		e->vblur_matrix = glGetUniformLocation(e->vblur, "vertex_matrix");
		e->vblur_radius = glGetUniformLocation(e->vblur, "radius");
		e->vblur_levels = glGetUniformLocation(e->vblur, "levels");
		e->vblur_normalize = glGetUniformLocation(e->vblur, "normalize_edges");
		e->vblur_paint = glGetUniformLocation(e->vblur, "paint");
	}
	glUseProgram(e->vblur);
	glUniformMatrix4fv(e->vblur_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
	glUniform1f(e->vblur_radius, function_values[FUNCTION_VARIABLE_BLUR][0]);
	glUniform1i(e->vblur_levels, levels);
	glUniform1f(e->vblur_normalize, function_values[FUNCTION_VARIABLE_BLUR][1]);
	glUniform1i(e->vblur_paint, vblur_on == 2);
	for (int k = 1; k < 5; k++) {
		glActiveTexture(GL_TEXTURE0 + k + 1);
		glBindTexture(GL_TEXTURE_2D, k < chain->made ? chain->level[k] : e->bound[0]);
	}
	glActiveTexture(GL_TEXTURE0 + e->unit);
	e->vblur_bound = true;
	for (GLuint i = 0; i < 4; i++) {
		glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
		if (!enabled[i]) {
			glEnableVertexAttribArray(i);
		}
	}
	if (told++ < 4) {
		const uint8_t *at = e->arrays[3].pointer;
		float first[2] = { 0, 0 };

		if (at != NULL && e->arrays[3].type == GL_FLOAT) {
			memcpy(first, at, sizeof(first));
		}
		say("hakios-gl: a blur whose radius varies, read by its mask: %d levels of texture %u (%d x %d), radius %g, numbers %g %g "
		    "%g; the mask's coordinates at the first corner %g %g\n", levels, chain->picture, chain->width, chain->height,
		    (double)function_values[FUNCTION_VARIABLE_BLUR][0], (double)function_values[FUNCTION_VARIABLE_BLUR][1],
		    (double)function_values[FUNCTION_VARIABLE_BLUR][2], (double)function_values[FUNCTION_VARIABLE_BLUR][3],
		    (double)first[0], (double)first[1]);
	}
	if (vblur_on == 2 && told <= 2) {
		/* the mask itself, for the log: a pixel in every twelve, blue green red opacity */
		uint8_t column[4 * 512];
		GLint height = 0;
		char said[1024];
		size_t used = 0;

		glActiveTexture(GL_TEXTURE0 + 1);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glActiveTexture(GL_TEXTURE0 + e->unit);
		if (height > 0 && height <= 512) {
			if (e->reader == 0) {
				glGenFramebuffers(1, &e->reader);
			}
			glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, e->bound[1], 0);
			glPixelStorei(GL_PACK_ALIGNMENT, 1);
			glReadPixels(0, 0, 1, height, GL_BGRA, GL_UNSIGNED_BYTE, column);
			glPixelStorei(GL_PACK_ALIGNMENT, 4);
			glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
			for (GLint y = 0; y < height && used < sizeof(said) - 32; y += 12) {
				used += (size_t)snprintf(said + used, sizeof(said) - used, " %d:%u,%u,%u,%u", y, column[4 * y], column[4 * y + 1],
				    column[4 * y + 2], column[4 * y + 3]);
			}
			say("hakios-gl: the mask of the blur whose radius varies (texture %u, 1 x %d), from its first row:%s (error %#x)\n",
			    e->bound[1], height, said, glGetError());
		}
	}
	return true;
}

/*
 * A vibrant layer inside a group. While a layer of Control Center fades in (its opacity below 1),
 * CoreAnimation draws it and what is in it into a picture of its own, a group, and lays that over
 * the screen at the layer's opacity; at 1 it draws them straight onto the screen. The round
 * buttons of the connectivity module and the "Not Playing" title are vibrant: function 45 ("vcm",
 * our program for a colour matrix over what is behind, which reads the picture it draws into),
 * and in a group what is behind them is the group's picture, cleared to nothing: the colour matrix
 * of nothing is nothing, and they were missing from the screen until the fade was over, the
 * buttons' discs and the title coming in at once some half a second after the rest.
 *
 * So a vibrant draw into a group that holds nothing yet keeps there what it covers (its layer's
 * opacity times its mask), and the matrix with it; when that group is laid over the screen (or
 * over another picture with something in it), our program puts the matrix over what is there
 * by that coverage times the group's opacity -- which is what the group would have given had it
 * been started from what is behind it, and what the draw at full opacity gives. A group that
 * holds a vibrant layer's coverage and is then drawn into, or read any other way, is first made
 * what it would have been (the colour matrix of nothing, by the coverage). A group laid into
 * another group that holds nothing yet passes its coverage on. Boot-arg glgroup=0: as before.
 */

static const char group_cover_fragment[] =
    "#version 300 es\n"
    "uniform lowp sampler2D texture0;\n"
    "uniform highp vec4 texmat;\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "out lowp vec4 result;\n"
    "void main() {\n"
    "  result = color * texture(texture0, texcoord * texmat.xy + texmat.zw);\n"
    "}\n";
static const char group_over_fragment[] =
    "#version 300 es\n"
    "#extension GL_EXT_shader_framebuffer_fetch : require\n"
    "uniform lowp sampler2D texture0;\n"
    "uniform highp vec4 texmat;\n"
    "uniform mediump vec4 colours[5];\n"
    "in lowp vec4 color;\n"
    "in highp vec2 texcoord;\n"
    "layout(location = 0) inout highp vec4 result;\n"
    "void main() {\n"
    "  mediump vec4 layer = color * texture(texture0, texcoord * texmat.xy + texmat.zw);\n"
    "  mediump vec4 behind = result, s = behind;\n"
    "  s.rgb = s.rgb / max(s.a, .005);\n"
    "  s = s.r * colours[0] + s.g * colours[1] + s.b * colours[2] + s.a * colours[3] + colours[4];\n"
    "  s.a = clamp(s.a, 0., 1.);\n"
    "  s.rgb = clamp(s.rgb * s.a, 0., 1.);\n"
    "  result = mix(behind, s, layer.a);\n"
    "}\n";
static const char group_flat_fragment[] =
    "#version 300 es\n"
    "#extension GL_EXT_shader_framebuffer_fetch : require\n"
    "uniform mediump vec4 flat_colour;\n"
    "layout(location = 0) inout highp vec4 result;\n"
    "void main() {\n"
    "  result = flat_colour * result.a;\n"
    "}\n";

#ifndef GL_BLEND_SRC_ALPHA
#define GL_BLEND_SRC_ALPHA              0x80cb
#define GL_BLEND_DST_ALPHA              0x80ca
#endif
#define GL_ONE                          1
#define GL_ONE_MINUS_SRC_ALPHA          0x0303

static GLfloat
clamp01(GLfloat value)
{
	return value < 0 ? 0 : value > 1 ? 1 : value;
}

/* The state of a texture of CoreAnimation's own (not one that stands for an IOSurface), or NULL. */
static struct group_texture *
group_of(struct eagl *e, GLuint texture)
{
	if (!group_vibrant_on || texture == 0 || texture >= GROUP_TEXTURES || image_of(e, texture) != NULL) {
		return NULL;
	}
	if (e->groups == NULL && (e->groups = calloc(GROUP_TEXTURES, sizeof(*e->groups))) == NULL) {
		return NULL;
	}
	return &e->groups[texture];
}

/* Our programs for it, made the first time. */
static bool
group_programs(struct eagl *e)
{
	GLint good = 0, good2 = 0, good3 = 0;

	if (e->group_cover != 0 || e->group_failed) {
		return !e->group_failed;
	}
	e->group_cover = plain_program(group_cover_fragment, "a vibrant layer's coverage, in a group");
	e->group_over = plain_program(group_over_fragment, "a group's vibrant layer over what is behind it");
	e->group_flat = plain_program(group_flat_fragment, "a group's vibrant layer as it would have been");
	glGetProgramiv(e->group_cover, GL_LINK_STATUS, &good);
	glGetProgramiv(e->group_over, GL_LINK_STATUS, &good2);
	glGetProgramiv(e->group_flat, GL_LINK_STATUS, &good3);
	e->group_failed = !good || !good2 || !good3;
	e->group_cover_matrix = glGetUniformLocation(e->group_cover, "vertex_matrix");
	e->group_cover_texmat = glGetUniformLocation(e->group_cover, "texmat");
	e->group_over_matrix = glGetUniformLocation(e->group_over, "vertex_matrix");
	e->group_over_texmat = glGetUniformLocation(e->group_over, "texmat");
	e->group_over_colours = glGetUniformLocation(e->group_over, "colours");
	e->group_flat_matrix = glGetUniformLocation(e->group_flat, "vertex_matrix");
	e->group_flat_colour = glGetUniformLocation(e->group_flat, "flat_colour");
	return !e->group_failed;
}

/*
 * A group that holds a vibrant layer's coverage made what CoreAnimation drew into it: the colour
 * matrix of nothing (its numbers added, opacity and all), by the coverage. Drawn through a
 * framebuffer of ours, the whole texture; everything of CoreAnimation's put back after.
 */
static void
group_flatten(struct eagl *e, GLuint texture, struct group_texture *g)
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static const GLfloat corners[8] = { -1, -1, 1, -1, -1, 1, 1, 1 };
	GLint view[4], box[4], width = 0, height = 0, enabled[3];
	GLboolean scissored, blending;
	GLfloat flat[4], alpha = clamp01(g->colours[19]);

	g->state = GROUP_NONE;
	group_flattened++;
	flat[3] = alpha;
	for (int i = 0; i < 3; i++) {
		flat[i] = clamp01(g->colours[16 + i] * alpha);
	}
	glGetIntegerv(GL_VIEWPORT, view);
	glGetIntegerv(GL_SCISSOR_BOX, box);
	scissored = glIsEnabled(GL_SCISSOR_TEST);
	blending = glIsEnabled(GL_BLEND);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, texture);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
	glBindTexture(GL_TEXTURE_2D, e->bound[0]);
	glActiveTexture(GL_TEXTURE0 + e->unit);
	if (e->reader == 0) {
		glGenFramebuffers(1, &e->reader);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->reader);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
	glViewport(0, 0, width, height);
	glDisable(GL_SCISSOR_TEST);
	if (flat[3] == 0) {
		GLfloat colour[4];

		/* (nothing by any coverage is nothing: the numbers add no opacity, as they do not in Control Center) */
		glGetFloatv(GL_COLOR_CLEAR_VALUE, colour);
		glClearColor(0, 0, 0, 0);
		glClear(GL_COLOR_BUFFER_BIT);
		glClearColor(colour[0], colour[1], colour[2], colour[3]);
	} else if (group_programs(e)) {
		glDisable(GL_BLEND);
		glUseProgram(e->group_flat);
		glUniformMatrix4fv(e->group_flat_matrix, 1, 0, identity);
		glUniform4fv(e->group_flat_colour, 1, flat);
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
		}
		glDisableVertexAttribArray(1);
		glDisableVertexAttribArray(2);
		glEnableVertexAttribArray(0);
		glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, corners);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glVertexAttribPointer(0, e->arrays[0].size, e->arrays[0].type, 0, e->arrays[0].stride, e->arrays[0].pointer);
		for (GLuint i = 0; i < 3; i++) {
			(enabled[i] ? glEnableVertexAttribArray : glDisableVertexAttribArray)(i);
		}
		glUseProgram(e->program);
		(blending ? glEnable : glDisable)(GL_BLEND);
	}
	glBindFramebuffer(GL_FRAMEBUFFER, e->framebuffer);
	glViewport(view[0], view[1], view[2], view[3]);
	glScissor(box[0], box[1], box[2], box[3]);
	(scissored ? glEnable : glDisable)(GL_SCISSOR_TEST);
}

/* A texture's contents are made anew (an upload, a copy into it): whatever it held is gone. */
static void
group_forget(struct eagl *e, GLuint texture)
{
	struct group_texture *g = e->groups != NULL && texture < GROUP_TEXTURES ? &e->groups[texture] : NULL;

	if (g != NULL) {
		g->state = GROUP_NONE;
	}
}

/* A texture is about to be read other than by a draw that lays a group over a picture: it is made what it would have been. */
static void
group_read(struct eagl *e, GLuint texture)
{
	struct group_texture *g = e->groups != NULL && texture != 0 && texture < GROUP_TEXTURES ? &e->groups[texture] : NULL;

	if (g != NULL && g->state == GROUP_VIBRANT) {
		group_flatten(e, texture, g);
	}
}

/*
 * CoreAnimation's own uniform of its program in use, by name (a matrix of 16 numbers, or a vector of 4):
 * its first n numbers; false if it has none. (Read into room for 16: a uniform whose size the library
 * does not know comes back as big as a matrix.)
 */
static bool
group_uniform(struct eagl *e, const char *name, GLfloat *values, unsigned n)
{
	GLint location = glGetUniformLocation(e->program, name);
	GLfloat all[16] = { 0 };

	if (location < 0) {
		return false;
	}
	glGetUniformfv(e->program, location, all);
	memcpy(values, all, sizeof(GLfloat) * (n < 16 ? n : 16));
	return true;
}

/*
 * Before a draw: is it one of the above, and if so, set up for it (the draw itself is CoreAnimation's,
 * with its arrays). Returns 0 for a draw left as it is, 1 for one of ours (group_draw_end() after it).
 */
static int
group_draw_begin(struct eagl *e, GLint enabled[4])
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static uint8_t said[90];
	unsigned function = ca_context != NULL ? *(*(uint8_t **)((char *)ca_context + 0x10) + 0x10) : 90;
	struct group_texture *into = group_of(e, e->colour), *from = NULL;
	const GLfloat *colours = NULL;
	GLfloat matrix[16], texmat[4] = { 1, 1, 0, 0 };
	bool cover;

	if (!group_vibrant_on || e->colour == 0 || e->framebuffer == 0) {
		return 0;
	}
	if (e->program == 0 && function == FUNCTION_VIBRANT_MATRIX && fetch_offered && function_given[function] == 20 &&
	    e->bound[0] != 0 && e->bound[0] != e->colour && into != NULL && (into->state == GROUP_FRESH ||
	    (into->state == GROUP_VIBRANT && memcmp(into->colours, function_values[function], sizeof(into->colours)) == 0))) {
		/* a vibrant layer drawn into a group with nothing in it: its coverage */
		GLint width = 1, height = 1;

		glActiveTexture(GL_TEXTURE0);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &height);
		glActiveTexture(GL_TEXTURE0 + e->unit);
		texmat[0] = 1.f / (GLfloat)(width > 0 ? width : 1);
		texmat[1] = 1.f / (GLfloat)(height > 0 ? height : 1);
		memcpy(matrix, e->matrix != NULL ? e->matrix : identity, sizeof(matrix));
		colours = function_values[function];
		cover = true;
	} else if (e->program != 0 && e->bound[0] != 0 && e->bound[0] != e->colour && (from = group_of(e, e->bound[0])) != NULL &&
	    from->state == GROUP_VIBRANT) {
		/* a group that holds a vibrant layer laid over something */
		bool laid = function == 1 || function == 3;    /* ("img", "cim": the picture as it is, by the colour) */

		if (function < 90 && !said[function]) {
			said[function] = 1;
			say("hakios-gl: a group that holds a vibrant layer is drawn with CoreAnimation's function %u (\"%s\"): %s\n",
			    function, census_name(function), laid ? "the layer over what is behind it" : "made what it would have been");
		}
		if (!laid || !group_uniform(e, "vertex_matrix", matrix, 16)) {
			group_flatten(e, e->bound[0], from);
			from = NULL;
		} else {
			if (!group_uniform(e, "texmat0", texmat, 4)) {
				texmat[0] = texmat[1] = 1;
			}
			colours = from->colours;
			cover = into != NULL && (into->state == GROUP_FRESH ||
			    (into->state == GROUP_VIBRANT && memcmp(into->colours, colours, sizeof(into->colours)) == 0));
		}
	}
	if (colours == NULL || !group_programs(e)) {
		/* not one of ours: what it reads is what CoreAnimation drew, and what it draws into is no longer a
		 * vibrant layer's coverage, nor empty */
		for (unsigned unit = 0; unit < 4 && e->groups != NULL; unit++) {
			group_read(e, e->bound[unit]);
		}
		if (into != NULL) {
			if (into->state == GROUP_VIBRANT) {
				group_flatten(e, e->colour, into);
			}
			into->state = GROUP_NONE;
		}
		return 0;
	}
	clear_now(e);
	if (cover) {
		glUseProgram(e->group_cover);
		glUniformMatrix4fv(e->group_cover_matrix, 1, 0, matrix);
		glUniform4fv(e->group_cover_texmat, 1, texmat);
		e->group_blend = glIsEnabled(GL_BLEND);
		glGetIntegerv(GL_BLEND_SRC_RGB, &e->group_blend_func[0]);
		glGetIntegerv(GL_BLEND_DST_RGB, &e->group_blend_func[1]);
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &e->group_blend_func[2]);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &e->group_blend_func[3]);
		glEnable(GL_BLEND);
		glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		if (into->state != GROUP_VIBRANT) {
			memcpy(into->colours, colours, sizeof(into->colours));
		}
		into->state = GROUP_VIBRANT;
		group_covered++;
	} else {
		glUseProgram(e->group_over);
		glUniformMatrix4fv(e->group_over_matrix, 1, 0, matrix);
		glUniform4fv(e->group_over_texmat, 1, texmat);
		glUniform4fv(e->group_over_colours, 5, colours);
		e->group_blend = glIsEnabled(GL_BLEND);
		glGetIntegerv(GL_BLEND_SRC_RGB, &e->group_blend_func[0]);
		glGetIntegerv(GL_BLEND_DST_RGB, &e->group_blend_func[1]);
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &e->group_blend_func[2]);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &e->group_blend_func[3]);
		glDisable(GL_BLEND);            /* (the program blends) */
		if (into != NULL) {
			if (into->state == GROUP_VIBRANT) {
				group_flatten(e, e->colour, into);
			}
			into->state = GROUP_NONE;
		}
		group_laid++;
	}
	for (GLuint i = 0; i < 3; i++) {
		glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
		if (!enabled[i]) {
			glEnableVertexAttribArray(i);
		}
	}
	return 1;
}

static void
group_draw_end(struct eagl *e, const GLint enabled[4])
{
	for (GLuint i = 0; i < 3; i++) {
		if (!enabled[i]) {
			glDisableVertexAttribArray(i);
		}
	}
	(e->group_blend ? glEnable : glDisable)(GL_BLEND);
	glBlendFuncSeparate((GLenum)e->group_blend_func[0], (GLenum)e->group_blend_func[1], (GLenum)e->group_blend_func[2],
	    (GLenum)e->group_blend_func[3]);
	glUseProgram(e->program);
}

static bool
plain_draw_begin(struct eagl *e, GLint enabled[4])
{
	static const GLfloat identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static uint8_t said[90];
	unsigned function = ca_context != NULL ? *(*(uint8_t **)((char *)ca_context + 0x10) + 0x10) : 90;      /* (90: not known yet) */
	GLint rows = 0;
	GLuint program;

	if (e->program == 0) {
		e->line.vrd += function == FUNCTION_VARIABLE_DOWNSAMPLE;
		e->line.vrb += function == FUNCTION_VARIABLE_BLUR;
	}

	if (e->unclear != 0 && reads_what_it_writes(e)) {
		e->unclear = 0;
	}
	clear_now(e);
	if (e->program != 0) {
		return false;
	}
	if (vblur_on && reads_what_it_writes(e) && function_given[FUNCTION_VARIABLE_DOWNSAMPLE] != 0) {
		static unsigned told;

		vblur_level(e, (int)function_values[FUNCTION_VARIABLE_DOWNSAMPLE][0]);
		census_draw(e, function, CENSUS_LEVEL);
		if (told++ < 8) {
			say("hakios-gl: a blur whose radius varies: level %d of texture %u made of level %d\n",
			    (int)function_values[FUNCTION_VARIABLE_DOWNSAMPLE][0] + 1, e->bound[0],
			    (int)function_values[FUNCTION_VARIABLE_DOWNSAMPLE][0]);
		}
		return false;
	}
	/*
	 * Nor is any other draw with no program that would read the very texture it draws into. The
	 * window server's snapshots end with one: function 61 ("edr", by its numbers the display's
	 * headroom, infinite: nothing to change) over the whole picture, with that picture as its
	 * texture. Drawn as the picture it is given, it read what the GPU had not yet written out of
	 * its own memory -- nothing -- and wrote that over everything: every launch image SpringBoard
	 * keeps came out black, and with it the zoom that opens an application the first time.
	 */
	if (!plain_draws || (plain_draws == 1 && e->bound[0] == 0) || reads_what_it_writes(e) ||
	    (e->colour != 0 && e->colour == e->bound[0])) {
		census_draw(e, function, CENSUS_NOT_DRAWN);
		return false;
	}
	if (function < 90 && !said[function]) {
		said[function] = 1;
		say("hakios-gl: a draw with no program is CoreAnimation's function %u (\"%s\")\n", function, census_name(function));
	}
	if ((int)function == trace_function && --trace_function_after == 0) {
		trace_function_met = 1;
	}
	e->blended = 0;
	if (e->bound[0] != 0 && plain_draws != 3 && function < 90 && ((function == FUNCTION_VIBRANT_MATRIX && fetch_offered) ||
	    function == FUNCTION_MATRIX_PREMULTIPLIED) && function_given[function] == 20) {
		bool vibrant = function == FUNCTION_VIBRANT_MATRIX;

		if (vibrant && e->vibrant == 0) {
			GLint good = 0;

			e->vibrant = plain_program(vibrant_fragment, "a colour matrix over what is behind");
			glGetProgramiv(e->vibrant, GL_LINK_STATUS, &good);
			e->no_vibrant = !good;                  /* (a library without the extension: Mesa's software one) */
			e->vibrant_matrix = glGetUniformLocation(e->vibrant, "vertex_matrix");
			e->vibrant_colours = glGetUniformLocation(e->vibrant, "colours");
		} else if (!vibrant && e->masking == 0) {
			e->masking = plain_program(masking_fragment, "a colour matrix over premultiplied pixels");
			e->masking_matrix = glGetUniformLocation(e->masking, "vertex_matrix");
			e->masking_colours = glGetUniformLocation(e->masking, "colours");
		}
		if (vibrant && e->no_vibrant) {
			census_draw(e, function, CENSUS_NOT_DRAWN);     /* better nothing than the mask as a picture */
			return false;
		}
		census_draw(e, function, vibrant ? CENSUS_VIBRANT : CENSUS_MASKING);
		program = vibrant ? e->vibrant : e->masking;
		glUseProgram(program);
		glUniformMatrix4fv(vibrant ? e->vibrant_matrix : e->masking_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
		glUniform4fv(vibrant ? e->vibrant_colours : e->masking_colours, 5, function_values[function]);
		if (vibrant && glIsEnabled(GL_BLEND)) {
			e->blended = 1;                 /* the program has blended already */
			glDisable(GL_BLEND);
		}
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
			if (!enabled[i]) {
				glEnableVertexAttribArray(i);
			}
		}
		return true;
	}
	if (vblur_on && e->bound[0] != 0 && e->bound[1] != 0 && function == FUNCTION_VARIABLE_BLUR && function_given[function] >= 2) {
		struct vblur_chain *chain = vblur_chain_of(e, e->bound[0], false);

		if (chain != NULL && chain->made > 0 && vblur_draw_begin(e, chain, enabled)) {
			census_draw(e, function, CENSUS_VBLUR);
			return true;
		}
	}
	if (e->bound[0] != 0 && plain_draws != 3 && function == FUNCTION_SHADOW_BLUR && function_given[function] == 8) {
		if (e->blur4 == 0) {
			e->blur4 = plain_program(blur4_fragment, "four samples around a point");
			e->blur4_matrix = glGetUniformLocation(e->blur4, "vertex_matrix");
			e->blur4_places = glGetUniformLocation(e->blur4, "places");
		}
		census_draw(e, function, CENSUS_BLUR4);
		glUseProgram(e->blur4);
		glUniformMatrix4fv(e->blur4_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
		glUniform2fv(e->blur4_places, 4, function_values[function]);
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
			if (!enabled[i]) {
				glEnableVertexAttribArray(i);
			}
		}
		return true;
	}
	if (e->bound[0] != 0 && plain_draws != 3 && function == FUNCTION_DOWNSAMPLE_8 && function_given[function] == 8) {
		if (e->box == 0) {
			e->box = plain_program(box_fragment, "eight times smaller, sixteen samples");
			e->box_matrix = glGetUniformLocation(e->box, "vertex_matrix");
			e->box_places = glGetUniformLocation(e->box, "places");
		}
		census_draw(e, function, CENSUS_BOX);
		glUseProgram(e->box);
		glUniformMatrix4fv(e->box_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
		glUniform2fv(e->box_places, 4, function_values[function]);
		for (GLuint i = 0; i < 3; i++) {
			glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
			if (!enabled[i]) {
				glEnableVertexAttribArray(i);
			}
		}
		return true;
	}
	if (e->bound[0] != 0 && e->bound[1] != 0) {
		glActiveTexture(GL_TEXTURE0 + 1);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &rows);
		glActiveTexture(GL_TEXTURE0 + e->unit);
	}
	if (rows == 1) {
		if (e->lookup == 0) {
			e->lookup = plain_program(table_fragment, "through a table");
			e->lookup_matrix = glGetUniformLocation(e->lookup, "vertex_matrix");
			glUseProgram(e->lookup);
			glUniform1i(glGetUniformLocation(e->lookup, "table"), 1);
		}
		program = e->lookup;
	} else {
		if (e->plain == 0) {
			e->plain = plain_program(plain_fragment, "as they are");
			e->plain_matrix = glGetUniformLocation(e->plain, "vertex_matrix");
			e->plain_textured = glGetUniformLocation(e->plain, "textured");
		}
		program = e->plain;
	}
	census_draw(e, function, rows == 1 ? CENSUS_TABLE : CENSUS_PLAIN);
	glUseProgram(program);
	glUniformMatrix4fv(program == e->plain ? e->plain_matrix : e->lookup_matrix, 1, 0, e->matrix != NULL ? e->matrix : identity);
	if (program == e->plain) {
		glUniform1f(e->plain_textured, e->bound[0] != 0 ? 1 : 0);
	}
	for (GLuint i = 0; i < 3; i++) {
		glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &enabled[i]);
		if (!enabled[i]) {
			glEnableVertexAttribArray(i);
		}
	}
	if (eagl_tracing || e->plain_said < 4) {
		const GLfloat *position = e->arrays[0].pointer, *where = e->arrays[2].pointer;

		e->plain_said++;
		say("hakios-gl: a draw with no program, into framebuffer %u: texture %u on the first unit%s; arrays %d %d %d; first "
		    "corner %g %g, texture coordinates %g %g\n", e->framebuffer, e->bound[0], rows == 1 ? ", a table on the second" : "",
		    enabled[0], enabled[1], enabled[2], position ? (double)position[0] : 0, position ? (double)position[1] : 0,
		    where ? (double)where[0] : 0, where ? (double)where[1] : 0);
	}
	return true;
}

static void
plain_draw_end(struct eagl *e, const GLint enabled[4])
{
	for (GLuint i = 0; i < 4; i++) {
		if (!enabled[i]) {
			glDisableVertexAttribArray(i);
		}
	}
	if (e->vblur_bound) {
		/* the textures of units 2 to 5 back as CoreAnimation had them */
		for (unsigned k = 2; k < 6; k++) {
			glActiveTexture(GL_TEXTURE0 + k);
			glBindTexture(GL_TEXTURE_2D, e->bound[k]);
		}
		glActiveTexture(GL_TEXTURE0 + e->unit);
		e->vblur_bound = false;
	}
	glUseProgram(0);
	if (e->blended) {
		glEnable(GL_BLEND);
		e->blended = 0;
	}
}

static void
my_glUseProgram(void *context, GLuint program)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x12c8);
	if (eagl_tracing) {
		eagl_trace("glUseProgram(%u)\n", program);
	}
	e->program = program;
	glUseProgram(program);
	EAGL_LEAVE(e, 0x12c8);
}

static void
my_glActiveTexture(void *context, GLenum unit)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0xab8);
	if (eagl_tracing) {
		eagl_trace("glActiveTexture(%#x)\n", unit);
	}
	e->unit = unit - 0x84c0;
	glActiveTexture(unit);
	EAGL_LEAVE(e, 0xab8);
}

static void
p1607_record_draw(struct eagl *e, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, uint32_t tris)
{
	if (!p1279_gl_on || e->draws == 0) {
		return;
	}
	uint64_t h = s9_p1607_fnv_init();
	h = s9_p1607_fnv_u32(h, (uint32_t)mode);
	h = s9_p1607_fnv_u32(h, (uint32_t)count);
	h = s9_p1607_fnv_u32(h, (uint32_t)e->program);
	struct image *tgt = (e->framebuffer != 0 && e->colour != 0 && e->image_count != 0) ?
	    image_of(e, e->colour) : NULL;
	h = s9_p1607_hash_render_target(h, (uint32_t)e->framebuffer, (uint32_t)e->colour,
	    tgt != NULL, tgt != NULL && tgt->target,
	    tgt != NULL ? IOSurfaceGetID(tgt->surface) : 0u,
	    tgt != NULL ? (uint32_t)tgt->width : 0u,
	    tgt != NULL ? (uint32_t)tgt->height : 0u,
	    tgt != NULL && tgt->invert);
	h = s9_p1607_fnv_u32(h, (uint32_t)e->unclear);
	if (e->unclear) {
		h = s9_p1607_fnv_u32(h, (uint32_t)e->unclear_boxed);
		h = s9_p1607_fnv_bytes(h, e->unclear_box, sizeof(e->unclear_box));
		h = s9_p1607_fnv_bytes(h, e->unclear_colour, sizeof(e->unclear_colour));
	}
	uint32_t tex0 = e->bound[0], sid0 = 0, pixfmt0 = 0, w0 = 0, h0 = 0;
	for (unsigned u = 0; u < 4; u++) {
		GLuint tex = e->bound[u];
		struct image *im = (tex != 0 && e->image_count != 0) ? image_of(e, tex) : NULL;
		uint32_t sid = im != NULL ? IOSurfaceGetID(im->surface) : 0u;
		h = s9_p1607_hash_bound_tex(h, (uint32_t)tex, im != NULL, sid,
		    im != NULL ? im->seed : 0u, im != NULL ? im->plane : 0u,
		    im != NULL ? (uint32_t)im->width : 0u,
		    im != NULL ? (uint32_t)im->height : 0u);
		if (u == 0 && im != NULL) {
			sid0 = sid;
			pixfmt0 = (uint32_t)IOSurfaceGetPixelFormat(im->surface);
			w0 = (uint32_t)im->width;
			h0 = (uint32_t)im->height;
		}
	}
	if (e->p1607_mat_valid) {
		h = s9_p1607_fnv_u32(h, e->p1607_mat_meta);
		h = s9_p1607_fnv_bytes(h, e->p1607_mat, sizeof(e->p1607_mat));
	}
	if (count > 0 && count <= 64 && first >= 0 &&
	    (indices == NULL || ((uintptr_t)indices >= 0x100000000ull &&
	    (type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_BYTE || type == 0x1405u)))) {
		GLsizei lim = count < 6 ? count : 6;
		for (unsigned a = 0; a < 3; a++) {
			const uint8_t *base = (const uint8_t *)e->arrays[a].pointer;
			GLint sz = e->arrays[a].size;
			GLenum atype = e->arrays[a].type;
			GLsizei stride = e->arrays[a].stride;
			if ((uintptr_t)base < 0x100000000ull || sz < 1 || sz > 4 || stride < 0 || stride > 256) {
				continue;
			}
			size_t comp = atype == GL_FLOAT ? 4u : atype == GL_HALF_FLOAT ? 2u : atype == GL_UNSIGNED_BYTE ? 1u : 0u;
			if (comp == 0u) {
				continue;
			}
			size_t step = stride ? (size_t)stride : (size_t)sz * comp;
			size_t vbytes = (size_t)sz * comp;
			for (GLsizei i = 0; i < lim; i++) {
				unsigned v = indices == NULL ? (unsigned)(first + i) :
				    type == GL_UNSIGNED_SHORT ? (unsigned)((const uint16_t *)indices)[i] :
				    type == GL_UNSIGNED_BYTE ? (unsigned)((const uint8_t *)indices)[i] :
				    ((const uint32_t *)indices)[i];
				if (v >= 256u) {
					break;
				}
				h = s9_p1607_fnv_bytes(h, base + (size_t)v * step, vbytes);
			}
		}
	}
	s9_p1607_note_draw(&e->p1607, e->draws - 1u, h, (uint32_t)e->program, (uint32_t)tex0, sid0, pixfmt0, w0, h0, tris);
}

static void
my_glUniformMatrix4fv(void *context, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x1368);
	if (eagl_tracing) {
		eagl_trace("glUniformMatrix4fv(%d, %d, %d, %p)\n", location, count, transpose, (const void *)value);
		eagl_trace_floats(value, 16);
	}
	e->matrix = value;
	if (p1279_gl_on && value != NULL && count >= 1) {
		memcpy(e->p1607_mat, value, sizeof(e->p1607_mat));
		e->p1607_mat_meta = ((uint32_t)(location & 0xffff) << 16) | ((uint32_t)(transpose ? 1u : 0u) << 8) | (uint32_t)(count & 0xff);
		e->p1607_mat_valid = 1u;
	}
	glUniformMatrix4fv(location, count, transpose, value);
	EAGL_LEAVE(e, 0x1368);
}

static void
my_glVertexAttribPointer(void *context, GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride,
    const void *pointer)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x1000);
	if (eagl_tracing) {
		eagl_trace("glVertexAttribPointer(%u, %d, %#x, %d, %d, %p)\n", index, size, type, normalized, stride, pointer);
	}
	if (index < 8) {
		e->arrays[index].pointer = pointer;
		e->arrays[index].stride = stride;
		e->arrays[index].size = size;
		e->arrays[index].type = type;
	}
	glVertexAttribPointer(index, size, type, normalized, stride, pointer);
	EAGL_LEAVE(e, 0x1000);
}

static void
my_glDrawArrays(void *context, GLenum mode, GLint first, GLsizei count)
{
	struct eagl *e = context;
	GLint enabled[4] = { 1, 1, 1, 1 };
	bool plain;

	EAGL_ENTER(e, 0x210);
    bool p14_sample=p1279_gl_on && ((e->p1279.p14_draw_serial++&15u)==0);
    uint64_t p14_begin=p14_sample?now_us():0,p14_native=0;
	drawing(e);
	count_spans(e, mode, count);
	unsigned tris7 = triangles_of(mode, count);
	e->draws++;
	e->triangles += tris7;
	p1607_record_draw(e, mode, first, count, 0, NULL, tris7);
	if (eagl_tracing) {
		eagl_trace("glDrawArrays(%#x, %d, %d)\n", mode, first, count);
		trace_draw(e, 0, NULL, first, count);
	}
	if (trace_placing) {
		trace_placed_draw(e, mode, 0, NULL, first, count);
	}
	if (skipping != 0 && skip_draw(e)) {
		/* glskip=N: nothing is drawn, so that what this program puts there can be seen missing */
	} else if (group_draw_begin(e, enabled)) {
        uint64_t start=p14_sample?now_us():0;
		glDrawArrays(mode, first, count);
        if(p14_sample)p14_native+=now_us()-start;
		group_draw_end(e, enabled);
	} else {
		plain = plain_draw_begin(e, enabled);
        uint64_t start=p14_sample?now_us():0;
		glDrawArrays(mode, first, count);
        if(p14_sample)p14_native+=now_us()-start;
		if (plain) {
			plain_draw_end(e, enabled);
		}
	}
	if (trace_listed) {
		trace_placed_look(e);
	}
	if(p14_sample){uint64_t total=now_us()-p14_begin;e->p1279.p14_arrays_n++;e->p1279.p14_arrays_native+=p14_native;e->p1279.p14_arrays_other+=total>=p14_native?total-p14_native:0;}
    EAGL_LEAVE(e, 0x210);
	if (eagl_tracing) {
		trace_pixels(e);
	}
}

static void
my_glDrawElements(void *context, GLenum mode, GLsizei count, GLenum type, const void *indices)
{
	struct eagl *e = context;
	GLint enabled[4] = { 1, 1, 1, 1 };
	bool plain;

	EAGL_ENTER(e, 0x220);
	bool draw_sample = (glpath_on || e->p122_mode_seen==3 || __atomic_load_n(&p67_mode_cached,__ATOMIC_RELAXED)) &&
	    (e->p122_mode_seen==3?s9_gl_diag_sample16_rotating(&e->diag.draw_serial):s9_gl_diag_sample16(&e->diag.draw_serial));
	uint64_t draw_began = draw_sample ? now_us() : 0, draw_native = 0;
	drawing(e);
	count_spans(e, mode, count);
	unsigned tris7 = triangles_of(mode, count);
	e->draws++;
	e->triangles += tris7;
	p1607_record_draw(e, mode, 0, count, type, indices, tris7);
	if (eagl_tracing) {
		eagl_trace("glDrawElements(%#x, %d, %#x, %p)\n", mode, count, type, indices);
		trace_draw(e, type, indices, 0, count);
	}
	if (trace_placing) {
		trace_placed_draw(e, mode, type, indices, 0, count);
	}
	if (skipping != 0 && skip_draw(e)) {
		/* glskip=N: see my_glDrawArrays */
	} else if (group_draw_begin(e, enabled)) {
		uint64_t native_began = draw_sample ? now_us() : 0;
		glDrawElements(mode, count, type, indices);
		if (draw_sample) { draw_native += now_us() - native_began; e->diag.draw_native_calls++; }
		group_draw_end(e, enabled);
	} else {
		plain = plain_draw_begin(e, enabled);
		uint64_t native_began = draw_sample ? now_us() : 0;
		glDrawElements(mode, count, type, indices);
		if (draw_sample) { draw_native += now_us() - native_began; e->diag.draw_native_calls++; }
		if (plain) {
			plain_draw_end(e, enabled);
		}
	}
	if (trace_listed) {
		trace_placed_look(e);
	}
	if (draw_sample) {
		uint64_t total = now_us() - draw_began;
		e->diag.draw_samples++;
		e->diag.draw_native_us += draw_native;
		e->diag.draw_other_us += total >= draw_native ? total - draw_native : 0;
        if(p1279_gl_on){e->p1279.p14_elements_n++;e->p1279.p14_elements_native+=draw_native;e->p1279.p14_elements_other+=total>=draw_native?total-draw_native:0;}
	}
	EAGL_LEAVE(e, 0x220);
	if (eagl_tracing) {
		trace_pixels(e);
	}
}

static void
my_glFinish(void *context)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x2d0);
	if (eagl_tracing) {
		eagl_trace("glFinish()\n");
	}
	clear_now(e);
	glFinish();
	frame_end(e, true, S9_P4_GL_FINISH);
	EAGL_LEAVE(e, 0x2d0);
}

static void
my_glFlush(void *context)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x2d8);
	if (eagl_tracing) {
		eagl_trace("glFlush()\n");
	}
	clear_now(e);
	if (!s9_p1608_should_defer_pre_blit_flush(eagl_is_panfrost(e), eagl_has_drawn_mirror(e))) {
		uint64_t began = now_us();
		glFlush();
		e->flushing += now_us() - began;
	}
	frame_end(e, false, S9_P4_GL_FLUSH);
	EAGL_LEAVE(e, 0x2d8);
}

/* APPLE_fence: wait for one object to be done with. Everything is done with after glFinish. */
static void
my_glFinishObjectAPPLE(void *context, GLenum object, GLint name)
{
	struct eagl *e = context;

	(void)object;
	(void)name;
	EAGL_ENTER(e, 0xeb8);
	clear_now(e);
	glFinish();
	frame_end(e, true, S9_P4_GL_FINISH_OBJECT);
	EAGL_LEAVE(e, 0xeb8);
}

static void
my_glDeleteTextures(void *context, GLsizei n, const GLuint *textures)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x1e0);
	clear_now(e);
	for (GLsizei i = 0; i < n; i++) {
		image_forget(e, textures[i]);
		vblur_forget(e, textures[i]);
		group_forget(e, textures[i]);
		if (textures[i] == e->colour) {
			e->colour = 0;          /* (a texture that is deleted leaves the framebuffer bound) */
		}
	}
	glDeleteTextures(n, textures);
	EAGL_LEAVE(e, 0x1e0);
}

static GLenum
my_glGetError(void *context)
{
    struct eagl *e=context;
    EAGL_ENTER(e,0x338);
    GLenum err=e->p12_saved_error;
    if(err)e->p12_saved_error=0;else err=glGetError();
    EAGL_LEAVE(e,0x338);
    return err;
}

static const GLubyte *
my_glGetString(void *context, GLenum name)
{
	struct eagl *e = context;
	const GLubyte *string;

	EAGL_ENTER(e, 0x3b0);
	/* 0x8a1e is no name of OpenGL ES's; Darwin's library answers it (the constructor of CA::OGL::GLESContext asks) */
	string = name == 0x8a1e ? (const GLubyte *)"" : glGetString(name);
	if (name == GL_EXTENSIONS && string != NULL && !fetch_offered) {
		static char without[8192];      /* (the list less that extension: see fetch_offered) */
		size_t used = 0;

		for (const char *word = (const char *)string; *word != 0;) {
			size_t length = strcspn(word, " ");

			if (strncmp(word, "GL_EXT_shader_framebuffer_fetch", 31) != 0 && used + length + 2 < sizeof(without)) {
				memcpy(without + used, word, length);
				used += length;
				without[used++] = ' ';
			}
			word += length + (word[length] == ' ');
		}
		without[used] = 0;
		string = (const GLubyte *)without;
	}
	/* The list of extensions is longer than a line of the log, and it was being cut at 900
	   characters -- which is where one looks to see whether the driver takes a compressed
	   texture of Darwin's kind (ASTC). In pieces, then, so that none of it is lost. */
	if (name == GL_EXTENSIONS && string != NULL) {
		size_t length = strlen((const char *)string);

		say("hakios-gl: asked for string %#x, %zu characters:\n", name, length);
		for (size_t at = 0; at < length; at += 700) {
			say("hakios-gl:  %.700s\n", (const char *)string + at);
		}
	} else {
		say("hakios-gl: asked for string %#x: %.900s\n", name, string ? (const char *)string : "(none)");
	}
	EAGL_LEAVE(e, 0x3b0);
	return string;
}

static void
my_glGetIntegerv(void *context, GLenum name, GLint *values)
{
	struct eagl *e = context;
	static unsigned said;

	EAGL_ENTER(e, 0x348);
	glGetIntegerv(name, values);
	if (said < 40) {
		said++;
		say("hakios-gl: asked for number %#x: %d\n", name, values[0]);
	}
	EAGL_LEAVE(e, 0x348);
}

static void
my_glTexImage2D(void *context, GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height, GLint border,
    GLenum format, GLenum type, const void *pixels)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x970);
	if (level == 0) {
		note_format(pixels ? "filled" : "empty", (GLenum)internal, format, type, width, height);
	}
	if (eagl_tracing) {
		eagl_trace("glTexImage2D(%#x, %d, %#x, %d, %d, %d, %#x, %#x, %p)\n", target, level, internal, width, height, border,
		    format, type, pixels);
		if (pixels != NULL && type == 0x140b && format == GL_RGBA) {            /* half floats: the first and the last pixel */
			const uint16_t *half = pixels;

			eagl_trace("    half floats: %#x %#x %#x %#x ... %#x %#x %#x %#x\n", half[0], half[1], half[2], half[3],
			    half[4 * (width - 1)], half[4 * (width - 1) + 1], half[4 * (width - 1) + 2], half[4 * (width - 1) + 3]);
		}
	}
	clear_now(e);
	if (target == GL_TEXTURE_2D && e->unit < 8) {
		group_forget(e, e->bound[e->unit]);
	}
	image_respecified(e, target, level);
	uint64_t began = slow_calls_us != 0 ? now_us() : 0;
	glTexImage2D(target, level, (GLint)internal_format((GLenum)internal, format), width, height, border, format, type, pixels);
	if (began != 0 && now_us() - began >= slow_calls_us) {
		/* (with glslow=US: which pictures take long to hand over) */
		say("tl: slow-tex %dx%d level %d format %#x type %#x%s %llu at %llu\n", width, height, level, format, type,
		    pixels ? "" : " (empty)", now_us() - began, began);
	}
	EAGL_LEAVE(e, 0x970);
}

/* An upload into part of a texture: a group with a vibrant layer in it is made what it would have been first. */
static void
my_glTexSubImage2D(void *context, GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format,
    GLenum type, const void *pixels)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x9a0);
	if (eagl_tracing) {
		eagl_trace("glTexSubImage2D(%#x, %d, %d, %d, %d, %d, %#x, %#x, %p)\n", target, level, x, y, width, height, format, type,
		    pixels);
	}
	clear_now(e);
	if (target == GL_TEXTURE_2D && e->unit < 8 && e->groups != NULL) {
		group_read(e, e->bound[e->unit]);
		group_forget(e, e->bound[e->unit]);
	}
	glTexSubImage2D(target, level, x, y, width, height, format, type, pixels);
	EAGL_LEAVE(e, 0x9a0);
}

/* A copy of what is drawn into a texture: both made what they would have been first (see group_draw_begin()). */
static void
my_glCopyTexSubImage2D(void *context, GLenum target, GLint level, GLint x0, GLint y0, GLint x, GLint y, GLsizei width,
    GLsizei height)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x1c8);
	if (eagl_tracing) {
		eagl_trace("glCopyTexSubImage2D(%#x, %d, %d, %d, %d, %d, %d, %d)\n", target, level, x0, y0, x, y, width, height);
	}
	clear_now(e);
	if (e->groups != NULL) {
		group_read(e, e->colour);
		if (target == GL_TEXTURE_2D && e->unit < 8) {
			group_read(e, e->bound[e->unit]);
			group_forget(e, e->bound[e->unit]);
		}
	}
	glCopyTexSubImage2D(target, level, x0, y0, x, y, width, height);
	EAGL_LEAVE(e, 0x1c8);
}

extern const void *_dyld_get_shared_cache_range(size_t *length);

/* Where the shared cache was built to be, before it was moved (as src/inject.c has it). */
#define CACHE_BASE 0x180000000UL

/* The callers of this call, as they would be in the cache as built: "ipsw a2s" names them. */
static void
say_callers(const char *what)
{
	uintptr_t callers[5], slide;
	const void *cache;
	size_t length = 0;
	char line[5 * 20 + 1] = "";
	size_t used = 0;

	cache = _dyld_get_shared_cache_range(&length);
	if (cache == NULL) {
		return;
	}
	slide = (uintptr_t)cache - CACHE_BASE;
	callers[0] = (uintptr_t)__builtin_return_address(0);
	callers[1] = (uintptr_t)__builtin_return_address(1);
	callers[2] = (uintptr_t)__builtin_return_address(2);
	callers[3] = (uintptr_t)__builtin_return_address(3);
	callers[4] = (uintptr_t)__builtin_return_address(4);
	for (unsigned i = 0; i < sizeof(callers) / sizeof(callers[0]); i++) {
		if (callers[i] < slide + CACHE_BASE || callers[i] >= slide + CACHE_BASE + length) {
			used += (size_t)snprintf(line + used, sizeof(line) - used, " (not the cache)");
			continue;
		}
		used += (size_t)snprintf(line + used, sizeof(line) - used, " %#lx", callers[i] - slide);
	}
	say("hakios-gl: %s, asked for by%s\n", what, line);
}

/*
 * A coarse look at a picture that arrives as ASTC 4x4, without asking the GPU for anything: a block
 * of it that holds one colour for all its sixteen pixels ("a void extent") carries that colour in
 * its last eight bytes, two bytes a channel, and an encoder writes those wherever the picture is
 * flat. Walking a grid of blocks and printing the top byte of red, green and blue of each therefore
 * shows the picture where it is flat and "??" where it is not -- enough to tell what the picture is.
 */
static void
astc_thumbnail(GLenum internal, GLsizei width, GLsizei height, GLsizei size, const void *data)
{
	const uint8_t *bytes = data;
	unsigned across, down, flat = 0, seen = 0;

	if (internal != 0x93b0 || data == NULL || width <= 0 || height <= 0) {
		return;                         /* only the four-by-four kind, and only with its bytes */
	}
	across = ((unsigned)width + 3) / 4;
	down = ((unsigned)height + 3) / 4;
	if ((size_t)size < (size_t)across * down * 16) {
		return;
	}
	for (unsigned row = 0; row < 16; row++) {
		char line[24 * 7 + 1] = "";
		size_t used = 0;
		unsigned by = down * row / 16;

		for (unsigned column = 0; column < 24; column++) {
			unsigned bx = across * column / 24;
			const uint8_t *block = bytes + 16 * ((size_t)by * across + bx);
			unsigned mode = block[0] | ((unsigned)block[1] << 8);

			seen++;
			if ((mode & 0x1ff) == 0x1fc) {
				flat++;
				used += (size_t)snprintf(line + used, sizeof(line) - used, " %02x%02x%02x",
				    block[9], block[11], block[13]);
			} else {
				used += (size_t)snprintf(line + used, sizeof(line) - used, " ......");
			}
		}
		say("hakios-gl: astc %u x %u, row %u:%s\n", across, down, by, line);
	}
	say("hakios-gl: astc %u x %u: %u of the %u blocks looked at hold one colour\n", across, down, flat, seen);
}

static void
my_glCompressedTexImage2D(void *context, GLenum target, GLint level, GLenum internal, GLsizei width, GLsizei height,
    GLint border, GLsizei size, const void *data)
{
	struct eagl *e = context;

	static unsigned told;

	EAGL_ENTER(e, 0xbe8);
	if (level == 0) {
		note_format("compressed", internal, 0, 0, width, height);
	}
	image_respecified(e, target, level);
	if (told < 40) {
		(void)glGetError();             /* so that what is left behind is this call's own */
	}
	glCompressedTexImage2D(target, level, internal, width, height, border, size, data);
	/*
	 * A format the driver has not got is refused here, and then the texture stays undefined and
	 * is read as whatever the driver leaves in it -- magenta, with some. The first of these are
	 * written down with what the call left behind, because the errors of every call are only
	 * asked for over the first six hundred frames (see eagl_leave) and the pictures of the
	 * switcher arrive long after that.
	 */
	if (told < 40) {
		GLenum error = glGetError();
		char head[3 * 32 + 1] = "";

		/*
		 * The first blocks, as bytes. A block of ASTC says in its first eleven bits how it is
		 * laid out, and whether it is one of the kinds that only a decoder with the HDR part of
		 * the extension can read -- the driver here has GL_KHR_texture_compression_astc_ldr and
		 * not the HDR one, and an LDR decoder hands back magenta for a block it cannot read.
		 */
		for (unsigned i = 0; data != NULL && i < 32 && (GLsizei)i < size; i++) {
			snprintf(head + 3 * i, 4, " %02x", ((const uint8_t *)data)[i]);
		}
		told++;
		say("hakios-gl: a compressed picture into texture %u: internal format %#x, %d x %d, "
		    "level %d, %d bytes%s, it begins%s\n", e->bound[e->unit], internal, width, height,
		    level, size, error == 0 ? "" : error == 0x500 ? " -- refused, no such format" : " -- refused",
		    head);
		astc_thumbnail(internal, width, height, size, data);
		say_callers("that compressed picture");
	}
	EAGL_LEAVE(e, 0xbe8);
}

static void
my_glBindFramebuffer(void *context, GLenum target, GLuint framebuffer)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x1508);
	if (eagl_tracing) {
		eagl_trace("glBindFramebuffer(%#x, %u)\n", target, framebuffer);
	}
	clear_now(e);                   /* (a clear put off is of what was drawn into until now) */
	glBindFramebuffer(target, framebuffer);
	if (target == GL_READ_FRAMEBUFFER) {
		EAGL_LEAVE(e, 0x1508);
		return;                 /* (not what is drawn into) */
	}
	/*
	 * What is drawn into from here on is asked of the library, not kept by the framebuffer's
	 * name: CoreAnimation makes a framebuffer for every frame and the names do not come back,
	 * so there is no end of them (a table of 4096 was past its end six minutes into a tour,
	 * and from then on no frame was known to have been drawn into anything, or waited for).
	 */
	e->framebuffer = framebuffer;
	e->colour = 0;
	if (framebuffer != 0) {
		GLint kind = 0, name = 0;

		glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &kind);
		if (kind == GL_TEXTURE) {
			glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
			    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
			e->colour = (GLuint)name;
		}
	}
	EAGL_LEAVE(e, 0x1508);
}

static void
my_glFramebufferTexture2D(void *context, GLenum target, GLenum attachment, GLenum to, GLuint texture, GLint level)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x1530);
	clear_now(e);
	if (attachment == GL_COLOR_ATTACHMENT0 && target != GL_READ_FRAMEBUFFER) {
		e->colour = texture;
	}
	if (eagl_tracing) {
		eagl_trace("glFramebufferTexture2D(%#x, %#x, %#x, %u, %d)\n", target, attachment, to, texture, level);
	}
	glFramebufferTexture2D(target, attachment, to, texture, level);
	EAGL_LEAVE(e, 0x1530);
}

static void
my_glDeleteFramebuffers(void *context, GLsizei n, const GLuint *framebuffers)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x1510);
	clear_now(e);
	for (GLsizei i = 0; i < n; i++) {
		if (framebuffers[i] == e->framebuffer) {
			e->framebuffer = e->colour = 0;
		}
	}
	glDeleteFramebuffers(n, framebuffers);
	EAGL_LEAVE(e, 0x1510);
}

/* A private entry of Darwin's library (CA::OGL::GLESContext::set_surface calls it); nobody else has it. */
static void
my_glFramebufferParameteriAPPLE(void *context, GLenum target, GLenum name, GLint value)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x2008);
	if (slot_calls[0x2008 / 8] <= 4) {
		say("hakios-gl: glFramebufferParameteriAPPLE(%#x, %#x, %d): nothing done\n", target, name, value);
	}
}

/* EXT_debug_marker: names for a debugger's list of calls. */
static void
my_glInsertEventMarkerEXT(void *context, GLsizei length, const GLchar *marker)
{
	(void)length;
	(void)marker;
	EAGL_ENTER(context, 0x1988);
}

static void
my_glPushGroupMarkerEXT(void *context, GLsizei length, const GLchar *marker)
{
	(void)length;
	(void)marker;
	EAGL_ENTER(context, 0x1990);
}

static void
my_glPopGroupMarkerEXT(void *context)
{
	EAGL_ENTER(context, 0x1998);
}

/*
 * CoreAnimation's shaders are in the first version of the shading language, with one thing of
 * Apple's own in them: sampler2DRect and texture2DRect(), a texture read at coordinates counted in
 * its pixels (what it shows of IOSurfaces is read so). The language has no such thing, and in
 * its first version no way to make one, since a shader cannot ask how big a texture is. In
 * version 3.00 it can. So every shader is handed on as a 3.00 one: the words of the first
 * version that 3.00 dropped are defined back, and texture2DRect() divides by textureSize().
 * (All of a program's shaders must be of one version, so all are treated alike.)
 */
/*
 * CoreAnimation's shaders say "lowp" and "mediump" for nearly everything, as shaders written for
 * Apple's GPUs do. On an Adreno mediump is a float of sixteen bits, eleven of them the number: a
 * place in a texture of 1024 rows worked out so is right to half a row, and the table CoreAnimation
 * looks a gradient's colours up in (32 x 1024, a cube of colour laid out flat; its fragment shader
 * with "c_st") then gives sixty-odd shades where it has thousands. The Weather widget's sky was
 * drawn in horizontal bands by that. Everything is computed in full precision instead (the two
 * words are defined away, in vertex shaders as well: a uniform must be the same in both).
 * Boot-arg glprecision=0: as the shaders say.
 */
static int full_precision = 1;
static const char all_highp[] =
    "#define lowp highp\n"
    "#define mediump highp\n";

static const char fragment_start[] =
    "#define varying in\n"
    "#define texture2D texture\n"
    "#define texture2DProj textureProj\n"
    "#define texture2DLod textureLod\n"
    "#define textureCube texture\n"
    "#define sampler2DRect sampler2D\n"
    "#define texture2DRect(s, c) texture(s, (c) / vec2(textureSize(s, 0)))\n"
    "highp vec4 hakios_data[1];\n"
    "#define gl_FragData hakios_data\n"
    "#define gl_FragColor hakios_data[0]\n";
/*
 * What a fragment shader of the first version writes to (gl_FragData), and with the extension a
 * GPU's driver offers and CoreAnimation then uses (EXT_shader_framebuffer_fetch) reads what is
 * there already from (gl_LastFragData), are in 3.00 one variable of the shader's own, declared
 * "out" or "inout". The shader's main() is given another name and called from one that reads
 * that variable before and writes it after.
 */
static const char fragment_plain[] =
    "layout(location = 0) out highp vec4 hakios_colour;\n"
    "#define main hakios_main\n"
    "#line 1\n";
static const char fragment_plain_end[] =
    "\n#undef main\n"
    "void main() { hakios_main(); hakios_colour = hakios_data[0]; }\n";
static const char fragment_fetch[] =
    "layout(location = 0) inout highp vec4 hakios_colour;\n"
    "highp vec4 hakios_last[1];\n"
    "#define gl_LastFragData hakios_last\n"
    "#define main hakios_main\n"
    "#line 1\n";
static const char fragment_fetch_end[] =
    "\n#undef main\n"
    "void main() { hakios_last[0] = hakios_colour; hakios_main(); hakios_colour = hakios_data[0]; }\n";
static const char vertex_start[] =
    "#define attribute in\n"
    "#define varying out\n"
    "#define texture2D texture\n"
    "#define texture2DLod textureLod\n"
    "#line 1\n";

static GLuint
my_glCreateShader(void *context, GLenum type)
{
	struct eagl *e = context;
	GLuint shader;

	EAGL_ENTER(e, 0x1298);
	shader = glCreateShader(type);
	e->fragment[shader % 256] = type == GL_FRAGMENT_SHADER;
	EAGL_LEAVE(e, 0x1298);
	return shader;
}

/*
 * CoreAnimation does not ask whether its shaders compiled. Here it is asked, and what the
 * compiler said is written down with the shader's text.
 */
static void
my_glShaderSource(void *context, GLuint shader, GLsizei count, const GLchar *const *strings, const GLint *lengths)
{
	struct eagl *e = context;
	bool fragment = e->fragment[shader % 256], fetch;
	const GLchar *parts[6] = { "#version 300 es\n", fragment ? fragment_start : vertex_start, "", NULL, "",
		                   full_precision ? all_highp : "" };
	size_t size = 1, extensions = 0;
	char *text, *line, *head;

	EAGL_ENTER(e, 0x12a0);
	for (GLsizei i = 0; i < count; i++) {
		size += lengths != NULL && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i]);
	}
	if ((text = calloc(1, 2 * size + 64)) == NULL) {
		glShaderSource(shader, count, strings, lengths);
		return;
	}
	for (GLsizei i = 0; i < count; i++) {
		strncat(text, strings[i], lengths != NULL && lengths[i] >= 0 ? (size_t)lengths[i] : strlen(strings[i]));
	}
	/* "#extension" lines must stay ahead of everything that is not the preprocessor's: they move to the top */
	head = text + size;
	strcpy(head, parts[0]);
	for (line = text; (line = strstr(line, "#extension")) != NULL; line += 2) {
		size_t length = strcspn(line, "\n");

		strncat(head, line, length);
		strcat(head, "\n");
		line[0] = line[1] = '/';
		extensions++;
	}
	parts[0] = head;
	parts[3] = text;
	if (fragment) {
		fetch = strstr(text, "gl_LastFragData") != NULL;
		parts[2] = fetch ? fragment_fetch : fragment_plain;
		parts[4] = fetch ? fragment_fetch_end : fragment_plain_end;
	}
	free((void *)e->sources[shader % 256]);
	e->sources[shader % 256] = text;
	glShaderSource(shader, 6, (const GLchar *const[6]){ parts[0], parts[5], parts[1], parts[2], parts[3], parts[4] }, NULL);
	EAGL_LEAVE(e, 0x12a0);
}

static void
say_long(const char *what, const char *text)
{
	say("hakios-gl: %s:\n", what);
	for (size_t at = 0, length = strlen(text); at < length; at += 900) {
		write(2, text + at, length - at < 900 ? length - at : 900);
	}
	say("\n");
}

static void
my_glCompileShader(void *context, GLuint shader)
{
	struct eagl *e = context;
	GLint good = 0;
	char said[1024] = "";

	EAGL_ENTER(e, 0x12a8);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &good);
	e->shaders++;
	if (!good) {
		glGetShaderInfoLog(shader, sizeof(said), NULL, said);
		say("hakios-gl: A SHADER DOES NOT COMPILE (shader %u): %s\n", shader, said);
		if (e->sources[shader % 256] != NULL) {
			say_long("its text", e->sources[shader % 256]);
		}
	} else if ((e->shaders <= 2 || all_shaders) && e->sources[shader % 256] != NULL) {
		say("hakios-gl: shader %u:\n", shader);
		say_long(all_shaders ? "a shader" : "the first shaders, for the record", e->sources[shader % 256]);
	}
	EAGL_LEAVE(e, 0x12a8);
}

static void
my_glLinkProgram(void *context, GLuint program)
{
	struct eagl *e = context;
	GLint good = 0;
	char said[1024] = "";

	EAGL_ENTER(e, 0x12c0);
	glLinkProgram(program);
	glGetProgramiv(program, GL_LINK_STATUS, &good);
	e->programs++;
	if (!good) {
		glGetProgramInfoLog(program, sizeof(said), NULL, said);
		say("hakios-gl: A PROGRAM DOES NOT LINK (program %u): %s\n", program, said);
	}
	EAGL_LEAVE(e, 0x12c0);
}

/* Darwin's library has one entry for deleting a program and deleting a shader. */
static void
my_glDeleteProgram(void *context, GLuint name)
{
	struct eagl *e = context;

	EAGL_ENTER(e, 0x1280);
	if (glIsProgram(name)) {
		glDeleteProgram(name);
	} else {
		glDeleteShader(name);
	}
	EAGL_LEAVE(e, 0x1280);
}

#define EAGL_GEN_TABLE
#include "eagl_gen.h"
#undef EAGL_GEN_TABLE

_Static_assert(EAGL_TABLE_SIZE <= SLOTS * 8, "the table has grown");

/* ---- EAGLContext ---------------------------------------------------------------------------------- */

static id
my_initWithAPI(id self, SEL selector, unsigned long api, id properties)
{
	struct eagl *e;
	unsigned place;

	(void)selector;
	(void)properties;
	for (place = 0; place < sizeof(contexts) / sizeof(contexts[0]) && contexts[place] != NULL; place++) {
	}
	if (api < 2 || api > 3 || place == sizeof(contexts) / sizeof(contexts[0]) || (e = calloc(1, sizeof(*e))) == NULL) {
		say("hakios-gl: no context of API %lu\n", api);
		return nil;
	}
	if ((e->gl = hakios_gl_create((int)api)) == NULL || !hakios_gl_make_current(e->gl)) {
		say("hakios-gl: %s gives no OpenGL ES %lu context\n", hakios_gl_library(), api);
		free(e);
		return nil;
	}
	current = e;
    e->p1279_native_unit=0; /* freshly created GL context starts at TEXTURE0 */
	e->object = self;
	e->api = api;
	e->table[0] = e;
	eagl_fill_table(e->table);
	contexts[place] = e;
	say("p12714-gl-context: pid=%d proc=%s ctx=%p api=%lu library=%s renderer=%s\n",getpid(),getprogname(),(void*)e,api,hakios_gl_library(),
        (const char*)glGetString(GL_RENDERER));
	say("hakios-gl: an OpenGL ES %lu context for CoreAnimation, by %s: %s; %s; shaders %s\n", api, hakios_gl_library(),
	    (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_RENDERER),
	    (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));
	return self;
}

static unsigned long
my_API(id self, SEL selector)
{
	struct eagl *e = context_of(self);

	(void)selector;
	return e ? e->api : 0;
}

/*
 * -[EAGLContext sharegroup]. CoreAnimation never asks for it, but CoreImage does: a CIContext made
 * over an EAGLContext goes +[CIContext contextWithEAGLContext:] -> internalContextWithEAGLContext:
 * -> CI::GLContext::GLContext -> wrapEAGLContextCreate -> -[EAGLContext sharegroup], and Darwin's own
 * accessor reads ivars of an EAGLContext that my_initWithAPI never filled in (it keeps its state in
 * `struct eagl` beside the object and does not call through to Apple's init). On the phone that
 * crashed in -[EAGLContext sharegroup]+4 touching address 0x8. Nothing here shares a context with
 * anybody, so the honest answer is none; what CoreImage then does is the next thing to find out.
 */
static id
my_sharegroup(id self, SEL selector)
{
	static int said;

	(void)self;
	(void)selector;
	if (!said) {
		said = 1;
		say("hakios-gl: -sharegroup asked for: none (nothing here shares a context)\n");
	}
	return nil;
}

static unsigned long
my_setParameter(id self, SEL selector, unsigned parameter, const int32_t *values)
{
	(void)self;
	(void)selector;
	say("hakios-gl: -setParameter:%#x to:%d: noted\n", parameter, values ? values[0] : 0);
	return 0;
}

static void *
my_getMacroContextPrivate(id self, SEL selector)
{
	struct eagl *e = context_of(self);

	(void)selector;
	return e ? e->table : NULL;
}

/* (the types are the method's own: the last three arrive on the stack, where sizes matter) */
static BOOL
my_texImageIOSurface(id self, SEL selector, IOSurfaceRef surface, unsigned long target, unsigned long internal,
    GLsizei width, GLsizei height, unsigned long format, unsigned long type, uint32_t plane, BOOL invert)
{
	static unsigned shown;
	struct eagl *e = context_of(self);
	struct image *image;
	GLint texture = 0;
	uint64_t began;

	(void)selector;
	if (e == NULL || surface == NULL) {
		return NO;
	}
	eagl_enter(e, 0);
	clear_now(e);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
	if (target != GL_TEXTURE_2D || texture == 0) {
		say("hakios-gl: -texImageIOSurface: target %#lx, texture %d: not done\n", target, texture);
		return NO;
	}
	if ((image = image_new(e, (GLuint)texture, surface)) == NULL) {
		/*
		 * No room in the table even after letting go of what could be (image_room()): the
		 * surface is copied into the texture once, as it is now, and not followed after. A
		 * texture left as it was made is incomplete and is read as opaque black.
		 */
		struct image once = {
			.texture = (GLuint)texture, .surface = surface, .to = (GLenum)target, .internal = (GLenum)internal,
			.format = (GLenum)format, .type = (GLenum)type, .plane = plane, .invert = invert, .width = width,
			.height = height, .alpha_first = false,
		};

		surface_to_texture(e, &once);
		e->image_counts.untracked++;
		eagl_leave(e, 0x970);
		return YES;
	}
	image->to = (GLenum)target;
	image->internal = (GLenum)internal;
	image->format = (GLenum)format;
	image->type = (GLenum)type;
	image->plane = plane;
	image->invert = invert;
	image->width = width;
	image->height = height;
	note_format(invert ? "IOSurface shown, inverted" : "IOSurface shown", image->internal, image->format, image->type, width,
	    height);
	if (shown++ < 24) {
		say("hakios-gl: -texImageIOSurface: surface %u ('%.4s' %zu x %zu, %zu planes) as texture %d: %d x %d, plane %u%s\n",
		    IOSurfaceGetID(surface), (const char *)&(uint32_t){ __builtin_bswap32(IOSurfaceGetPixelFormat(surface)) },
		    IOSurfaceGetWidth(surface), IOSurfaceGetHeight(surface), IOSurfaceGetPlaneCount(surface), texture, width,
		    height, plane, invert ? ", inverted" : "");
	}
	image->wrapped = IOSurfaceGetPixelFormat(surface) == 0;
	began = now_us();
	if (!surface_shared(e, image)) {
		surface_changed(e, image);              /* (what it adds up to now) */
		surface_to_texture(e, image);
	}
	e->attaching += now_us() - began;
	eagl_leave(e, 0x970);
	return YES;
}

/* (the "image" is the target, GL_TEXTURE_2D, and means the texture bound to it) */
static BOOL
my_attachImage(id self, SEL selector, unsigned long target, IOSurfaceRef surface, BOOL inverted)
{
	struct eagl *e = context_of(self);
	static unsigned attached;
	struct image *image;
	GLint texture = 0;
	uint32_t pixels;
	uint64_t began;

	(void)selector;
	if (e == NULL || surface == NULL) {
		return NO;
	}
	eagl_enter(e, 0);
	clear_now(e);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
	pixels = IOSurfaceGetPixelFormat(surface);
	if (target != GL_TEXTURE_2D || texture == 0 || (pixels != 'BGRA' && pixels != 0) ||
	    IOSurfaceGetBytesPerElement(surface) != 4 || IOSurfaceGetPlaneCount(surface) != 0) {
		say("hakios-gl: -attachImage: target %#lx, texture %d, an IOSurface of '%.4s': not done\n", target, texture,
		    (const char *)&(uint32_t){ __builtin_bswap32(pixels) });
		return NO;
	}
	if ((image = image_new(e, (GLuint)texture, surface)) == NULL) {
		/* (no room, as above: what the surface holds now, once, and nothing drawn reaches it) */
		struct image once = {
			.texture = (GLuint)texture, .surface = surface, .to = GL_TEXTURE_2D, .internal = GL_BGRA, .format = GL_BGRA,
			.type = GL_UNSIGNED_BYTE, .invert = inverted, .alpha_first = pixels == 0,
			.width = (GLsizei)IOSurfaceGetWidth(surface), .height = (GLsizei)IOSurfaceGetHeight(surface),
		};

		surface_to_texture(e, &once);
		e->image_counts.untracked++;
		say("hakios-gl: -attachImage: texture %d: no room to follow its IOSurface; copied once\n", texture);
		eagl_leave(e, 0x970);
		return YES;
	}
	image->target = true;
	image->to = GL_TEXTURE_2D;
	image->invert = inverted;
	image->width = (GLsizei)IOSurfaceGetWidth(surface);
	image->height = (GLsizei)IOSurfaceGetHeight(surface);
	image->internal = image->format = GL_BGRA;
	image->type = GL_UNSIGNED_BYTE;
	/*
	 * A surface with no pixel format is memory CoreAnimation has made a surface around: a
	 * picture to be shown, as an application has drawn it. Those that come this way are mostly
	 * the signs applications draw to be tinted -- black, so nothing but opacity -- and their
	 * memory is opacity first, then blue, green, red (seen: the first byte of every four is all
	 * there is in the black ones, and the one sign with colours in it, blue in the software
	 * renderer's picture, comes out orange if red is taken to follow the opacity). Read
	 * blue-first, like the surfaces that are drawn into, the black ones have no opacity at all
	 * and are not seen. Darwin's library has the order from the surface; here it is taken from
	 * there being no pixel format.
	 */
	image->wrapped = image->alpha_first = pixels == 0;
	note_format("IOSurface attached", GL_BGRA, GL_BGRA, GL_UNSIGNED_BYTE, image->width, image->height);
	/*
	 * What is attached is as often read as drawn into (a picture CoreAnimation has made a surface
	 * around, to be shown): a texture that is not the surface's memory starts with what the surface holds.
	 */
	began = now_us();
	if (surface_mirrored(e, image)) {
		if (!mirror_to_texture(e, image)) {
			surface_changed(e, image);
			surface_to_texture(e, image);
		}
	} else if (!surface_shared(e, image)) {
		surface_changed(e, image);              /* (what it adds up to now) */
		surface_to_texture(e, image);
	}
	e->attaching += now_us() - began;
	if (attached++ < 24) {
		say("hakios-gl: -attachImage: texture %d is IOSurface %u ('%.4s' %d x %d, %zu bytes a row)%s%s\n", texture,
		    IOSurfaceGetID(surface), (const char *)&(uint32_t){ __builtin_bswap32(pixels) }, image->width, image->height,
		    IOSurfaceGetBytesPerRow(surface), inverted ? ", drawn inverted" : "", image->shared ? ": its memory" :
		    image->mirror != 0 ? ": a texture, copied into its memory by the GPU" : ": a copy");
	}
	eagl_leave(e, 0x970);
	return YES;
}

static void
my_dealloc(id self, SEL selector)
{
	struct objc_super super = { self, class_getSuperclass(objc_getClass("EAGLContext")) };
	struct eagl *e = context_of(self);

	if (e != NULL) {
		say("hakios-gl: the context goes\n");
        if(e->p1543.gen && !e->p1543.closed){if(e->p1543.frame_live)e->p1543.partial++;p1543_gl_report(e,1);}
		summary(e);
		for (unsigned i = 0; i < sizeof(contexts) / sizeof(contexts[0]); i++) {
			if (contexts[i] == e) {
				contexts[i] = NULL;
			}
		}
		if (current == e) {
			hakios_gl_make_current(NULL);
			current = NULL;
		}
		hakios_gl_destroy(e->gl);
		for (unsigned i = 0; i < e->image_count; i++) {
			p11_shadow_release(&e->images[i]);
			CFRelease(e->images[i].surface);        /* (the textures, the mirrors among them, went with the library's context) */
		}
		free(e->images);
		free(e->image_index);
		free(e);
	}
	((void (*)(struct objc_super *, SEL))objc_msgSendSuper)(&super, selector);
}

/* Does the display's driver wait for the GPU before it shows a surface (iokit/Kernel/MiniIOMobileFramebuffer.cpp)? */
static bool
display_waits(void)
{
	io_service_t display = IOServiceGetMatchingService(0, IOServiceMatching("IOMobileFramebuffer"));
	CFTypeRef says;
	bool waits;

	if (display == 0) {
		return false;
	}
	says = IORegistryEntryCreateCFProperty(display, CFSTR("HakiosWaitsForGPU"), kCFAllocatorDefault, 0);
	waits = says == kCFBooleanTrue;
	if (says != NULL) {
		CFRelease(says);
	}
	IOObjectRelease(display);
	return waits;
}

__attribute__((constructor)) static void
install(void)
{
	static const struct {
		const char *name;
		IMP ours;
	} methods[] = {
		{ "initWithAPI:properties:", (IMP)my_initWithAPI },
		{ "API", (IMP)my_API },
		{ "sharegroup", (IMP)my_sharegroup },
		{ "setParameter:to:", (IMP)my_setParameter },
		{ "getMacroContextPrivate", (IMP)my_getMacroContextPrivate },
		{ "texImageIOSurface:target:internalFormat:width:height:format:type:plane:invert:", (IMP)my_texImageIOSurface },
		{ "attachImage:toCoreSurface:invertedRender:", (IMP)my_attachImage },
		{ "dealloc", (IMP)my_dealloc },
	};
	Class class = objc_getClass("EAGLContext");
	unsigned replaced = 0;
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	const char *argument;

	/* the kernel's boot-args are where a run is told things */
	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0) {
		if ((argument = strstr(arguments, "gltrace=")) != NULL) {
			trace_last = trace_first = (unsigned)strtoul(argument + 8, (char **)&argument, 10);
			if (*argument == '-') {
				trace_last = (unsigned)strtoul(argument + 1, NULL, 10);
			}
		}
		if ((argument = strstr(arguments, "gltrace_at=")) != NULL) {
			trace_at = now_us() + strtoull(argument + 11, NULL, 10) * 1000000;
		}
		if ((argument = strstr(arguments, "gltrace_draws=")) != NULL) {
			trace_draws = (unsigned)strtoul(argument + 14, NULL, 10);
		}
		if ((argument = strstr(arguments, "gltrace_function=")) != NULL) {
			trace_function = (int)strtoul(argument + 17, (char **)&argument, 10);
			trace_function_after = *argument == ',' ? (int)strtoul(argument + 1, NULL, 10) : 1;
		}
		if ((argument = strstr(arguments, "gltrace_frames=")) != NULL) {
			trace_frames = (unsigned)strtoul(argument + 15, NULL, 10);
		}
		trace_lit = strstr(arguments, "gltrace_lit=1") != NULL;
		trace_look = strstr(arguments, "gltrace_look=1") != NULL;
		trace_shaders = strstr(arguments, "gltrace_shaders=1") != NULL;
		function_numbers = strstr(arguments, "glnumbers=1") != NULL;
		trace_uniforms_on = strstr(arguments, "gltrace_uniforms=1") != NULL;
		if ((argument = strstr(arguments, "gltrace_corners=")) != NULL) {
			trace_corners = (GLsizei)strtol(argument + 16, NULL, 10);
		}
		fetch_offered = strstr(arguments, "glfetch=0") == NULL;
		group_vibrant_on = strstr(arguments, "glgroup=0") == NULL;
		if ((argument = strstr(arguments, "gltrace_place=")) != NULL) {
			char *end = (char *)argument + 14;

			for (unsigned i = 0; i < 4; i++) {
				trace_place[i] = strtof(end, &end);
				end += *end == ',';
			}
			trace_placed = 1;
		}
		all_shaders = strstr(arguments, "glshaders=1") != NULL;
		keep_checking = strstr(arguments, "glerrors=2") != NULL;
		check_errors = keep_checking || strstr(arguments, "glerrors=1") != NULL;
		if (check_errors) {
			setenv("GFX_ERRORS", "1", 1);   /* (the library's glGetError asks the host every time then) */
		}
		census_on = strstr(arguments, "glcensus=1") != NULL;
		frame_lines = strstr(arguments, "glframes=1") != NULL;
		glstage_on = strstr(arguments, "glstage=1") != NULL;
		glcost_on = s9_has_boot_flag(arguments, "glcost=1");
		p122_enabled = s9_has_boot_flag(arguments, "p122=1");
        p1279_gl_on=p122_enabled && s9_has_boot_flag(arguments,"p1279=1");
        p1543_wake_on=p1279_gl_on && s9_has_boot_flag(arguments,"w43=1");
        int integrated=0;size_t integrated_size=sizeof(integrated);
        p1569_mirror_on=s9_has_boot_flag(arguments,"c68=1");
        p1570_upload_on=p1569_mirror_on;
        p1567_mirror_on=(s9_has_boot_flag(arguments,"c67=1") || s9_has_boot_flag(arguments,"c68=1"));
        p1565_mirror_on=(s9_has_boot_flag(arguments,"c65=1") || (s9_has_boot_flag(arguments,"c66=1") || (s9_has_boot_flag(arguments,"c67=1") || s9_has_boot_flag(arguments,"c68=1"))));
        p1564_upload_on=s9_has_boot_flag(arguments,"c64=1") || (s9_has_boot_flag(arguments,"c65=1") || (s9_has_boot_flag(arguments,"c66=1") || (s9_has_boot_flag(arguments,"c67=1") || s9_has_boot_flag(arguments,"c68=1"))));
        p1562_route_on=s9_has_boot_flag(arguments,"c62=1") || s9_has_boot_flag(arguments,"c63=1") || s9_has_boot_flag(arguments,"c64=1") || (s9_has_boot_flag(arguments,"c65=1") || (s9_has_boot_flag(arguments,"c66=1") || (s9_has_boot_flag(arguments,"c67=1") || s9_has_boot_flag(arguments,"c68=1"))));
        p1552_render_on=s9_has_boot_flag(arguments,"c52=1") || s9_has_boot_flag(arguments,"c53=1") || s9_has_boot_flag(arguments,"c54=1") || s9_has_boot_flag(arguments,"c55=1") || s9_has_boot_flag(arguments,"c56=1") || s9_has_boot_flag(arguments,"c57=1") || s9_has_boot_flag(arguments,"c58=1") || s9_has_boot_flag(arguments,"c59=1") || s9_has_boot_flag(arguments,"c60=1") || s9_has_boot_flag(arguments,"c61=1") || s9_has_boot_flag(arguments,"c62=1") || s9_has_boot_flag(arguments,"c63=1") || s9_has_boot_flag(arguments,"c64=1") || (s9_has_boot_flag(arguments,"c65=1") || (s9_has_boot_flag(arguments,"c66=1") || (s9_has_boot_flag(arguments,"c67=1") || s9_has_boot_flag(arguments,"c68=1"))));
        p1551_render_on=s9_has_boot_flag(arguments,"c51=1") || p1552_render_on;
        p1550_render_on=p1279_gl_on && (s9_has_boot_flag(arguments,"c50=1") || p1551_render_on) &&
            sysctlbyname("kern.hakios.p1550_profile",&integrated,&integrated_size,NULL,0)==0 && integrated==1;
            p1552_render_on=p1552_render_on && p1550_render_on;
            p1564_upload_on=p1564_upload_on && p1552_render_on;
            p1565_mirror_on=p1565_mirror_on && p1564_upload_on;
        if(p1550_render_on)say("p1550-render: enabled=1 full_digest=1 no_new_sampling=1\n");
        if(p1550_render_on && p1551_render_on)say("p1551-render: exact original hash loop restored; duplicate query avoidance retained\n");
        if(p1543_wake_on)say("p1543-gl: enabled=1 scope=completed_frames\n");
		if(p122_enabled){
			/* Diagnostic mode0 is light regardless of old glstage/glcost.
			 * Keep p0hash/p0verify disabled in paired build: they are
			 * independent functional paths, never toggled by profiler. */
			glstage_on=glcost_on=0;
			say("p122-gl: boot_enabled=1 initial_mode=0 glstage=0 glcost=0 policy_writes=0\n");
		}
		p127542_g2_available=s9_has_boot_flag(arguments,"p12754=1");
		p1277_g2_available=p127542_g2_available && p122_enabled && (s9_has_boot_flag(arguments,"p1277_g2=1") || s9_has_boot_flag(arguments,"p1277=1"));
		g2_bind_on = s9_has_boot_flag(arguments, "g2_bind=1");
		if(p122_enabled && g2_bind_on){
			g2_bind_on=0;
			say("p123-gl: refused g2_bind=1 in diagnostic baseline; native calls retained\n");
		}
		g2_verify_on = s9_has_boot_flag(arguments, "g2_verify=1");
		g21_diag_on = p1279_gl_on || s9_has_boot_flag(arguments, "g21_diag=1");
		/* P12.3 tracks redundant-bind candidates in ALL profiles, never
		 * enables g2_bind_on. Keep observer overhead common to each A/B. */
		g2_track_on = g2_bind_on || g21_diag_on || p122_enabled;
		if(p122_enabled)say("p123-gl: shadow_bind=1 path_mode2=1 rotating_cpu_sample=1 native_skip=%d\n",g2_bind_on);
		glpath_on = s9_has_boot_flag(arguments, "glpath=1");
		glhash_on = s9_has_boot_flag(arguments, "glhash=1");
		p0hash_on = s9_has_boot_flag(arguments, "p0hash=1");
		p0verify_on = s9_has_boot_flag(arguments, "p0verify=1");
        if(p1279_gl_on){glpath_on=1;glhash_on=1;say("p1279-gl: independent sampled profile, per-unit binding, hash sysctl\n");}
		if (p0hash_on) say("hakios-gl-p0: enabled 4-lane full-byte IOSurface checksum, scalar verification=%d, no seed/refresh changes\n",p0verify_on);
		if(g21_diag_on) say("hakios-gl-g21: enabled; per-context texture bind reasons; g2_skip=%d\n",g2_bind_on);
		if(glpath_on || glhash_on) say("hakios-gl-path: enabled; bind+draw 1/16=%d hash 1/16=%d no GL changes\n",glpath_on,glhash_on);
		if (g2_bind_on) say("hakios-gl-g2: enabled; skip redundant GL_TEXTURE_2D native binds, preserve all IOSurface checks; verify=%d\n",g2_verify_on);
		if (glcost_on) say("hakios-gl-cost: enabled; CPU wall time per EAGL slot, 60-frame groups; no GL state changes\n");
		if (glstage_on) {
			say("hakios-gl-stage: enabled; 60 frames/bucket, mach uptime microseconds; no GL sync changes\n");
		}
		latency_lines = strstr(arguments, "touch_lat=1") != NULL;
		still_seldom = strstr(arguments, "glstill=0") == NULL;
		if ((argument = strstr(arguments, "glprof=")) != NULL) {
			prof_us = (unsigned)strtoul(argument + 7, NULL, 10);    /* (frame_begin() starts the profile: prof_main()) */
		}
		if ((argument = strstr(arguments, "glslow=")) != NULL) {
			slow_calls_us = strtoull(argument + 7, NULL, 10);
		}
		full_precision = strstr(arguments, "glprecision=0") == NULL;
		vblur_on = strstr(arguments, "vblur=0") != NULL ? 0 : strstr(arguments, "vblur=2") != NULL ? 2 : 1;
		if ((argument = strstr(arguments, "glplain=")) != NULL) {
			plain_draws = (int)strtoul(argument + 8, NULL, 10);
		}
		if ((argument = strstr(arguments, "glskip=")) != NULL) {
			const char *at = argument + 7;

			while (skipping < sizeof(skipped) / sizeof(skipped[0])) {
				skipped[skipping++] = (GLuint)strtoul(at, NULL, 10);
				if ((at = strchr(at, ',')) == NULL) {
					break;
				}
				at++;
			}
		}
		if ((argument = strstr(arguments, "glshow=")) != NULL) {
			if (strchr(argument + 7, 'x') != NULL && strchr(argument + 7, 'x') < argument + 7 + strcspn(argument + 7, " ")) {
				shown_wanted[0] = (GLint)strtol(argument + 7, NULL, 10);
				shown_wanted[1] = (GLint)strtol(strchr(argument + 7, 'x') + 1, NULL, 10);
				shown_texture = 1;              /* (that there is one to show at all) */
			} else {
				shown_texture = (GLuint)strtoul(argument + 7, NULL, 10);
			}
			if ((argument = strstr(arguments, "glshow_part=")) != NULL) {
				shown_part[0] = (GLint)strtol(argument + 12, NULL, 10);
				shown_part[1] = strchr(argument + 12, ',') != NULL ?
				    (GLint)strtol(strchr(argument + 12, ',') + 1, NULL, 10) : shown_part[0];
			}
			if ((argument = strstr(arguments, "glshow_zoom=")) != NULL) {
				shown_zoom = (GLint)strtol(argument + 12, NULL, 10);
				shown_zoom = shown_zoom < 1 ? 1 : shown_zoom;
			}
		}
		share_surfaces = strstr(arguments, "glcopy=1") == NULL;
		if ((argument = strstr(arguments, "glsurfaces=")) != NULL) {
			images_most = (unsigned)strtoul(argument + 11, NULL, 10);
			images_most = images_most < 16 ? 16 : images_most;
		}
		if ((argument = strstr(arguments, "glsurfaces_mb=")) != NULL) {
			image_bytes_most = strtoull(argument + 14, NULL, 10) << 20;
			image_bytes_most = image_bytes_most < (16ull << 20) ? 16ull << 20 : image_bytes_most;
		}
		blit_targets = strstr(arguments, "glblit=0") == NULL;
		sync_frames = strstr(arguments, "glsync=0") != NULL ? P1608_SYNC_OFF :
		    strstr(arguments, "glsync=1") != NULL ? P1608_SYNC_FORCE : P1608_SYNC_AUTO;
		pace_frames = strstr(arguments, "glpace=0") == NULL;
		if (strstr(arguments, "glwait=0") != NULL || (strstr(arguments, "glwait=1") == NULL && display_waits())) {
			wait_for_frames = 0;
		}
		say("hakios-gl: a frame is waited for %s\n", wait_for_frames ? "here, before it is handed to the display" :
		    "by the display's driver, not here");
		for (argument = arguments; (argument = strstr(argument, "glenv=")) != NULL; argument += 6) {
			char setting[128];
			size_t length = strcspn(argument + 6, " ");
			char *value;

			if (length < sizeof(setting)) {
				memcpy(setting, argument + 6, length);
				setting[length] = 0;
				if ((value = strchr(setting, '=')) != NULL) {
					*value = 0;
					setenv(setting, value + 1, 1);
					say("hakios-gl: in the environment: %s=%s\n", setting, value + 1);
				}
			}
		}
	}

	if (class == Nil) {
		say("hakios-gl: this program has no EAGLContext: nothing to do\n");
		return;
	}
	for (unsigned i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
		SEL selector = sel_registerName(methods[i].name);
		Method method = class_getInstanceMethod(class, selector);

		if (method == NULL) {
			say("hakios-gl: EAGLContext has no -%s\n", methods[i].name);
			continue;
		}
		say("hakios-gl: -[EAGLContext %s] (%s) replaced\n", methods[i].name, method_getTypeEncoding(method));
		if (method == class_getInstanceMethod(class_getSuperclass(class), selector)) {
			/* inherited: the class gets one of its own, the one it inherits is everybody's */
			class_addMethod(class, selector, methods[i].ours, method_getTypeEncoding(method));
		} else {
			method_setImplementation(method, methods[i].ours);
		}
		replaced++;
	}
	say("hakios-gl: %u of %zu methods of EAGLContext are ours; OpenGL ES by %s\n", replaced,
	    sizeof(methods) / sizeof(methods[0]), hakios_gl_library());
}
