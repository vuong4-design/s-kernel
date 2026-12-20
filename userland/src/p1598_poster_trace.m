/*
 * P1598 Userland 2C Poster Trace (narrowed, read-only observation):
 *   1. Triggering activity (SpringBoard SBPosterBoardUpdateManager -> PRSService
 *      -> PosterBoard PRSServer) with UUID+slide locked callsites, async block
 *      token propagation across performAfterFirstUnlockSinceBootUsingBlock: and
 *      completion blocks, and BSServiceConnection currentContext remoteProcess.
 *   2. Cache decision & 5-milestone PBFPosterSnapshotter lifecycle in PosterBoard
 *      with zero extra image/file reads and strict separation of states.
 *
 * Compiled with -fobjc-arc -lobjc ONLY (no Foundation framework link) and only
 * activates in SpringBoard / PosterBoard when p1590_revision==1590 and c68=1.
 */
#include <dlfcn.h>
#include <mach-o/loader.h>
#include <mach/mach_time.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <os/lock.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "p1598_trace_contract.h"

/* Locked iOS 16.5 (20F66) Mach-O LC_UUIDs (verified against dyld_shared_cache_arm64). */
static const uint8_t UUID_SPRINGBOARD[16] = {
    0xea,0x57,0x30,0x65,0xf5,0x65,0x38,0xab,0x9a,0xdf,0x96,0xf0,0x97,0xce,0x20,0xa5
};
static const uint8_t UUID_SBF[16] = {
    0xce,0xfa,0x8f,0xf5,0xf4,0x35,0x3a,0x1b,0x87,0x5b,0x37,0xda,0xfe,0x43,0x91,0xdd
};
static const uint8_t UUID_POSTERBOARD[16] = {
    0x9c,0x21,0x36,0xc2,0xe6,0x40,0x31,0xc9,0x8b,0x01,0xde,0xe1,0xa4,0xe3,0x92,0x6a
};
static const uint8_t UUID_PBS[16] = {
    0x6a,0x78,0xea,0x09,0xae,0x03,0x3d,0x59,0x97,0x06,0xe1,0xff,0x8f,0x70,0x14,0x0f
};
static const uint8_t UUID_BOARDSERVICES[16] = {
    0x6f,0xfd,0x24,0x2a,0x81,0xe0,0x3c,0x7a,0x92,0x7f,0x75,0x19,0xf9,0x19,0xee,0xe4
};
static const uint8_t UUID_BASEBOARD[16] = {
    0x79,0xd1,0x97,0x4b,0xb8,0xc4,0x32,0x91,0xa4,0x22,0xe4,0x5a,0x0c,0x29,0x7b,0x84
};
static const uint8_t UUID_COREFOUNDATION[16] = {
    0x14,0xb7,0x35,0x72,0xa1,0xbc,0x3c,0x77,0xa5,0x8a,0xa6,0x4a,0x28,0x66,0x3d,0x46
};

/* Verified slide-normalized return offsets inside SpringBoard+0x42b198 xpc_activity block. */
#define P1598_SB_CHECKIN_RET_OFF  0x42b1ccULL
#define P1598_SB_RUN_RET_OFF      0x42b1f0ULL

/*
 * Four ceilings under the original cap, leaving rooms for end-of-operation
 * witnesses even when high-rate detail has been suppressed.
 */
static os_unfair_lock g_budget_lock = OS_UNFAIR_LOCK_INIT;
static struct p1598_budget g_budget;
static mach_timebase_info_data_t g_tb = { 0, 0 };
static int g_pid = 0;
static uint32_t g_inited = 0;

static uint64_t
p1598_ticks_to_ns(uint64_t ticks)
{
    if (g_tb.denom == 0) {
        mach_timebase_info(&g_tb);
        if (g_tb.denom == 0) {
            g_tb.numer = 1;
            g_tb.denom = 1;
        }
    }
    return (ticks / g_tb.denom) * g_tb.numer + ((ticks % g_tb.denom) * g_tb.numer) / g_tb.denom;
}

static enum p1598_rank
p1598_rank_of(const char *tag, const char *fmt)
{
    if (!strcmp(tag, "p1598-init:") ||
        strstr(fmt, "side=srv op=recv") || strstr(fmt, "side=srv op=reply") ||
        strstr(fmt, "side=cli op=send") || strstr(fmt, "side=cli op=done") ||
        strstr(fmt, "op=ds_exec ") || strstr(fmt, "op=ds_done ") ||
        strstr(fmt, "op=ds_refresh_summary ")) return P1598_BOUNDARY;
    if (strstr(fmt, "milestone=FINISH_RETURN")) return P1598_SNAPSHOT_TERMINAL;
    if (strstr(fmt, "op=execute ") || strstr(fmt, "op=builder_return ") ||
        strstr(fmt, "op=enqueue ") ||
        strstr(fmt, "milestone=EXTENSION_LAUNCH_REQUESTED") ||
        strstr(fmt, "milestone=SCENE_OBSERVED") ||
        strstr(fmt, "milestone=RENDER_CALLBACK_RETURNED") ||
        strstr(fmt, "milestone=FINISH_ENTER") ||
        strstr(fmt, "milestone=CACHE_WRITE_RESULT")) return P1598_CAUSAL;
    return P1598_ROUTINE;
}

static bool
p1598_budget_take(uint64_t now_ticks, enum p1598_rank rank, uint32_t *bid_out,
                  uint32_t *bdrop_out, uint32_t *gdrop_out)
{
    uint64_t now_ns = p1598_ticks_to_ns(now_ticks);
    os_unfair_lock_lock(&g_budget_lock);
    bool allow = p1598_budget_step(&g_budget, now_ns, rank);
    *bid_out = g_budget.burst_id;
    *bdrop_out = g_budget.burst_dropped;
    *gdrop_out = g_budget.global_dropped;
    os_unfair_lock_unlock(&g_budget_lock);
    return allow;
}

static void p1598_emit(const char *tag, uint64_t at, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void
p1598_emit(const char *tag, uint64_t at, const char *fmt, ...)
{
    uint32_t bid = 0, bdrop = 0, gdrop = 0;
    if (!p1598_budget_take(at, p1598_rank_of(tag, fmt), &bid, &bdrop, &gdrop)) {
        return;
    }
    char buf[384];
    int n = snprintf(buf, sizeof(buf), "%s pid=%d at=%llu burst=%u trace_contract=%u ",
                     tag, g_pid, (unsigned long long)at, bid, P1598_TRACE_CONTRACT);
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
    va_end(ap);
    if (m < 0) {
        return;
    }
    size_t len = (size_t)n + (size_t)m;
    if (len >= sizeof(buf) - 36) {
        return; /* A truncated association row would be worse than no row. */
    }
    if (bdrop || gdrop) {
        int d = snprintf(buf + len, sizeof(buf) - len, " bdrop=%u gdrop=%u", bdrop, gdrop);
        if (d > 0 && len + (size_t)d < sizeof(buf) - 2) {
            len += (size_t)d;
        }
    }
    buf[len++] = '\n';
    (void)write(2, buf, len);
}

static void
p1598_sanitize(char *dst, size_t cap, const char *src)
{
    if (cap == 0) {
        return;
    }
    if (!src || !src[0]) {
        snprintf(dst, cap, "UNKNOWN");
        return;
    }
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[j++] = (c > 32 && c < 127 && c != '=' && c != ';') ? (char)c : '_';
    }
    dst[j] = '\0';
}

/* Pure raw-pointer ObjC getters (zero ARC retain/release interference). */
static SEL g_sel_utf8 = NULL;
static SEL g_sel_domain = NULL;
static SEL g_sel_code = NULL;
static SEL g_sel_pid = NULL;
static SEL g_sel_bundle_id = NULL;
static SEL g_sel_current_ctx = NULL;
static SEL g_sel_remote_proc = NULL;
static SEL g_sel_content_state = NULL;
static Class g_cls_bs_conn = Nil;
static Class g_cls_bs_proc = Nil;
static Class g_cls_nsstr = Nil;
static Class g_cls_nserr = Nil;
static Class g_cls_fbscene = Nil;
static bool g_nsstr_verified = false;
static bool g_nserr_verified = false;

typedef void (^p1598_void_blk_t)(void);
typedef void (^p1598_err_blk_t)(id err);
typedef void (^p1598_obj_err_blk_t)(id obj, id err);

static bool
p1598_is_kind_of(void *obj, Class base)
{
    if (!obj || !base) return false;
    Class cls = object_getClass((__bridge id)obj);
    for (unsigned depth = 0; cls && depth < 64; depth++, cls = class_getSuperclass(cls)) {
        if (cls == base) return true;
    }
    return false;
}

static void
p1598_nsstr_copy(char *dst, size_t cap, void *nsstr)
{
    if (!g_nsstr_verified || !g_sel_utf8 || !p1598_is_kind_of(nsstr, g_cls_nsstr)) {
        p1598_sanitize(dst, cap, NULL);
        return;
    }
    const char *s = ((const char *(*)(void *, SEL))objc_msgSend)(nsstr, g_sel_utf8);
    p1598_sanitize(dst, cap, s);
}

static void
p1598_nserr_extract(void *err, char *dom_out, size_t dom_cap, int64_t *code_out)
{
    if (!g_nserr_verified || !p1598_is_kind_of(err, g_cls_nserr)) {
        snprintf(dom_out, dom_cap, "%s", err ? "UNKNOWN_ERR_OBJECT" : "none");
        *code_out = 0;
        return;
    }
    void *dom = ((void *(*)(void *, SEL))objc_msgSend)(err, g_sel_domain);
    p1598_nsstr_copy(dom_out, dom_cap, dom);
    *code_out = ((int64_t (*)(void *, SEL))objc_msgSend)(err, g_sel_code);
}

/* Mach-O UUID + __TEXT range verification for fail-closed swizzling & callsite checks. */
static bool
p1598_image_info_for_addr(const void *addr, uint8_t uuid_out[16], uintptr_t *base_out, size_t *text_sz_out)
{
    Dl_info dli;
    memset(&dli, 0, sizeof(dli));
    if (!dladdr(addr, &dli) || !dli.dli_fbase) {
        return false;
    }
    const struct mach_header_64 *mh = (const struct mach_header_64 *)dli.dli_fbase;
    if (mh->magic != MH_MAGIC_64 || mh->ncmds > 2048 || mh->sizeofcmds > 1024 * 1024) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)(mh + 1);
    const uint8_t *end = p + mh->sizeofcmds;
    bool got_uuid = false;
    size_t tsz = 0;
    for (uint32_t i = 0; i < mh->ncmds && (size_t)(end - p) >= sizeof(struct load_command); i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmdsize < sizeof(*lc) || lc->cmdsize > (size_t)(end - p)) {
            return false;
        }
        if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(struct uuid_command)) {
            memcpy(uuid_out, ((const struct uuid_command *)lc)->uuid, 16);
            got_uuid = true;
        } else if (lc->cmd == LC_SEGMENT_64 && lc->cmdsize >= sizeof(struct segment_command_64)) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if (strncmp(seg->segname, "__TEXT", 16) == 0) {
                tsz = (size_t)seg->vmsize;
            }
        }
        p += lc->cmdsize;
    }
    if (!got_uuid || tsz == 0) {
        return false;
    }
    if (base_out) *base_out = (uintptr_t)mh;
    if (text_sz_out) *text_sz_out = tsz;
    return true;
}

static bool
p1598_verify_getter_abi(const char *cls_name, char kind, const char *sel_name,
                        const char *expected_enc, const uint8_t expected_uuid[16])
{
    Class cls = objc_getClass(cls_name);
    if (!cls) return false;
    SEL sel = sel_registerName(sel_name);
    Method m = (kind == '+') ? class_getClassMethod(cls, sel) : class_getInstanceMethod(cls, sel);
    if (!m) return false;
    const char *enc = method_getTypeEncoding(m);
    if (!enc || strcmp(enc, expected_enc) != 0) return false;
    if (expected_uuid) {
        IMP imp = method_getImplementation(m);
        uint8_t u[16];
        if (!imp || !p1598_image_info_for_addr((const void *)imp, u, NULL, NULL) ||
            memcmp(u, expected_uuid, 16) != 0) {
            return false;
        }
    }
    return true;
}

static bool
p1598_swizzle(const char *cls_name, char kind, const char *sel_name,
              const char *expected_enc, const uint8_t expected_uuid[16],
              IMP replacement, IMP *orig_out, uintptr_t *base_out, size_t *sz_out)
{
    Class cls = objc_getClass(cls_name);
    if (!cls) {
        p1598_emit("p1598-init:", mach_absolute_time(), "status=NO_CLASS cls=%s sel=%s", cls_name, sel_name);
        return false;
    }
    SEL sel = sel_registerName(sel_name);
    Method m = (kind == '+') ? class_getClassMethod(cls, sel) : class_getInstanceMethod(cls, sel);
    if (!m) {
        p1598_emit("p1598-init:", mach_absolute_time(), "status=NO_METHOD cls=%s sel=%s", cls_name, sel_name);
        return false;
    }
    const char *enc = method_getTypeEncoding(m);
    if (!enc || strcmp(enc, expected_enc) != 0) {
        p1598_emit("p1598-init:", mach_absolute_time(), "status=ABI_MISMATCH cls=%s sel=%s got=%s",
                   cls_name, sel_name, enc ? enc : "null");
        return false;
    }
    IMP orig = method_getImplementation(m);
    if (!orig) {
        return false;
    }
    uint8_t uuid[16];
    uintptr_t b = 0;
    size_t sz = 0;
    if (!p1598_image_info_for_addr((const void *)orig, uuid, &b, &sz)) {
        p1598_emit("p1598-init:", mach_absolute_time(), "status=NO_IMAGE cls=%s sel=%s", cls_name, sel_name);
        return false;
    }
    if (expected_uuid && memcmp(uuid, expected_uuid, 16) != 0) {
        p1598_emit("p1598-init:", mach_absolute_time(), "status=UUID_MISMATCH cls=%s sel=%s", cls_name, sel_name);
        return false;
    }
    /* class_getInstanceMethod can return a superclass's method. Never
     * replace an inherited implementation for all unrelated subclasses. */
    Class owner = kind == '+' ? object_getClass((id)cls) : cls;
    unsigned count = 0;
    Method *owned = class_copyMethodList(owner, &count);
    bool owns = false;
    for (unsigned i = 0; owned && i < count; i++) {
        if (owned[i] == m) { owns = true; break; }
    }
    free(owned);
    if (!owns) {
        p1598_emit("p1598-init:", mach_absolute_time(), "status=INHERITED_METHOD cls=%s sel=%s", cls_name, sel_name);
        return false;
    }
    if (base_out) *base_out = b;
    if (sz_out) *sz_out = sz;
    *orig_out = orig;
    method_setImplementation(m, replacement);
    return true;
}

/* ============================================================================
 * PART A: SpringBoard (SBPosterBoardUpdateManager + SBFMobileKeyBag + PRSService)
 * ============================================================================ */

static uintptr_t g_sb_base = 0;
static size_t g_sb_text_size = 0;
static bool g_sb_uuid_ok = false;

static IMP g_orig_sb_criteria = NULL;
static IMP g_orig_sb_execute = NULL;
static IMP g_orig_sb_app_changed = NULL;
static IMP g_orig_sb_will_begin = NULL;
static IMP g_orig_sb_did_finish = NULL;
static IMP g_orig_sbf_first_unlock = NULL;
static IMP g_orig_prs_cli_prewarm = NULL;
static IMP g_orig_prs_cli_overnight = NULL;
static IMP g_orig_prs_cli_fetch = NULL;

static uint32_t g_upd_seq = 0;
static uint32_t g_cli_seq = 0;

/* Synchronous-only TLS variables; async hops always carry captured tokens. */
static _Thread_local uint32_t tls_sb_in_app_change = 0;
static _Thread_local uint32_t tls_sb_exec_upd_seq = 0;
static _Thread_local uint32_t tls_sb_active_upd_seq = 0;

static void
p1598_sb_classify_ret(uintptr_t ret_addr, bool from_app_change, char *out, size_t cap)
{
    if (from_app_change) {
        snprintf(out, cap, "APP_CHANGE");
        return;
    }
    if (!g_sb_uuid_ok || g_sb_base == 0 || g_sb_text_size == 0) {
        snprintf(out, cap, "UNVERIFIED_UUID");
        return;
    }
    if (ret_addr < g_sb_base || ret_addr >= g_sb_base + g_sb_text_size) {
        snprintf(out, cap, "EXTERNAL_CALLSITE");
        return;
    }
    uint64_t rel = (uint64_t)(ret_addr - g_sb_base);
    if (rel == P1598_SB_RUN_RET_OFF) {
        snprintf(out, cap, "XPC_ACTIVITY_RUN");
    } else if (rel == P1598_SB_CHECKIN_RET_OFF) {
        snprintf(out, cap, "XPC_ACTIVITY_CHECK_IN");
    } else {
        snprintf(out, cap, "UNKNOWN_CALLSITE(+0x%llx)", (unsigned long long)rel);
    }
}

static void *
p1598_sb_criteria(void *self, SEL _cmd, int64_t update)
{
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    char src[40];
    p1598_sb_classify_ret(ra, false, src, sizeof(src));
    p1598_emit("p1598-act:", mach_absolute_time(),
               "side=sb op=criteria src=%s update=%lld", src, (long long)update);
    return ((void *(*)(void *, SEL, int64_t))g_orig_sb_criteria)(self, _cmd, update);
}

static void
p1598_sb_app_changed(void *self, SEL _cmd, void *note)
{
    uint32_t prev = tls_sb_in_app_change;
    tls_sb_in_app_change = 1;
    ((void (*)(void *, SEL, void *))g_orig_sb_app_changed)(self, _cmd, note);
    tls_sb_in_app_change = prev;
}

static void
p1598_sb_execute(void *self, SEL _cmd, int64_t update)
{
    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    char src[40];
    p1598_sb_classify_ret(ra, tls_sb_in_app_change != 0, src, sizeof(src));
    uint32_t seq = __atomic_add_fetch(&g_upd_seq, 1, __ATOMIC_RELAXED);
    p1598_emit("p1598-act:", mach_absolute_time(),
               "side=sb op=execute upd_seq=%u src=%s update=%lld", seq, src, (long long)update);
    uint32_t prev = tls_sb_exec_upd_seq;
    tls_sb_exec_upd_seq = seq;
    ((void (*)(void *, SEL, int64_t))g_orig_sb_execute)(self, _cmd, update);
    tls_sb_exec_upd_seq = prev;
}

static void
p1598_sbf_first_unlock(void *self, SEL _cmd, void *raw_block)
{
    uint32_t cap_upd = tls_sb_exec_upd_seq;
    if (cap_upd == 0 || !raw_block) {
        ((void (*)(void *, SEL, void *))g_orig_sbf_first_unlock)(self, _cmd, raw_block);
        return;
    }
    /* ARC retains orig_blk when captured inside wrap_blk and releases on dealloc. */
    p1598_void_blk_t orig_blk = (__bridge p1598_void_blk_t)raw_block;
    p1598_void_blk_t wrap_blk = ^{
        uint32_t prev = tls_sb_active_upd_seq;
        tls_sb_active_upd_seq = cap_upd;
        orig_blk();
        tls_sb_active_upd_seq = prev;
    };
    ((void (*)(void *, SEL, void *))g_orig_sbf_first_unlock)(self, _cmd, (__bridge void *)wrap_blk);
}

static void
p1598_sb_will_begin(void *self, SEL _cmd, int64_t update)
{
    uint32_t upd = tls_sb_active_upd_seq;
    p1598_emit("p1598-act:", mach_absolute_time(),
               "side=sb op=will_begin upd_seq=%u update=%lld", upd, (long long)update);
    ((void (*)(void *, SEL, int64_t))g_orig_sb_will_begin)(self, _cmd, update);
}

static void
p1598_sb_did_finish(void *self, SEL _cmd, int64_t update, void *err)
{
    char dom[48];
    int64_t code = 0;
    p1598_nserr_extract(err, dom, sizeof(dom), &code);
    p1598_emit("p1598-act:", mach_absolute_time(),
               "side=sb op=did_finish update=%lld err_dom=%s err_code=%lld",
               (long long)update, dom, (long long)code);
    ((void (*)(void *, SEL, int64_t, void *))g_orig_sb_did_finish)(self, _cmd, update, err);
}

static void
p1598_prs_cli_err_wrap(void *self, SEL _cmd, IMP orig_imp, const char *sel_tag, void *raw_comp)
{
    uint32_t cap_upd = tls_sb_active_upd_seq;
    uint32_t cap_cli = __atomic_add_fetch(&g_cli_seq, 1, __ATOMIC_RELAXED);
    p1598_emit("p1598-xpc:", mach_absolute_time(),
               "side=cli op=send cli_seq=%u upd_seq=%u sel=%s", cap_cli, cap_upd, sel_tag);
    if (!raw_comp) {
        ((void (*)(void *, SEL, void *))orig_imp)(self, _cmd, NULL);
        return;
    }
    p1598_err_blk_t orig_comp = (__bridge p1598_err_blk_t)raw_comp;
    p1598_err_blk_t wrap_comp = ^(id err) {
        char dom[48];
        int64_t code = 0;
        p1598_nserr_extract((__bridge void *)err, dom, sizeof(dom), &code);
        p1598_emit("p1598-xpc:", mach_absolute_time(),
                   "side=cli op=done cli_seq=%u upd_seq=%u sel=%s err_dom=%s err_code=%lld",
                   cap_cli, cap_upd, sel_tag, dom, (long long)code);
        orig_comp(err);
    };
    ((void (*)(void *, SEL, void *))orig_imp)(self, _cmd, (__bridge void *)wrap_comp);
}

static void
p1598_prs_cli_prewarm(void *self, SEL _cmd, void *comp)
{
    p1598_prs_cli_err_wrap(self, _cmd, g_orig_prs_cli_prewarm, "prewarmWithCompletion:", comp);
}

static void
p1598_prs_cli_overnight(void *self, SEL _cmd, void *comp)
{
    p1598_prs_cli_err_wrap(self, _cmd, g_orig_prs_cli_overnight, "overnightUpdateWithCompletion:", comp);
}

static void
p1598_prs_cli_fetch(void *self, SEL _cmd, void *req, void *raw_comp)
{
    uint32_t cap_upd = tls_sb_active_upd_seq;
    uint32_t cap_cli = __atomic_add_fetch(&g_cli_seq, 1, __ATOMIC_RELAXED);
    p1598_emit("p1598-xpc:", mach_absolute_time(),
               "side=cli op=send cli_seq=%u upd_seq=%u sel=fetchPosterSnapshotsWithRequest:completion:",
               cap_cli, cap_upd);
    if (!raw_comp) {
        ((void (*)(void *, SEL, void *, void *))g_orig_prs_cli_fetch)(self, _cmd, req, NULL);
        return;
    }
    p1598_obj_err_blk_t orig_comp = (__bridge p1598_obj_err_blk_t)raw_comp;
    p1598_obj_err_blk_t wrap_comp = ^(id resp, id err) {
        char dom[48];
        int64_t code = 0;
        p1598_nserr_extract((__bridge void *)err, dom, sizeof(dom), &code);
        p1598_emit("p1598-xpc:", mach_absolute_time(),
                   "side=cli op=done cli_seq=%u upd_seq=%u sel=fetchPosterSnapshotsWithRequest:completion: has_resp=%u err_dom=%s err_code=%lld",
                   cap_cli, cap_upd, resp ? 1u : 0u, dom, (long long)code);
        orig_comp(resp, err);
    };
    ((void (*)(void *, SEL, void *, void *))g_orig_prs_cli_fetch)(self, _cmd, req, (__bridge void *)wrap_comp);
}

/* ============================================================================
 * PART B: PosterBoard (PRSServer + Freshness + Cache Gate + 5-Milestone Snapshotter)
 * ============================================================================ */

static IMP g_orig_srv_prewarm = NULL;
static IMP g_orig_srv_overnight = NULL;
static IMP g_orig_srv_fetch = NULL;
static IMP g_orig_srv_refresh_desc = NULL;
static IMP g_orig_srv_refresh_snap = NULL;

static IMP g_orig_ds_exec_update = NULL;
static IMP g_orig_fresh_is_fresh = NULL;
static IMP g_orig_refresh_state_init = NULL;

static IMP g_orig_mgr_fulfilled = NULL;
static IMP g_orig_mgr_enqueue = NULL;
static IMP g_orig_mgr_build_snap = NULL;
static IMP g_orig_coord_exists = NULL;
static IMP g_orig_req_load_cache = NULL;
static IMP g_orig_url_reachable = NULL;
static IMP g_orig_res_fetch_img = NULL;

static IMP g_orig_snap_needs_boot = NULL;
static IMP g_orig_snap_disk_pop = NULL;
static IMP g_orig_snap_asset_pop = NULL;
static IMP g_orig_snap_main_start = NULL;
static IMP g_orig_snap_scene_state = NULL;
static IMP g_orig_snap_render_bg = NULL;
static IMP g_orig_snap_store_img = NULL;
static IMP g_orig_snap_finish = NULL;

static uint32_t g_srv_seq = 0;
static uint32_t g_ds_seq = 0;
static uint32_t g_req_seq = 0;
static uint32_t g_build_seq = 0;
static _Thread_local uint32_t tls_pb_srv_seq = 0;
struct p1598_ds_ctx;
static _Thread_local struct p1598_ds_ctx *tls_pb_ds = NULL;

static const char *
p1598_srv_assoc(uint32_t seq)
{
    return seq ? "SYNC_RECEIVER_CONTEXT" : "UNKNOWN";
}

static const char *
p1598_ds_assoc(uint32_t seq)
{
    return seq ? "SYNC_DATASTORE_CONTEXT" : "UNKNOWN";
}

static bool g_bs_ctx_verified = false;
static bool g_req_getters_verified = false;
static bool g_fb_content_verified = false;

static void
p1598_read_remote_sender(int *rpid_out, char *rbundle_out, size_t cap)
{
    *rpid_out = -1;
    snprintf(rbundle_out, cap, "UNKNOWN_SENDER");
    if (!g_bs_ctx_verified || !g_cls_bs_conn) {
        return;
    }
    void *ctx = ((void *(*)(Class, SEL))objc_msgSend)(g_cls_bs_conn, g_sel_current_ctx);
    if (!p1598_is_kind_of(ctx, g_cls_bs_conn)) return;
    void *rp = ((void *(*)(void *, SEL))objc_msgSend)(ctx, g_sel_remote_proc);
    if (!p1598_is_kind_of(rp, g_cls_bs_proc)) return;
    *rpid_out = ((int (*)(void *, SEL))objc_msgSend)(rp, g_sel_pid);
    void *bid = ((void *(*)(void *, SEL))objc_msgSend)(rp, g_sel_bundle_id);
    p1598_nsstr_copy(rbundle_out, cap, bid);
}

static void
p1598_srv_err_wrap(void *self, SEL _cmd, IMP orig_imp, const char *sel_tag, void *raw_comp)
{
    uint32_t cap_srv = __atomic_add_fetch(&g_srv_seq, 1, __ATOMIC_RELAXED);
    int rpid = -1;
    char rbundle[48];
    p1598_read_remote_sender(&rpid, rbundle, sizeof(rbundle));
    p1598_emit("p1598-xpc:", mach_absolute_time(),
               "side=srv op=recv srv_seq=%u remote_pid=%d remote=%s sel=%s",
               cap_srv, rpid, rbundle, sel_tag);
    /* This context is only the synchronous execution of the real receiver.
     * A later callback logs cap_srv but does not re-enter this TLS scope. */
    uint32_t saved_srv = tls_pb_srv_seq;
    tls_pb_srv_seq = cap_srv;
    if (!raw_comp) {
        ((void (*)(void *, SEL, void *))orig_imp)(self, _cmd, NULL);
    } else {
        p1598_err_blk_t orig_comp = (__bridge p1598_err_blk_t)raw_comp;
        p1598_err_blk_t wrap_comp = ^(id err) {
            char dom[48];
            int64_t code = 0;
            p1598_nserr_extract((__bridge void *)err, dom, sizeof(dom), &code);
            p1598_emit("p1598-xpc:", mach_absolute_time(),
                       "side=srv op=reply srv_seq=%u sel=%s err_dom=%s err_code=%lld",
                       cap_srv, sel_tag, dom, (long long)code);
            uint32_t ambient_srv = tls_pb_srv_seq;
            struct p1598_ds_ctx *ambient_ds = tls_pb_ds;
            tls_pb_srv_seq = 0;
            tls_pb_ds = NULL;
            orig_comp(err);
            tls_pb_ds = ambient_ds;
            tls_pb_srv_seq = ambient_srv;
        };
        ((void (*)(void *, SEL, void *))orig_imp)(self, _cmd, (__bridge void *)wrap_comp);
    }
    tls_pb_srv_seq = saved_srv;
}

static void
p1598_srv_prewarm(void *self, SEL _cmd, void *comp)
{
    p1598_srv_err_wrap(self, _cmd, g_orig_srv_prewarm, "prewarmWithCompletion:", comp);
}

static void
p1598_srv_overnight(void *self, SEL _cmd, void *comp)
{
    p1598_srv_err_wrap(self, _cmd, g_orig_srv_overnight, "overnightUpdateWithCompletion:", comp);
}

static void
p1598_srv_fetch(void *self, SEL _cmd, void *req, void *raw_comp)
{
    uint32_t cap_srv = __atomic_add_fetch(&g_srv_seq, 1, __ATOMIC_RELAXED);
    int rpid = -1;
    char rbundle[48];
    p1598_read_remote_sender(&rpid, rbundle, sizeof(rbundle));
    p1598_emit("p1598-xpc:", mach_absolute_time(),
               "side=srv op=recv srv_seq=%u remote_pid=%d remote=%s sel=fetchPosterSnapshotsWithRequest:completion:",
               cap_srv, rpid, rbundle);
    if (!raw_comp) {
        ((void (*)(void *, SEL, void *, void *))g_orig_srv_fetch)(self, _cmd, req, NULL);
        return;
    }
    p1598_obj_err_blk_t orig_comp = (__bridge p1598_obj_err_blk_t)raw_comp;
    p1598_obj_err_blk_t wrap_comp = ^(id resp, id err) {
        char dom[48];
        int64_t code = 0;
        p1598_nserr_extract((__bridge void *)err, dom, sizeof(dom), &code);
        p1598_emit("p1598-xpc:", mach_absolute_time(),
                   "side=srv op=reply srv_seq=%u sel=fetchPosterSnapshotsWithRequest:completion: has_resp=%u err_dom=%s err_code=%lld",
                   cap_srv, resp ? 1u : 0u, dom, (long long)code);
        orig_comp(resp, err);
    };
    ((void (*)(void *, SEL, void *, void *))g_orig_srv_fetch)(self, _cmd, req, (__bridge void *)wrap_comp);
}

static void
p1598_srv_refresh_desc(void *self, SEL _cmd, void *ext, void *info, void *raw_comp)
{
    uint32_t cap_srv = __atomic_add_fetch(&g_srv_seq, 1, __ATOMIC_RELAXED);
    int rpid = -1;
    char rbundle[48], ext_s[48];
    p1598_read_remote_sender(&rpid, rbundle, sizeof(rbundle));
    p1598_nsstr_copy(ext_s, sizeof(ext_s), ext);
    p1598_emit("p1598-xpc:", mach_absolute_time(),
               "side=srv op=recv srv_seq=%u remote_pid=%d remote=%s sel=refreshPosterDescriptorsForExtension:sessionInfo:completion: ext=%s",
               cap_srv, rpid, rbundle, ext_s);
    if (!raw_comp) {
        ((void (*)(void *, SEL, void *, void *, void *))g_orig_srv_refresh_desc)(self, _cmd, ext, info, NULL);
        return;
    }
    p1598_obj_err_blk_t orig_comp = (__bridge p1598_obj_err_blk_t)raw_comp;
    p1598_obj_err_blk_t wrap_comp = ^(id paths, id err) {
        char dom[48];
        int64_t code = 0;
        p1598_nserr_extract((__bridge void *)err, dom, sizeof(dom), &code);
        p1598_emit("p1598-xpc:", mach_absolute_time(),
                   "side=srv op=reply srv_seq=%u sel=refreshPosterDescriptorsForExtension:sessionInfo:completion: err_dom=%s err_code=%lld",
                   cap_srv, dom, (long long)code);
        orig_comp(paths, err);
    };
    ((void (*)(void *, SEL, void *, void *, void *))g_orig_srv_refresh_desc)(self, _cmd, ext, info, (__bridge void *)wrap_comp);
}

static void
p1598_srv_refresh_snap(void *self, SEL _cmd, void *uuid_obj, void *raw_comp)
{
    uint32_t cap_srv = __atomic_add_fetch(&g_srv_seq, 1, __ATOMIC_RELAXED);
    int rpid = -1;
    char rbundle[48];
    p1598_read_remote_sender(&rpid, rbundle, sizeof(rbundle));
    p1598_emit("p1598-xpc:", mach_absolute_time(),
               "side=srv op=recv srv_seq=%u remote_pid=%d remote=%s sel=refreshSnapshotForPosterConfigurationMatchUUID:completion:",
               cap_srv, rpid, rbundle);
    if (!raw_comp) {
        ((void (*)(void *, SEL, void *, void *))g_orig_srv_refresh_snap)(self, _cmd, uuid_obj, NULL);
        return;
    }
    p1598_err_blk_t orig_comp = (__bridge p1598_err_blk_t)raw_comp;
    p1598_err_blk_t wrap_comp = ^(id err) {
        char dom[48];
        int64_t code = 0;
        p1598_nserr_extract((__bridge void *)err, dom, sizeof(dom), &code);
        p1598_emit("p1598-xpc:", mach_absolute_time(),
                   "side=srv op=reply srv_seq=%u sel=refreshSnapshotForPosterConfigurationMatchUUID:completion: err_dom=%s err_code=%lld",
                   cap_srv, dom, (long long)code);
        orig_comp(err);
    };
    ((void (*)(void *, SEL, void *, void *))g_orig_srv_refresh_snap)(self, _cmd, uuid_obj, (__bridge void *)wrap_comp);
}

/* TLS points only at the synchronously executing datastore entry.
 * Only the explicitly wrapped completion block can carry these numeric IDs
 * beyond it. No inferred context is installed on that completion queue. */
struct p1598_ds_ctx {
    uint32_t ds_seq, srv_seq, refresh_yes, refresh_no, refresh_no_persistent;
    uint32_t refresh_strategy, refresh_other, fresh_yes, fresh_no;
};

static struct p1598_lineage
p1598_current_ds(void)
{
    struct p1598_lineage out = {0};
    if (tls_pb_ds) {
        out.ds_seq = tls_pb_ds->ds_seq;
        out.srv_seq = tls_pb_ds->srv_seq;
    }
    return out;
}

static void
p1598_ds_exec_update(void *self, SEL _cmd, void *reason_str, int64_t strategy,
                     uint64_t gallery_opts, int64_t power_reason, void *raw_comp)
{
    const uint32_t cap_ds = __atomic_add_fetch(&g_ds_seq, 1, __ATOMIC_RELAXED);
    const uint32_t cap_srv = tls_pb_srv_seq;
    struct p1598_ds_ctx ctx = {.ds_seq=cap_ds, .srv_seq=cap_srv};
    char rsn[40];
    p1598_nsstr_copy(rsn, sizeof(rsn), reason_str);
    p1598_emit("p1598-cache:", mach_absolute_time(),
               "op=ds_exec ds_seq=%u srv_seq=%u srv_assoc=%s reason=%s strategy=%lld gallery=%llu power=%lld",
               cap_ds, cap_srv, p1598_srv_assoc(cap_srv), rsn, (long long)strategy,
               (unsigned long long)gallery_opts, (long long)power_reason);

    struct p1598_ds_ctx *prev = tls_pb_ds;
    tls_pb_ds = &ctx;
    if (!raw_comp) {
        ((void (*)(void *, SEL, void *, int64_t, uint64_t, int64_t, void *))g_orig_ds_exec_update)(
            self, _cmd, reason_str, strategy, gallery_opts, power_reason, NULL);
    } else {
        p1598_err_blk_t orig_comp = (__bridge p1598_err_blk_t)raw_comp;
        p1598_err_blk_t wrap_comp = ^(id err) {
            char dom[48];
            int64_t code = 0;
            p1598_nserr_extract((__bridge void *)err, dom, sizeof(dom), &code);
            p1598_emit("p1598-cache:", mach_absolute_time(),
                       "op=ds_done ds_seq=%u srv_seq=%u srv_assoc=%s err_dom=%s err_code=%lld",
                       cap_ds, cap_srv, p1598_srv_assoc(cap_srv), dom, (long long)code);
            uint32_t ambient_srv = tls_pb_srv_seq;
            struct p1598_ds_ctx *ambient_ds = tls_pb_ds;
            tls_pb_srv_seq = 0;
            tls_pb_ds = NULL;
            orig_comp(err);
            tls_pb_ds = ambient_ds;
            tls_pb_srv_seq = ambient_srv;
        };
        ((void (*)(void *, SEL, void *, int64_t, uint64_t, int64_t, void *))g_orig_ds_exec_update)(
            self, _cmd, reason_str, strategy, gallery_opts, power_reason, (__bridge void *)wrap_comp);
    }
    tls_pb_ds = prev;
    p1598_emit("p1598-cache:", mach_absolute_time(),
               "op=ds_refresh_summary ds_seq=%u srv_seq=%u srv_assoc=%s refresh_yes=%u refresh_no=%u "
               "refresh_no_persistent=%u refresh_strategy=%u refresh_other=%u fresh_yes=%u fresh_no=%u scope=SYNC_CALL_ONLY",
               cap_ds, cap_srv, p1598_srv_assoc(cap_srv), ctx.refresh_yes, ctx.refresh_no,
               ctx.refresh_no_persistent, ctx.refresh_strategy, ctx.refresh_other, ctx.fresh_yes, ctx.fresh_no);
}

static uint8_t
p1598_fresh_is_fresh(void *self, SEL _cmd)
{
    uint8_t ret = ((uint8_t (*)(void *, SEL))g_orig_fresh_is_fresh)(self, _cmd);
    if (tls_pb_ds) {
        if (ret) tls_pb_ds->fresh_yes++;
        else tls_pb_ds->fresh_no++;
    }
    return ret;
}

static void *
p1598_refresh_state_init(void *self, SEL _cmd, uint8_t needs, void *reason)
{
    void *ret = ((void *(*)(void *, SEL, uint8_t, void *))g_orig_refresh_state_init)(self, _cmd, needs, reason);
    if (tls_pb_ds) {
        if (!needs) tls_pb_ds->refresh_no++;
        else {
            char rsn[48];
            p1598_nsstr_copy(rsn, sizeof(rsn), reason);
            tls_pb_ds->refresh_yes++;
            if (!strncmp(rsn, "No_persistent_identifier", 24)) tls_pb_ds->refresh_no_persistent++;
            else if (!strncmp(rsn, "refreshStrategy_is_PBFDescriptorRefreshStrategy", 46)) tls_pb_ds->refresh_strategy++;
            else tls_pb_ds->refresh_other++;
        }
    }
    return ret;
}

/* Cache decision gate (strictly synchronous TLS, zero extra image/disk reads). */
struct p1598_cache_tls {
    uint32_t in_fulfilled;
    uint32_t in_exists;
    uint32_t exists_calls;
    uint32_t exists_yes;
    const void *req_obj;
    uint8_t load_cache;
    uint32_t reach_obs;
    uint32_t reach_false;
    int64_t  reach_err_code;
    char     reach_err_dom[32];
    uint32_t fetch_obs;
    uint32_t fetch_fail;
    int64_t  fetch_err_code;
    char     fetch_err_dom[32];
};

static _Thread_local struct p1598_cache_tls tls_cache;

struct p1598_enqueue_ctx {
    const void *request; /* only inside the exact synchronous call */
    struct p1598_lineage ids;
    uint32_t fulfilled_seen, fulfilled_true, builder_entered, builder_nonnull;
};
static _Thread_local struct p1598_enqueue_ctx *tls_enqueue = NULL;

static struct p1598_enqueue_ctx *
p1598_same_enqueue(const void *req)
{
    return req && tls_enqueue && tls_enqueue->request == req ? tls_enqueue : NULL;
}

static struct p1598_lineage
p1598_enter_request(const struct p1598_enqueue_ctx *same)
{
    if (same) return same->ids;
    struct p1598_lineage ids = p1598_current_ds();
    ids.req_seq = __atomic_add_fetch(&g_req_seq, 1, __ATOMIC_RELAXED);
    return ids;
}

static const char *
p1598_req_assoc(const struct p1598_enqueue_ctx *same)
{
    return same ? "SYNC_ENQUEUE_REQUEST" : "STANDALONE_CALL";
}

struct p1598_snap_meta {
    uint32_t snap;
    struct p1598_snapshot_binding binding;
};
static struct p1598_snap_meta
p1598_snapshot_visit(void *self, const struct p1598_lineage *claim);

static const char *
p1598_snap_assoc(enum p1598_snapshot_assoc assoc)
{
    switch (assoc) {
    case P1598_SNAP_BUILDER: return "BUILDER_RETURN_OBJECT";
    case P1598_SNAP_CONFLICT: return "CONFLICT";
    default: return "UNKNOWN";
    }
}


static uint8_t
p1598_req_load_cache(void *self, SEL _cmd)
{
    uint8_t ret = ((uint8_t (*)(void *, SEL))g_orig_req_load_cache)(self, _cmd);
    if (tls_cache.in_fulfilled && tls_cache.req_obj == self) tls_cache.load_cache = ret ? 1 : 0;
    return ret;
}

static uint8_t
p1598_url_reachable(void *self, SEL _cmd, void **out_err)
{
    if (!tls_cache.in_exists) {
        return ((uint8_t (*)(void *, SEL, void **))g_orig_url_reachable)(self, _cmd, out_err);
    }
    uint8_t ok = ((uint8_t (*)(void *, SEL, void **))g_orig_url_reachable)(self, _cmd, out_err);
    tls_cache.reach_obs++;
    if (!ok) {
        tls_cache.reach_false++;
        /* Pass the caller's out-parameter through; the callee may leave it untouched. */
        snprintf(tls_cache.reach_err_dom, sizeof(tls_cache.reach_err_dom), "OUT_ERROR_UNOBSERVED");
    }
    return ok;
}

static void *
p1598_res_fetch_img(void *self, SEL _cmd, void **out_err)
{
    if (!tls_cache.in_exists) {
        return ((void *(*)(void *, SEL, void **))g_orig_res_fetch_img)(self, _cmd, out_err);
    }
    void *img = ((void *(*)(void *, SEL, void **))g_orig_res_fetch_img)(self, _cmd, out_err);
    tls_cache.fetch_obs++;
    if (!img) {
        tls_cache.fetch_fail++;
        snprintf(tls_cache.fetch_err_dom, sizeof(tls_cache.fetch_err_dom), "OUT_ERROR_UNOBSERVED");
    }
    return img;
}

static uint8_t
p1598_coord_exists(void *self, SEL _cmd, void *def, void *props)
{
    uint32_t prev = tls_cache.in_exists;
    if (tls_cache.in_fulfilled) {
        tls_cache.in_exists = 1;
    }
    uint8_t ret = ((uint8_t (*)(void *, SEL, void *, void *))g_orig_coord_exists)(self, _cmd, def, props);
    if (tls_cache.in_fulfilled) {
        tls_cache.exists_calls++;
        if (ret) tls_cache.exists_yes++;
    }
    tls_cache.in_exists = prev;
    return ret;
}

static uint8_t
p1598_mgr_fulfilled(void *self, SEL _cmd, void *req)
{
    struct p1598_enqueue_ctx *same = p1598_same_enqueue(req);
    struct p1598_lineage ids = p1598_enter_request(same);
    struct p1598_cache_tls saved = tls_cache;
    memset(&tls_cache, 0, sizeof(tls_cache));
    tls_cache.in_fulfilled = 1;
    tls_cache.req_obj = req;
    tls_cache.load_cache = 2; /* unknown unless this request's original getter was observed */
    snprintf(tls_cache.reach_err_dom, sizeof(tls_cache.reach_err_dom), "none");
    snprintf(tls_cache.fetch_err_dom, sizeof(tls_cache.fetch_err_dom), "none");

    uint8_t ret = ((uint8_t (*)(void *, SEL, void *))g_orig_mgr_fulfilled)(self, _cmd, req);

    const char *bucket = "UNKNOWN_STATE";
    const char *ed = "none";
    int64_t ec = 0;
    if (tls_cache.load_cache == 0) {
        bucket = "CACHE_DISABLED_BY_REQUEST";
    } else if (ret != 0) {
        bucket = "EXISTS_YES_NOT_PROVEN_USED";
    } else if (tls_cache.fetch_obs > 0 && tls_cache.fetch_fail > 0) {
        bucket = "IMAGE_FETCH_FAILED";
        ed = tls_cache.fetch_err_dom;
        ec = tls_cache.fetch_err_code;
    } else if (tls_cache.reach_obs > 0 && tls_cache.reach_false > 0) {
        bucket = "REACHABILITY_FALSE";
        ed = tls_cache.reach_err_dom;
        ec = tls_cache.reach_err_code;
    } else if (tls_cache.fetch_obs == 0) {
        bucket = "UNKNOWN_NO_FETCH";
    }

    p1598_emit("p1598-cache:", mach_absolute_time(),
               "op=fulfilled req_seq=%u ds_seq=%u srv_seq=%u req_assoc=%s ds_assoc=%s srv_assoc=%s "
               "lfc=%u ok=%u bucket=%s ex=%u/%u rerr=unknown reach=%u/%u fetch=%u/%u err_dom=%s err_code=%lld",
               ids.req_seq, ids.ds_seq, ids.srv_seq, p1598_req_assoc(same),
               p1598_ds_assoc(ids.ds_seq), p1598_srv_assoc(ids.srv_seq),
               (unsigned)tls_cache.load_cache, (unsigned)(ret != 0), bucket,
               tls_cache.exists_yes, tls_cache.exists_calls,
               tls_cache.reach_false, tls_cache.reach_obs,
               tls_cache.fetch_fail, tls_cache.fetch_obs, ed, (long long)ec);

    tls_cache = saved;
    if (same) {
        same->fulfilled_seen++;
        if (ret) same->fulfilled_true++;
    }
    return ret;
}

static void *
p1598_mgr_build_snap(void *self, SEL _cmd, void *req, uint64_t attempt)
{
    struct p1598_enqueue_ctx *same = p1598_same_enqueue(req);
    struct p1598_lineage ids = p1598_enter_request(same);
    uint32_t build_seq = __atomic_add_fetch(&g_build_seq, 1, __ATOMIC_RELAXED);
    if (same) same->builder_entered++;
    p1598_emit("p1598-cache:", mach_absolute_time(),
               "op=builder_enter build_seq=%u req_seq=%u ds_seq=%u srv_seq=%u req_assoc=%s ds_assoc=%s srv_assoc=%s",
               build_seq, ids.req_seq, ids.ds_seq, ids.srv_seq, p1598_req_assoc(same),
               p1598_ds_assoc(ids.ds_seq), p1598_srv_assoc(ids.srv_seq));
    void *ret = ((void *(*)(void *, SEL, void *, uint64_t))g_orig_mgr_build_snap)(self, _cmd, req, attempt);
    if (same && ret) same->builder_nonnull++;
    struct p1598_snap_meta meta = p1598_snapshot_visit(ret, req ? &ids : NULL);
    p1598_emit("p1598-cache:", mach_absolute_time(),
               "op=builder_return build_seq=%u req_seq=%u ds_seq=%u srv_seq=%u req_assoc=%s ds_assoc=%s srv_assoc=%s "
               "nonnull=%u snap=%u snap_assoc=%s",
               build_seq, ids.req_seq, ids.ds_seq, ids.srv_seq, p1598_req_assoc(same),
               p1598_ds_assoc(ids.ds_seq), p1598_srv_assoc(ids.srv_seq), ret ? 1u : 0u,
               meta.snap, req ? p1598_snap_assoc(meta.binding.assoc) : "UNKNOWN");
    return ret;
}

static void
p1598_mgr_enqueue(void *self, SEL _cmd, void *req, uint64_t prio, void *comp)
{
    struct p1598_enqueue_ctx ctx = {.request=req, .ids=p1598_enter_request(NULL)};
    struct p1598_enqueue_ctx *prev = tls_enqueue;
    tls_enqueue = &ctx;
    /* The block signature is unverified: pass the original pointer untouched. */
    ((void (*)(void *, SEL, void *, uint64_t, void *))g_orig_mgr_enqueue)(self, _cmd, req, prio, comp);
    tls_enqueue = prev;
    const char *outcome = ctx.builder_nonnull ? "BUILDER_RETURNED_OBJECT"
        : ctx.builder_entered ? "BUILDER_RETURNED_NIL"
        : ctx.fulfilled_true ? "FULFILLED_NO_BUILDER_OBSERVED" : "NO_BUILDER_OBSERVED";
    p1598_emit("p1598-cache:", mach_absolute_time(),
               "op=enqueue req_seq=%u ds_seq=%u srv_seq=%u req_assoc=%s ds_assoc=%s srv_assoc=%s "
               "prio=%llu fulfilled_seen=%u fulfilled_true=%u builder_entered=%u builder_nonnull=%u "
               "queue_commit=UNOBSERVED outcome=%s",
               ctx.ids.req_seq, ctx.ids.ds_seq, ctx.ids.srv_seq, p1598_req_assoc(req ? &ctx : NULL), p1598_ds_assoc(ctx.ids.ds_seq),
               p1598_srv_assoc(ctx.ids.srv_seq), (unsigned long long)prio, ctx.fulfilled_seen,
               ctx.fulfilled_true, ctx.builder_entered, ctx.builder_nonnull, outcome);
}

#define P1598_SNAP_SLOTS 128u
#define P1598_SNAP_RECLAIM_PROBES 8u
struct p1598_snap_slot {
    void *weak_location; /* maintained only by the sealed Objective-C runtime operations */
    uintptr_t address;
    bool pending;
    struct p1598_snap_meta meta;
};
static os_unfair_lock g_snap_lock = OS_UNFAIR_LOCK_INIT;
static struct p1598_snap_slot g_snap_map[P1598_SNAP_SLOTS];
static uint32_t g_snap_next_id = 0;
static uint32_t g_snap_probe_cursor = 0;
static uint32_t g_finish_seq = 0;
static _Thread_local uint32_t tls_finish_depth = 0;

static Class g_snap_cls;
static void *(*g_store_weak_or_nil)(void **, void *);
static void *(*g_load_weak_retained)(void **);
static void (*g_release_weak_load)(void *);

static void
p1598_prepare_snapshot_identity(void)
{
    Class cls = objc_getClass("PBFPosterSnapshotter");
    Class base = objc_getClass("NSObject");
    if (!cls || !base) return;
    /* Require the exact snapshotter class and default weak support. No
     * subclass or unknown weak-reference implementation is called here. */
    SEL allows = sel_registerName("allowsWeakReference");
    SEL retains = sel_registerName("retainWeakReference");
    Method base_allows = class_getInstanceMethod(base, allows);
    Method base_retains = class_getInstanceMethod(base, retains);
    if (!base_allows || !base_retains ||
        class_getInstanceMethod(cls, allows) != base_allows ||
        class_getInstanceMethod(cls, retains) != base_retains) return;
    g_store_weak_or_nil = (void *(*)(void **, void *))dlsym(RTLD_DEFAULT, "objc_storeWeakOrNil");
    g_load_weak_retained = (void *(*)(void **))dlsym(RTLD_DEFAULT, "objc_loadWeakRetained");
    g_release_weak_load = (void (*)(void *))dlsym(RTLD_DEFAULT, "objc_release");
    if (g_store_weak_or_nil && g_load_weak_retained && g_release_weak_load) g_snap_cls = cls;
}

static struct p1598_snap_meta
p1598_snapshot_visit(void *self, const struct p1598_lineage *claim)
{
    struct p1598_snap_meta result = {0};
    if (!self || !g_snap_cls || object_getClass((__bridge id)self) != g_snap_cls) return result;
    const uintptr_t raw = (uintptr_t)self;
    struct p1598_snap_slot *available = NULL, *target = NULL;
    void *hold[P1598_SNAP_RECLAIM_PROBES + 1u];
    uint32_t held = 0, probed = P1598_SNAP_SLOTS;

    os_unfair_lock_lock(&g_snap_lock);
    for (uint32_t i = 0; i < P1598_SNAP_SLOTS; i++) {
        struct p1598_snap_slot *slot = &g_snap_map[i];
        if (slot->address != raw) {
            if (!slot->address && !available) available = slot;
            continue;
        }
        if (slot->pending) goto unlock;
        probed = i;
        void *live = g_load_weak_retained(&slot->weak_location);
        if (live) hold[held++] = live;
        if (live == self) {
            if (claim) p1598_snapshot_bind(&slot->meta.binding, *claim);
            result = slot->meta;
            goto unlock;
        }
        if (!live) available = slot; /* reused address gets a new generation */
        else goto unlock;
        break;
    }
    if (!available) {
        for (uint32_t run = 0; run < P1598_SNAP_RECLAIM_PROBES; run++) {
            uint32_t i = g_snap_probe_cursor++ % P1598_SNAP_SLOTS;
            struct p1598_snap_slot *slot = &g_snap_map[i];
            if (i == probed || slot->pending) continue;
            void *live = g_load_weak_retained(&slot->weak_location);
            if (!live) {
                available = slot;
                break;
            }
            hold[held++] = live;
        }
    }
    if (available && g_snap_next_id < UINT32_MAX) {
        target = available;
        target->address = raw;
        target->pending = true;
        target->meta = (struct p1598_snap_meta){.snap=++g_snap_next_id};
    }
unlock:
    os_unfair_lock_unlock(&g_snap_lock);
    for (uint32_t i = 0; i < held; i++) g_release_weak_load(hold[i]);
    if (target) {
        bool registered = g_store_weak_or_nil(&target->weak_location, self) == self;
        os_unfair_lock_lock(&g_snap_lock);
        if (registered) {
            if (claim) p1598_snapshot_bind(&target->meta.binding, *claim);
            result = target->meta;
        } else {
            target->address = 0;
            target->meta = (struct p1598_snap_meta){0};
        }
        target->pending = false;
        os_unfair_lock_unlock(&g_snap_lock);
    }
    return result;
}

static uint8_t
p1598_snap_needs_boot(void *self, SEL _cmd)
{
    uint32_t snap = p1598_snapshot_visit(self, NULL).snap;
    uint8_t ret = ((uint8_t (*)(void *, SEL))g_orig_snap_needs_boot)(self, _cmd);
    p1598_emit("p1598-snap:", mach_absolute_time(),
               "milestone=BOOTUP_DECISION snap=%u val=%u scope=decision_only",
               snap, (unsigned)(ret != 0));
    return ret;
}

static uint8_t
p1598_snap_disk_pop(void *self, SEL _cmd)
{
    uint32_t snap = p1598_snapshot_visit(self, NULL).snap;
    uint8_t ret = ((uint8_t (*)(void *, SEL))g_orig_snap_disk_pop)(self, _cmd);
    p1598_emit("p1598-snap:", mach_absolute_time(),
               "milestone=DISK_POPULATE snap=%u ok=%u",
               snap, (unsigned)(ret != 0));
    return ret;
}

static uint8_t
p1598_snap_asset_pop(void *self, SEL _cmd)
{
    uint32_t snap = p1598_snapshot_visit(self, NULL).snap;
    uint8_t ret = ((uint8_t (*)(void *, SEL))g_orig_snap_asset_pop)(self, _cmd);
    p1598_emit("p1598-snap:", mach_absolute_time(),
               "milestone=ASSET_POPULATE snap=%u ok=%u",
               snap, (unsigned)(ret != 0));
    return ret;
}

static void
p1598_snap_main_start(void *self, SEL _cmd)
{
    uint32_t snap = p1598_snapshot_visit(self, NULL).snap;
    p1598_emit("p1598-snap:", mach_absolute_time(),
               "milestone=EXTENSION_LAUNCH_REQUESTED snap=%u",
               snap);
    ((void (*)(void *, SEL))g_orig_snap_main_start)(self, _cmd);
}

static void
p1598_snap_scene_state(void *self, SEL _cmd, void *scene)
{
    uint32_t snap = p1598_snapshot_visit(self, NULL).snap;
    int64_t cstate = -1;
    if (g_fb_content_verified && g_sel_content_state && p1598_is_kind_of(scene, g_cls_fbscene)) {
        cstate = ((int64_t (*)(void *, SEL))objc_msgSend)(scene, g_sel_content_state);
    }
    p1598_emit("p1598-snap:", mach_absolute_time(),
               "milestone=SCENE_OBSERVED snap=%u content_state=%lld",
               snap, (long long)cstate);
    ((void (*)(void *, SEL, void *))g_orig_snap_scene_state)(self, _cmd, scene);
}

static void
p1598_snap_render_bg(void *self, SEL _cmd, void *err)
{
    uint32_t snap = p1598_snapshot_visit(self, NULL).snap;
    char dom[48];
    int64_t code = 0;
    p1598_nserr_extract(err, dom, sizeof(dom), &code);
    ((void (*)(void *, SEL, void *))g_orig_snap_render_bg)(self, _cmd, err);
    p1598_emit("p1598-snap:", mach_absolute_time(),
               "milestone=RENDER_CALLBACK_RETURNED snap=%u err_dom=%s err_code=%lld",
               snap, dom, (long long)code);
}

static uint8_t
p1598_snap_store_img(void *self, SEL _cmd, void *img, void *def, void **out_err)
{
    uint32_t snap = p1598_snapshot_visit(self, NULL).snap;
    uint8_t ok = ((uint8_t (*)(void *, SEL, void *, void *, void **))g_orig_snap_store_img)(self, _cmd, img, def, out_err);
    p1598_emit("p1598-snap:", mach_absolute_time(),
                "milestone=CACHE_WRITE_RESULT snap=%u ok=%u err_dom=%s err_code=0",
                snap, (unsigned)(ok != 0), ok ? "none" : "OUT_ERROR_UNOBSERVED");
    return ok;
}

static void
p1598_snap_finish(void *self, SEL _cmd, void *err)
{
    const uint32_t snap = p1598_snapshot_visit(self, NULL).snap;
    const uint32_t finish_seq = __atomic_add_fetch(&g_finish_seq, 1, __ATOMIC_RELAXED);
    const uint32_t previous_depth = tls_finish_depth;
    const uint32_t depth = previous_depth + 1;
    char dom[48];
    int64_t code = 0;
    p1598_nserr_extract(err, dom, sizeof(dom), &code);
    p1598_emit("p1598-snap:", mach_absolute_time(),
               "milestone=FINISH_ENTER snap=%u finish_seq=%u finish_depth=%u err_dom=%s err_code=%lld",
               snap, finish_seq, depth, dom, (long long)code);
    tls_finish_depth = depth;
    ((void (*)(void *, SEL, void *))g_orig_snap_finish)(self, _cmd, err);
    tls_finish_depth = previous_depth;
    /* Return of this invocation only, not asynchronous render completion.
     * Do not touch self here or retire the object's ID inside a nested call. */
    p1598_emit("p1598-snap:", mach_absolute_time(),
               "milestone=FINISH_RETURN snap=%u finish_seq=%u finish_depth=%u", snap, finish_seq, depth);
}

/* ============================================================================
 * Entrypoint (called from inject_profiler.c when enabled() && !P1589_EMBEDDED)
 * ============================================================================ */

void p1598_poster_trace_init(void);
void
p1598_poster_trace_init(void)
{
    if (__atomic_exchange_n(&g_inited, 1, __ATOMIC_ACQ_REL)) {
        return;
    }
    const char *prog = getprogname();
    if (!prog) return;
    bool is_sb = (strcmp(prog, "SpringBoard") == 0);
    bool is_pb = (strcmp(prog, "PosterBoard") == 0);
    if (!is_sb && !is_pb) {
        return;
    }

    g_pid = getpid();
    mach_timebase_info(&g_tb);
    g_sel_utf8 = sel_registerName("UTF8String");
    g_sel_domain = sel_registerName("domain");
    g_sel_code = sel_registerName("code");
    g_sel_pid = sel_registerName("pid");
    g_sel_bundle_id = sel_registerName("bundleIdentifier");
    g_sel_current_ctx = sel_registerName("currentContext");
    g_sel_remote_proc = sel_registerName("remoteProcess");
    g_sel_content_state = sel_registerName("contentState");

    g_cls_nsstr = objc_getClass("NSString");
    g_cls_nserr = objc_getClass("NSError");
    g_nsstr_verified = p1598_verify_getter_abi("NSString", '-', "UTF8String", "r*16@0:8", NULL);
    g_nserr_verified =
        p1598_verify_getter_abi("NSError", '-', "domain", "@16@0:8", NULL) &&
        p1598_verify_getter_abi("NSError", '-', "code", "q16@0:8", NULL);

    unsigned hooked = 0;

    if (is_sb) {
        uintptr_t base = 0;
        size_t sz = 0;
        if (p1598_swizzle("SBPosterBoardUpdateManager", '-', "_criteriaForUpdate:", "@24@0:8q16",
                          UUID_SPRINGBOARD, (IMP)p1598_sb_criteria, &g_orig_sb_criteria, &base, &sz)) {
            g_sb_base = base; g_sb_text_size = sz; g_sb_uuid_ok = true; hooked++;
        }
        if (p1598_swizzle("SBPosterBoardUpdateManager", '-', "executeUpdate:", "v24@0:8q16",
                          UUID_SPRINGBOARD, (IMP)p1598_sb_execute, &g_orig_sb_execute, &base, &sz)) {
            g_sb_base = base; g_sb_text_size = sz; g_sb_uuid_ok = true; hooked++;
        }
        hooked += p1598_swizzle("SBPosterBoardUpdateManager", '-', "_noteApplicationsChanged:", "v24@0:8@16",
                                UUID_SPRINGBOARD, (IMP)p1598_sb_app_changed, &g_orig_sb_app_changed, NULL, NULL);
        hooked += p1598_swizzle("SBPosterBoardUpdateManager", '-', "_notifyWillBeginUpdate:", "v24@0:8q16",
                                UUID_SPRINGBOARD, (IMP)p1598_sb_will_begin, &g_orig_sb_will_begin, NULL, NULL);
        hooked += p1598_swizzle("SBPosterBoardUpdateManager", '-', "_notifyDidFinishUpdate:error:", "v32@0:8q16@24",
                                UUID_SPRINGBOARD, (IMP)p1598_sb_did_finish, &g_orig_sb_did_finish, NULL, NULL);
        hooked += p1598_swizzle("SBFMobileKeyBag", '-', "performAfterFirstUnlockSinceBootUsingBlock:", "v24@0:8@?16",
                                UUID_SBF, (IMP)p1598_sbf_first_unlock, &g_orig_sbf_first_unlock, NULL, NULL);
        hooked += p1598_swizzle("PRSService", '-', "prewarmWithCompletion:", "v24@0:8@?16",
                                UUID_PBS, (IMP)p1598_prs_cli_prewarm, &g_orig_prs_cli_prewarm, NULL, NULL);
        hooked += p1598_swizzle("PRSService", '-', "overnightUpdateWithCompletion:", "Vv24@0:8@?16",
                                UUID_PBS, (IMP)p1598_prs_cli_overnight, &g_orig_prs_cli_overnight, NULL, NULL);
        hooked += p1598_swizzle("PRSService", '-', "fetchPosterSnapshotsWithRequest:completion:", "v32@0:8@16@?24",
                                UUID_PBS, (IMP)p1598_prs_cli_fetch, &g_orig_prs_cli_fetch, NULL, NULL);
        p1598_emit("p1598-init:", mach_absolute_time(),
                   "proc=SpringBoard hooked=%u sb_uuid_ok=%u scope=userland_2c_narrow",
                   hooked, (unsigned)g_sb_uuid_ok);
    } else if (is_pb) {
        g_cls_bs_conn = objc_getClass("BSServiceConnection");
        g_cls_bs_proc = objc_getClass("BSProcessHandle");
        g_cls_fbscene = objc_getClass("FBScene");
        g_bs_ctx_verified =
            p1598_verify_getter_abi("BSServiceConnection", '+', "currentContext", "@16@0:8", UUID_BOARDSERVICES) &&
            p1598_verify_getter_abi("BSServiceConnection", '-', "remoteProcess", "@16@0:8", UUID_BOARDSERVICES) &&
            p1598_verify_getter_abi("BSProcessHandle", '-', "pid", "i16@0:8", UUID_BASEBOARD) &&
            p1598_verify_getter_abi("BSProcessHandle", '-', "bundleIdentifier", "@16@0:8", UUID_BASEBOARD);

        g_req_getters_verified = p1598_swizzle("PBFPosterSnapshotRequest", '-', "loadFromCacheIfAvailable",
                                      "B16@0:8", UUID_POSTERBOARD,
                                      (IMP)p1598_req_load_cache, &g_orig_req_load_cache, NULL, NULL);
        hooked += (unsigned)g_req_getters_verified;

        g_fb_content_verified = p1598_verify_getter_abi("FBScene", '-', "contentState", "q16@0:8", NULL);

        /* XPC receiver hooks */
        hooked += p1598_swizzle("PRSServer", '-', "prewarmWithCompletion:", "Vv24@0:8@?16",
                                UUID_PBS, (IMP)p1598_srv_prewarm, &g_orig_srv_prewarm, NULL, NULL);
        hooked += p1598_swizzle("PRSServer", '-', "overnightUpdateWithCompletion:", "Vv24@0:8@?16",
                                UUID_PBS, (IMP)p1598_srv_overnight, &g_orig_srv_overnight, NULL, NULL);
        hooked += p1598_swizzle("PRSServer", '-', "fetchPosterSnapshotsWithRequest:completion:", "Vv32@0:8@16@?24",
                                UUID_PBS, (IMP)p1598_srv_fetch, &g_orig_srv_fetch, NULL, NULL);
        hooked += p1598_swizzle("PRSServer", '-', "refreshPosterDescriptorsForExtension:sessionInfo:completion:", "Vv40@0:8@16@24@?32",
                                UUID_PBS, (IMP)p1598_srv_refresh_desc, &g_orig_srv_refresh_desc, NULL, NULL);
        hooked += p1598_swizzle("PRSServer", '-', "refreshSnapshotForPosterConfigurationMatchUUID:completion:", "Vv32@0:8@16@?24",
                                UUID_PBS, (IMP)p1598_srv_refresh_snap, &g_orig_srv_refresh_snap, NULL, NULL);

        /* Freshness gate hooks */
        hooked += p1598_swizzle("PBFPosterExtensionDataStore", '-',
                                "executeUpdate:refreshStrategy:galleryUpdateOptions:powerLogReason:completion:",
                                "v56@0:8@16q24Q32q40@?48", UUID_POSTERBOARD,
                                (IMP)p1598_ds_exec_update, &g_orig_ds_exec_update, NULL, NULL);
        hooked += p1598_swizzle("PBFDataFreshnessState", '-', "isFresh", "B16@0:8",
                                UUID_POSTERBOARD, (IMP)p1598_fresh_is_fresh, &g_orig_fresh_is_fresh, NULL, NULL);
        hooked += p1598_swizzle("PBFDataRefreshState", '-', "initWithNeedsRefresh:reason:", "@28@0:8B16@20",
                                UUID_POSTERBOARD, (IMP)p1598_refresh_state_init, &g_orig_refresh_state_init, NULL, NULL);

        /* Cache gate hooks (zero re-reads) */
        hooked += p1598_swizzle("PBFPosterSnapshotManager", '-', "isSnapshotRequestFulfilled:", "B24@0:8@16",
                                UUID_POSTERBOARD, (IMP)p1598_mgr_fulfilled, &g_orig_mgr_fulfilled, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotManager", '-',
                                "_enqueueSnapshotForRequestIfNeeded:relativePriority:completion:",
                                "v40@0:8@16Q24@?32", UUID_POSTERBOARD,
                                (IMP)p1598_mgr_enqueue, &g_orig_mgr_enqueue, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotManager", '-',
                                "_lock_buildSnapshotterForRequest:attemptNumber:",
                                "@32@0:8@16Q24", UUID_POSTERBOARD,
                                (IMP)p1598_mgr_build_snap, &g_orig_mgr_build_snap, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotCoordinator", '-',
                                "snapshotExistsForDefinition:configuredProperties:",
                                "B32@0:8@16@24", UUID_POSTERBOARD,
                                (IMP)p1598_coord_exists, &g_orig_coord_exists, NULL, NULL);
        hooked += p1598_swizzle("NSURL", '-', "checkResourceIsReachableAndReturnError:", "B24@0:8^@16",
                                UUID_COREFOUNDATION, (IMP)p1598_url_reachable, &g_orig_url_reachable, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotReservation", '-', "fetchImageWithError:", "@24@0:8o^@16",
                                UUID_POSTERBOARD, (IMP)p1598_res_fetch_img, &g_orig_res_fetch_img, NULL, NULL);

        p1598_prepare_snapshot_identity();
        /* Snapshotter lifecycle hooks; identity may remain unknown. */
        hooked += p1598_swizzle("PBFPosterSnapshotter", '-', "needsToBootupExtension", "B16@0:8",
                                UUID_POSTERBOARD, (IMP)p1598_snap_needs_boot, &g_orig_snap_needs_boot, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotter", '-', "_lock_populateSnapshotsFromDiskIfPossible", "B16@0:8",
                                UUID_POSTERBOARD, (IMP)p1598_snap_disk_pop, &g_orig_snap_disk_pop, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotter", '-', "_lock_populateSnapshotsFromAssetCatalogIfPossible", "B16@0:8",
                                UUID_POSTERBOARD, (IMP)p1598_snap_asset_pop, &g_orig_snap_asset_pop, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotter", '-', "_main_start", "v16@0:8",
                                UUID_POSTERBOARD, (IMP)p1598_snap_main_start, &g_orig_snap_main_start, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotter", '-', "sceneContentStateDidChange:", "v24@0:8@16",
                                UUID_POSTERBOARD, (IMP)p1598_snap_scene_state, &g_orig_snap_scene_state, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotter", '-', "_backgroundQueue_createSnapshotsUsingFetchedImagesWithError:", "v24@0:8@16",
                                UUID_POSTERBOARD, (IMP)p1598_snap_render_bg, &g_orig_snap_render_bg, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotter", '-', "_lock_storeImage:definition:error:", "B40@0:8@16@24o^@32",
                                UUID_POSTERBOARD, (IMP)p1598_snap_store_img, &g_orig_snap_store_img, NULL, NULL);
        hooked += p1598_swizzle("PBFPosterSnapshotter", '-', "_finishWithError:", "v24@0:8@16",
                                UUID_POSTERBOARD, (IMP)p1598_snap_finish, &g_orig_snap_finish, NULL, NULL);

        p1598_emit("p1598-init:", mach_absolute_time(),
                   "proc=PosterBoard hooked=%u bs_ctx=%u req_get=%u fb_cs=%u weak_identity=%u scope=userland_2c_narrow",
                   hooked, (unsigned)g_bs_ctx_verified, (unsigned)g_req_getters_verified,
                   (unsigned)g_fb_content_verified, g_snap_cls ? 1u : 0u);
    }
}
