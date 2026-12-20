/*
 * P1600 Option C: fix Apple iOS 16.5 (20F66) PosterBoard false-stale StaticDescriptors bug.
 *
 * In PosterBoard.framework (UUID 9c2136c2-e640-31c9-8b01-dee1a4e3926a),
 * -[PBFPosterExtensionStoreCoordinator determineRefreshStateWithContext:] (unslid 0x1c0a22108,
 * encoding "@24@0:8@16") checks static descriptors as follows:
 *   1. plistCount = [[[extension pr_posterExtensionInfoPlist] pbf_staticDescriptorIdentifiers] count]
 *   2. If plistCount == 0: storeCount = [[self staticDescriptorStoreCoordinatorsWithError:NULL] count]
 *      - If storeCount != 0: needsRefresh = YES ("data store mismatch ...")
 *      - If storeCount == 0: BUG at 0x1c0a222a0 jumps back to 0x1c0a221b0 and checks
 *        [self providerInfoObjectForKey:@"StaticPersistentIdentifier"], which is nil forever for
 *        extensions with 0 static descriptors, returning needsRefresh = YES
 *        ("No persistent identifier; an update is needed!").
 *
 * Pure C (NO -fobjc-arc, zero weak-ref helpers, zero ARC weak-ref helpers, -lobjc only).
 * Fail-closed against iOS 16.5 PosterBoard LC_UUID, exact unslid IMP 0x1c0a22108, method
 * ownership, and every selector ABI encoding. Runs strictly inside PosterBoard only.
 */
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach_time.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern const void *_dyld_get_shared_cache_range(size_t *length);
extern id objc_autorelease(id obj);

#define P1600_CACHE_BASE                    0x180000000UL
#define P1600_DETERMINE_REFRESH_UNSLID      0x1c0a22108UL
#define P1600_DETERMINE_REFRESH_ENCODING    "@24@0:8@16"
#define P1600_COMPONENT_STATIC              "PBFDataComponentStaticDescriptors"
#define P1600_STALE_REASON_NO_PID           "No persistent identifier; an update is needed!"
#define P1600_UP_TO_DATE_REASON             "Static descriptors are up to date!"
#define P1600_LOG_CAP                       64u

static const uint8_t P1600_UUID_POSTERBOARD[16] = {
    0x9c, 0x21, 0x36, 0xc2, 0xe6, 0x40, 0x31, 0xc9,
    0x8b, 0x01, 0xde, 0xe1, 0xa4, 0xe3, 0x92, 0x6a,
};

static id (*g_orig_determine_refresh)(id self, SEL _cmd, id context);
static Class g_cls_nsstring;
static Class g_cls_refresh_state;

static SEL g_sel_alloc;
static SEL g_sel_init_utf8;
static SEL g_sel_utf8;
static SEL g_sel_needs_refresh;
static SEL g_sel_refresh_reason;
static SEL g_sel_init_refresh_state;
static SEL g_sel_component;
static SEL g_sel_user_info;
static SEL g_sel_obj_for_key;
static SEL g_sel_ext_info_plist;
static SEL g_sel_static_desc_ids;
static SEL g_sel_static_store_coords;
static SEL g_sel_count;

static dispatch_once_t g_strings_once;
static id g_key_extension;
static id g_reason_up_to_date;

static unsigned g_p1600_init;
static unsigned g_p1600_fixed_count;

static void
p1600_log(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
        (void)write(2, buf, len);
    }
}

static bool
p1600_addr_uuid(const void *addr, uint8_t out_uuid[16])
{
    Dl_info info;
    memset(&info, 0, sizeof(info));
    if (!dladdr(addr, &info) || !info.dli_fbase) {
        return false;
    }
    const struct mach_header_64 *mh = (const struct mach_header_64 *)info.dli_fbase;
    if (mh->magic != MH_MAGIC_64) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)(mh + 1);
    const uint8_t *end = p + mh->sizeofcmds;
    for (uint32_t i = 0; i < mh->ncmds && p + sizeof(struct load_command) <= end; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmdsize < sizeof(struct load_command) || p + lc->cmdsize > end) {
            return false;
        }
        if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(struct uuid_command)) {
            const struct uuid_command *uc = (const struct uuid_command *)p;
            memcpy(out_uuid, uc->uuid, 16);
            return true;
        }
        p += lc->cmdsize;
    }
    return false;
}

static bool
p1600_verify_method(const char *cls_name, char kind, const char *sel_name, const char *expected_enc)
{
    Class cls = objc_getClass(cls_name);
    if (!cls) {
        return false;
    }
    SEL sel = sel_registerName(sel_name);
    Method m = (kind == '+') ? class_getClassMethod(cls, sel) : class_getInstanceMethod(cls, sel);
    if (!m) {
        return false;
    }
    const char *enc = method_getTypeEncoding(m);
    return enc != NULL && strcmp(enc, expected_enc) == 0;
}

static bool
p1600_responds(id obj, SEL sel)
{
    if (!obj) {
        return false;
    }
    Class c = object_getClass(obj);
    return c != NULL && class_respondsToSelector(c, sel);
}

static const char *
p1600_nsstr_utf8(id obj)
{
    if (!p1600_responds(obj, g_sel_utf8)) {
        return NULL;
    }
    return ((const char *(*)(id, SEL))objc_msgSend)(obj, g_sel_utf8);
}

static void
p1600_init_immortal_strings(void *ctx)
{
    (void)ctx;
    id k_alloc = ((id (*)(id, SEL))objc_msgSend)((id)g_cls_nsstring, g_sel_alloc);
    if (k_alloc) {
        g_key_extension = ((id (*)(id, SEL, const char *))objc_msgSend)(k_alloc, g_sel_init_utf8, "extension");
    }
    id r_alloc = ((id (*)(id, SEL))objc_msgSend)((id)g_cls_nsstring, g_sel_alloc);
    if (r_alloc) {
        g_reason_up_to_date = ((id (*)(id, SEL, const char *))objc_msgSend)(r_alloc, g_sel_init_utf8, P1600_UP_TO_DATE_REASON);
    }
}

static id
p1600_determine_refresh_state(id self, SEL _cmd, id context)
{
    id state = g_orig_determine_refresh(self, _cmd, context);
    if (!state || !context) {
        return state;
    }
    if (!p1600_responds(state, g_sel_needs_refresh) || !p1600_responds(state, g_sel_refresh_reason)) {
        return state;
    }
    if (((BOOL (*)(id, SEL))objc_msgSend)(state, g_sel_needs_refresh) == 0) {
        return state;
    }
    id reason_obj = ((id (*)(id, SEL))objc_msgSend)(state, g_sel_refresh_reason);
    const char *reason = p1600_nsstr_utf8(reason_obj);
    if (!reason || strcmp(reason, P1600_STALE_REASON_NO_PID) != 0) {
        return state;
    }

    if (!p1600_responds(context, g_sel_component) || !p1600_responds(context, g_sel_user_info)) {
        return state;
    }
    id comp_obj = ((id (*)(id, SEL))objc_msgSend)(context, g_sel_component);
    const char *comp = p1600_nsstr_utf8(comp_obj);
    if (!comp || strcmp(comp, P1600_COMPONENT_STATIC) != 0) {
        return state;
    }

    dispatch_once_f(&g_strings_once, NULL, p1600_init_immortal_strings);
    if (!g_key_extension || !g_reason_up_to_date) {
        return state;
    }

    id user_info = ((id (*)(id, SEL))objc_msgSend)(context, g_sel_user_info);
    if (!p1600_responds(user_info, g_sel_obj_for_key)) {
        return state;
    }
    id ext = ((id (*)(id, SEL, id))objc_msgSend)(user_info, g_sel_obj_for_key, g_key_extension);
    if (!p1600_responds(ext, g_sel_ext_info_plist)) {
        return state;
    }
    id plist = ((id (*)(id, SEL))objc_msgSend)(ext, g_sel_ext_info_plist);
    if (!p1600_responds(plist, g_sel_static_desc_ids)) {
        return state;
    }
    id static_ids = ((id (*)(id, SEL))objc_msgSend)(plist, g_sel_static_desc_ids);
    if (static_ids != nil) {
        if (!p1600_responds(static_ids, g_sel_count)) {
            return state;
        }
        unsigned long plist_count = ((unsigned long (*)(id, SEL))objc_msgSend)(static_ids, g_sel_count);
        if (plist_count != 0) {
            return state;
        }
    }

    if (!p1600_responds(self, g_sel_static_store_coords)) {
        return state;
    }
    id coords = ((id (*)(id, SEL, id *))objc_msgSend)(self, g_sel_static_store_coords, NULL);
    if (!coords || !p1600_responds(coords, g_sel_count)) {
        return state;
    }
    unsigned long store_count = ((unsigned long (*)(id, SEL))objc_msgSend)(coords, g_sel_count);
    if (store_count != 0) {
        return state;
    }

    /* All guards satisfied: extension declares 0 static descriptors and store has 0. */
    id alloc_obj = ((id (*)(id, SEL))objc_msgSend)((id)g_cls_refresh_state, g_sel_alloc);
    if (!alloc_obj) {
        return state;
    }
    id fixed = ((id (*)(id, SEL, BOOL, id, ...))objc_msgSend)(
        alloc_obj, g_sel_init_refresh_state, (BOOL)0, g_reason_up_to_date);
    if (!fixed) {
        return state;
    }
    unsigned n = __atomic_add_fetch(&g_p1600_fixed_count, 1, __ATOMIC_RELAXED);
    if (n <= P1600_LOG_CAP) {
        p1600_log("p1600-freshness: pid=%d at=%llu fixed=%u plist=0 store=0 reason=Static_descriptors_empty_up_to_date\n",
                  getpid(), (unsigned long long)mach_absolute_time(), n);
    }
    return objc_autorelease(fixed);
}

void p1600_poster_freshness_init(void);
void
p1600_poster_freshness_init(void)
{
    const char *name = getprogname();
    if (!name || strcmp(name, "PosterBoard") != 0) {
        return;
    }
    if (__atomic_exchange_n(&g_p1600_init, 1, __ATOMIC_ACQ_REL)) {
        return;
    }

    size_t cache_len = 0;
    const void *cache_base = _dyld_get_shared_cache_range(&cache_len);
    if (!cache_base || cache_len == 0) {
        p1600_log("p1600-freshness: pid=%d status=INACTIVE reason=no_shared_cache\n", getpid());
        return;
    }
    uintptr_t slide = (uintptr_t)cache_base - P1600_CACHE_BASE;

    g_cls_nsstring = objc_getClass("NSString");
    g_cls_refresh_state = objc_getClass("PBFDataRefreshState");
    Class cls_coord = objc_getClass("PBFPosterExtensionStoreCoordinator");
    if (!g_cls_nsstring || !g_cls_refresh_state || !cls_coord) {
        p1600_log("p1600-freshness: pid=%d status=INACTIVE reason=missing_class\n", getpid());
        return;
    }

    bool abi_ok =
        p1600_verify_method("NSString", '-', "initWithUTF8String:", "@24@0:8r*16") &&
        p1600_verify_method("NSString", '-', "UTF8String", "r*16@0:8") &&
        p1600_verify_method("PBFDataRefreshContext", '-', "component", "@16@0:8") &&
        p1600_verify_method("PBFDataRefreshContext", '-', "userInfo", "@16@0:8") &&
        p1600_verify_method("PBFDataRefreshState", '-', "needsRefresh", "B16@0:8") &&
        p1600_verify_method("PBFDataRefreshState", '-', "refreshReason", "@16@0:8") &&
        p1600_verify_method("PBFDataRefreshState", '-', "initWithNeedsRefresh:reason:", "@28@0:8B16@20") &&
        p1600_verify_method("PBFPosterExtensionStoreCoordinator", '-', "staticDescriptorStoreCoordinatorsWithError:", "@24@0:8o^@16");
    if (!abi_ok) {
        p1600_log("p1600-freshness: pid=%d status=INACTIVE reason=helper_abi_mismatch\n", getpid());
        return;
    }

    SEL target_sel = sel_registerName("determineRefreshStateWithContext:");
    Method target_m = class_getInstanceMethod(cls_coord, target_sel);
    if (!target_m) {
        p1600_log("p1600-freshness: pid=%d status=INACTIVE reason=missing_target\n", getpid());
        return;
    }
    const char *enc = method_getTypeEncoding(target_m);
    if (!enc || strcmp(enc, P1600_DETERMINE_REFRESH_ENCODING) != 0) {
        p1600_log("p1600-freshness: pid=%d status=INACTIVE reason=target_abi_mismatch got=%s\n",
                  getpid(), enc ? enc : "null");
        return;
    }

    unsigned mcount = 0;
    Method *owned = class_copyMethodList(cls_coord, &mcount);
    bool owns = false;
    for (unsigned i = 0; owned && i < mcount; i++) {
        if (owned[i] == target_m) {
            owns = true;
            break;
        }
    }
    free(owned);
    if (!owns) {
        p1600_log("p1600-freshness: pid=%d status=INACTIVE reason=inherited_method\n", getpid());
        return;
    }

    IMP orig = method_getImplementation(target_m);
    if (!orig || (uintptr_t)orig != P1600_DETERMINE_REFRESH_UNSLID + slide) {
        p1600_log("p1600-freshness: pid=%d status=INACTIVE reason=addr_mismatch got=%#lx want=%#lx\n",
                  getpid(), orig ? (unsigned long)((uintptr_t)orig - slide) : 0UL,
                  (unsigned long)P1600_DETERMINE_REFRESH_UNSLID);
        return;
    }

    uint8_t uuid[16];
    if (!p1600_addr_uuid((const void *)orig, uuid) || memcmp(uuid, P1600_UUID_POSTERBOARD, 16) != 0) {
        p1600_log("p1600-freshness: pid=%d status=INACTIVE reason=uuid_mismatch\n", getpid());
        return;
    }

    g_sel_alloc = sel_registerName("alloc");
    g_sel_init_utf8 = sel_registerName("initWithUTF8String:");
    g_sel_utf8 = sel_registerName("UTF8String");
    g_sel_needs_refresh = sel_registerName("needsRefresh");
    g_sel_refresh_reason = sel_registerName("refreshReason");
    g_sel_init_refresh_state = sel_registerName("initWithNeedsRefresh:reason:");
    g_sel_component = sel_registerName("component");
    g_sel_user_info = sel_registerName("userInfo");
    g_sel_obj_for_key = sel_registerName("objectForKey:");
    g_sel_ext_info_plist = sel_registerName("pr_posterExtensionInfoPlist");
    g_sel_static_desc_ids = sel_registerName("pbf_staticDescriptorIdentifiers");
    g_sel_static_store_coords = sel_registerName("staticDescriptorStoreCoordinatorsWithError:");
    g_sel_count = sel_registerName("count");

    g_orig_determine_refresh = (id (*)(id, SEL, id))orig;
    method_setImplementation(target_m, (IMP)p1600_determine_refresh_state);
    p1600_log("p1600-freshness: pid=%d at=%llu status=ACTIVE target=PBFPosterExtensionStoreCoordinator unslid=%#lx\n",
              getpid(), (unsigned long long)mach_absolute_time(), (unsigned long)P1600_DETERMINE_REFRESH_UNSLID);
}
