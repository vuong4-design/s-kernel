#!/usr/bin/env python3
"""Exercise the production budget/identity code with a synthetic weak runtime."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "userland/src"
EMITTER = (SRC / "p1598_poster_trace.m").read_text(encoding="utf-8")
HARNESS = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "p1598_trace_contract.h"

typedef int os_unfair_lock;
#define OS_UNFAIR_LOCK_INIT 0
static void os_unfair_lock_lock(int *l) { assert(!*l); *l=1; }
static void os_unfair_lock_unlock(int *l) { assert(*l); *l=0; }
typedef void *Class;
static Class object_getClass(void *p) { return p == (void *)1 ? (void *)2 : (void *)3; }

struct p1598_snap_meta { uint32_t snap; struct p1598_snapshot_binding binding; };
static struct p1598_snap_meta p1598_snapshot_visit(void *self, const struct p1598_lineage *claim);
'''
TESTS = r'''
static bool deny_store;
static void *fake_store(void **loc, void *object) {
    assert(!g_snap_lock);
    assert(!p1598_snapshot_visit(object, NULL).snap); /* same address while reserve is pending */
    *loc=deny_store ? NULL : object;
    return *loc;
}
static void *fake_load(void **loc) { return *loc; }
static void fake_release(void *obj) { assert(obj && !g_snap_lock); }
static void dealloc(void *obj) {
    for (unsigned i=0; i<P1598_SNAP_SLOTS; ++i)
        if (g_snap_map[i].weak_location==obj) g_snap_map[i].weak_location=NULL;
}
static void budget(void) {
    struct p1598_budget b={0};
    for(unsigned i=0;i<80;i++) assert(p1598_budget_step(&b,100,P1598_ROUTINE));
    assert(!p1598_budget_step(&b,100,P1598_ROUTINE));
    for(unsigned i=80;i<104;i++) assert(p1598_budget_step(&b,100,P1598_CAUSAL));
    assert(!p1598_budget_step(&b,100,P1598_CAUSAL));
    for(unsigned i=104;i<120;i++) assert(p1598_budget_step(&b,100,P1598_SNAPSHOT_TERMINAL));
    assert(!p1598_budget_step(&b,100,P1598_SNAPSHOT_TERMINAL));
    for(unsigned i=120;i<128;i++) assert(p1598_budget_step(&b,100,P1598_BOUNDARY));
    assert(!p1598_budget_step(&b,100,P1598_BOUNDARY));
    assert(!p1598_budget_step(&b,80,P1598_BOUNDARY));
    assert(!p1598_budget_step(&b,90+P1598_QUIET_GAP_NS,P1598_BOUNDARY));
    assert(p1598_budget_step(&b,90+2*P1598_QUIET_GAP_NS,P1598_ROUTINE)); /* quiet since even the dropped attempt */
    for(unsigned i=b.total_used;i<P1598_GLOBAL_CAP;i++)
        assert(p1598_budget_step(&b,100+(i+2)*(uint64_t)P1598_QUIET_GAP_NS,P1598_BOUNDARY));
    assert(!p1598_budget_step(&b,100000*P1598_QUIET_GAP_NS,P1598_BOUNDARY));
    assert(b.total_used==1024 && b.global_dropped==1 && b.burst_dropped==6);
}
static void identity(void) {
    unsigned live[P1598_SNAP_SLOTS+1];
    struct p1598_lineage a={1,2,3}, b={4,5,6};
    assert(!p1598_snapshot_visit(&live[0],&a).snap); /* absent symbols/class */
    g_snap_cls=(void *)3;
    g_store_weak_or_nil=fake_store;
    g_load_weak_retained=fake_load;
    g_release_weak_load=fake_release;
    assert(!p1598_snapshot_visit((void *)1,&a).snap); /* unknown snapshotter class */
    deny_store=true;
    assert(!p1598_snapshot_visit(&live[0],&a).snap); /* runtime refuses weak storage */
    deny_store=false;
    struct p1598_snap_meta m=p1598_snapshot_visit(&live[0],NULL);
    assert(m.snap && m.binding.assoc==P1598_SNAP_UNKNOWN);
    uint32_t old=m.snap;
    m=p1598_snapshot_visit(&live[0],&a);
    assert(m.snap==old && m.binding.assoc==P1598_SNAP_BUILDER && m.binding.ids.req_seq==1);
    assert(p1598_snapshot_visit(&live[0],&a).snap==old);
    m=p1598_snapshot_visit(&live[0],&b);
    assert(m.snap==old && m.binding.assoc==P1598_SNAP_CONFLICT && !m.binding.ids.req_seq);
    assert(p1598_snapshot_visit(&live[0],&a).binding.assoc==P1598_SNAP_CONFLICT);
    for(unsigned i=1;i<P1598_SNAP_SLOTS;i++) assert(p1598_snapshot_visit(&live[i], &a).snap);
    assert(!p1598_snapshot_visit(&live[P1598_SNAP_SLOTS], &a).snap); /* no live eviction */
    assert(p1598_snapshot_visit(&live[0],NULL).snap==old);
    dealloc(&live[0]);
    m=p1598_snapshot_visit(&live[0],NULL); /* same address, new lifetime */
    assert(m.snap && m.snap!=old && m.binding.assoc==P1598_SNAP_UNKNOWN);
}
int main(void) { budget(); identity(); puts("PASS P1598 v2 unchanged caps + generation-aware runtime mock"); }
'''


class FollowupTest(unittest.TestCase):
    def test_real_budget_and_snapshot_table_with_runtime_mock(self):
        begin = EMITTER.index("#define P1598_SNAP_SLOTS")
        prepare = EMITTER.index("static void\np1598_prepare_snapshot_identity", begin)
        visit = EMITTER.index("static struct p1598_snap_meta\np1598_snapshot_visit", prepare)
        end = EMITTER.index("static uint8_t\np1598_snap_needs_boot", visit)
        globals_ = EMITTER[begin:prepare]
        body = EMITTER[visit:end].replace("(__bridge id)self", "self")
        # The only removed production variable is Objective-C thread-local
        # finish depth, not part of the tested weak identity table.
        globals_ = globals_.replace("static uint32_t g_finish_seq = 0;\n", "")
        globals_ = globals_.replace("static _Thread_local uint32_t tls_finish_depth = 0;\n", "")
        with tempfile.TemporaryDirectory(prefix="p1598-v2-runtime-mock-") as d:
            src = Path(d) / "runtime.c"
            exe = Path(d) / ("runtime.exe" if os.name == "nt" else "runtime")
            src.write_text(HARNESS + globals_ + body + TESTS, encoding="utf-8")
            subprocess.run([os.environ.get("CC", "cc"), "-Wall", "-Wextra", "-Werror", "-std=c11",
                            "-I", str(SRC), str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_exact_scope_and_no_fake_queue_or_finish(self):
        self.assertIn('scope=SYNC_CALL_ONLY', EMITTER)
        self.assertIn('queue_commit=UNOBSERVED', EMITTER)
        self.assertNotIn('ENQUEUED_REBUILD', EMITTER)
        self.assertNotIn('EXISTS_YES_REUSED', EMITTER)
        self.assertNotIn('p1598_snap_id(self, true)', EMITTER)
        self.assertIn('milestone=FINISH_ENTER snap=%u finish_seq=%u', EMITTER)
        self.assertIn('milestone=FINISH_RETURN snap=%u finish_seq=%u', EMITTER)
        self.assertNotIn('*out_err', EMITTER.replace('void **out_err', ''))
        self.assertEqual(EMITTER.count('method_setImplementation(m, replacement);'), 1)
        self.assertIn('method_getTypeEncoding(m)', EMITTER)
        self.assertIn('P1598_SNAP_RECLAIM_PROBES 8u', EMITTER)
        self.assertIn('trace_contract=%u', EMITTER)
        self.assertIn('objc_storeWeakOrNil', EMITTER)
        self.assertIn('tls_enqueue->request == req', EMITTER)
        self.assertIn('if (!live) available = slot', EMITTER)


if __name__ == "__main__":
    unittest.main()
