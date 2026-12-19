#include "../../userland/src/metalvk/p1596_parallel_render.h"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using p1596::ParallelRenderCoordinator;

static void test_reverse_completion_and_single_pass() {
    ParallelRenderCoordinator coord;
    std::vector<std::shared_ptr<ParallelRenderCoordinator::SubPass>> subs;
    for (int i = 0; i < 8; ++i) {
        auto s = coord.createSubPass();
        assert(s != nullptr);
        subs.push_back(s);
    }

    // Encode simultaneously across 4 threads; each thread handles 2 subpasses
    // and intentionally finishes higher-index subpasses first (reverse order).
    std::vector<int> replayOrder;
    int activeStateTag = -1;
    std::vector<int> stateBeforeOp;
    std::mutex replayMu;

    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&, t]() {
            const int hi = 7 - t;
            const int lo = t;
            for (int idx : {hi, lo}) {
                assert(coord.record(subs[static_cast<size_t>(idx)], [&, idx]() {
                    std::lock_guard<std::mutex> g(replayMu);
                    stateBeforeOp.push_back(activeStateTag);
                    activeStateTag = idx;
                    replayOrder.push_back(idx * 10 + 1);
                }));
                assert(coord.record(subs[static_cast<size_t>(idx)], [&, idx]() {
                    std::lock_guard<std::mutex> g(replayMu);
                    assert(activeStateTag == idx);
                    replayOrder.push_back(idx * 10 + 2);
                }));
                assert(coord.endSubPass(subs[static_cast<size_t>(idx)]));
            }
        });
    }
    for (auto& w : workers) w.join();

    // Finalize store actions before endEncoding.
    assert(coord.setColorStoreAction(0, 1 /* MTLStoreActionStore */));
    assert(coord.setDepthStoreAction(2 /* MTLStoreActionMultisampleResolve */));
    assert(coord.setStencilStoreAction(1));

    int beginCalls = 0;
    int endCalls = 0;
    int resetCalls = 0;
    std::string err;
    const bool ok = coord.finalizeAndReplay(
        [&](const ParallelRenderCoordinator::StoreOverrides& ov) {
            beginCalls++;
            assert(ov.color[0].has_value() && *ov.color[0] == 1);
            assert(ov.depth.has_value() && *ov.depth == 2);
            assert(ov.stencil.has_value() && *ov.stencil == 1);
            return true;
        },
        [&]() {
            resetCalls++;
            activeStateTag = -1; // reset per-subencoder state
            return true;
        },
        [&]() { endCalls++; },
        &err);

    assert(ok && err.empty());
    assert(beginCalls == 1);
    assert(endCalls == 1);
    assert(resetCalls == 8);
    assert(replayOrder.size() == 16);
    for (int i = 0; i < 8; ++i) {
        assert(replayOrder[static_cast<size_t>(i * 2)] == i * 10 + 1);
        assert(replayOrder[static_cast<size_t>(i * 2 + 1)] == i * 10 + 2);
        assert(stateBeforeOp[static_cast<size_t>(i)] == -1);
    }
}

static void test_unended_subencoder_refuses_without_pass() {
    ParallelRenderCoordinator coord;
    auto s0 = coord.createSubPass();
    auto s1 = coord.createSubPass();
    assert(s0 && s1);
    assert(coord.record(s0, []() {}));
    assert(coord.endSubPass(s0));
    // s1 intentionally left open!
    int beginCalls = 0;
    std::string err;
    const bool ok = coord.finalizeAndReplay(
        [&](const ParallelRenderCoordinator::StoreOverrides&) {
            beginCalls++;
            return true;
        },
        []() {return true;},
        []() {},
        &err);
    assert(!ok);
    assert(beginCalls == 0);
    assert(err.find("unended subencoder") != std::string::npos);
}

static void test_post_end_and_failure_refusals() {
    ParallelRenderCoordinator coord;
    auto s0 = coord.createSubPass();
    assert(s0);
    assert(coord.endSubPass(s0));
    std::string err;
    assert(!coord.record(s0, []() {}, &err));
    assert(!err.empty());
    // Because s0 failed on post-end record, finalizeAndReplay must refuse and not open a pass.
    int beginCalls = 0;
    std::string ferr;
    assert(!coord.finalizeAndReplay(
        [&](const ParallelRenderCoordinator::StoreOverrides&) {
            beginCalls++;
            return true;
        },
        []() {return true;},
        []() {},
        &ferr));
    assert(beginCalls == 0);
    assert(!ferr.empty());

    // After finalize, new subencoders, double end, and store action mutations must fail.
    std::string e2;
    assert(coord.createSubPass(&e2) == nullptr && !e2.empty());
    assert(!coord.setColorStoreAction(0, 1, &e2));
    assert(!coord.setDepthStoreAction(1, &e2));
    assert(!coord.setStencilStoreAction(1, &e2));
    assert(!coord.finalizeAndReplay([](const ParallelRenderCoordinator::StoreOverrides&) { return true; }, []() {return true;}, []() {}, &e2));

    // iPhoneOS16.5 MTLRenderPass.h: DontCare=0 is a concrete action; Unknown=4
    // must be finalised by the caller, not recorded as an override.
    ParallelRenderCoordinator c2;
    assert(!c2.setColorStoreAction(0, 4, &e2));
    assert(!c2.setColorStoreAction(8, 1, &e2));
    assert(!c2.setDepthStoreAction(4, &e2));
    assert(!c2.setStencilStoreAction(4, &e2));
    assert(c2.setColorStoreAction(0, 0));
    assert(c2.setDepthStoreAction(0));
    assert(c2.setStencilStoreAction(0));
    assert(c2.finalizeAndReplay([](const ParallelRenderCoordinator::StoreOverrides& overrides) {
        return overrides.color[0] == 0 && overrides.depth == 0 && overrides.stencil == 0;
    }, []() {return true;}, []() {}));
}

// This is the production coordinator seam: a single parent pass owns the
// attachments and delegates child boundaries to the native reset entry point.
static void test_distinct_state_and_single_resolve() {
    ParallelRenderCoordinator coord;
    auto a = coord.createSubPass();
    auto b = coord.createSubPass();
    enum { Always, Never };
    int depth = Always, stencil = 0, buffer = 0, texture = 0, sampler = 0, pipeline = 0;
    int clear = 0, resolve = 0, marks = 0, begins = 0;
    assert(coord.record(a, [&] {
        depth = Never; stencil = 3; buffer = 8; texture = 9; sampler = 7; pipeline = 2;
        marks |= 1;
    }));
    assert(coord.record(b, [&] {
        assert(depth == Always && stencil == 0 && buffer == 0 && texture == 0 && sampler == 0 && pipeline == 0);
        assert(clear == 1 && marks == 1);
        pipeline = 3;
        marks |= 2;
    }));
    assert(coord.endSubPass(b));
    assert(coord.endSubPass(a));
    assert(coord.setColorStoreAction(0, 2)); // MTLStoreActionMultisampleResolve
    assert(coord.setDepthStoreAction(0));    // MTLStoreActionDontCare
    assert(coord.finalizeAndReplay(
        [&](const ParallelRenderCoordinator::StoreOverrides& ov) {
            ++clear;
            assert(ov.color[0] == 2 && ov.depth == 0 && !ov.stencil.has_value());
            return true;
        },
        [&] {++begins; depth = Always; stencil = buffer = texture = sampler = pipeline = 0; return true;},
        [&] {assert(marks == 3); ++resolve;}
    ));
    assert(clear == 1 && resolve == 1 && begins == 2);
}

static void test_failed_native_reset_does_not_replay_child() {
    ParallelRenderCoordinator coord;
    auto a = coord.createSubPass(), b = coord.createSubPass();
    int attempted = 0, closed = 0, records = 0;
    assert(coord.record(a, [&] {++records;}));
    assert(coord.record(b, [&] {++records;}));
    assert(coord.endSubPass(a) && coord.endSubPass(b));
    std::string err;
    assert(!coord.finalizeAndReplay(
        [](const ParallelRenderCoordinator::StoreOverrides&) {return true;},
        [&] {return ++attempted == 1;},
        [&] {++closed;}, &err));
    assert(err.find("isolate native subencoder state") != std::string::npos);
    assert(attempted == 2 && closed == 1 && records == 1);
}

int main() {
    test_distinct_state_and_single_resolve();
    test_failed_native_reset_does_not_replay_child();
    test_reverse_completion_and_single_pass();
    test_unended_subencoder_refuses_without_pass();
    test_post_end_and_failure_refusals();
    std::puts("P1596 parallel render coordinator: simultaneous threads, reverse completion, single pass, state reset, refusals PASS");
    return 0;
}
