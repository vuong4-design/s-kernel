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
        },
        [&]() { endCalls++; },
        &err);

    assert(ok && err.empty());
    assert(beginCalls == 1);
    assert(endCalls == 1);
    assert(resetCalls == 7);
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
        []() {},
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
        []() {},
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
    assert(!coord.finalizeAndReplay([](const ParallelRenderCoordinator::StoreOverrides&) { return true; }, []() {}, []() {}, &e2));

    // Reject Unknown store action (0) and out-of-range color index.
    ParallelRenderCoordinator c2;
    assert(!c2.setColorStoreAction(0, 0, &e2));
    assert(!c2.setColorStoreAction(8, 1, &e2));
    assert(!c2.setDepthStoreAction(0, &e2));
    assert(!c2.setStencilStoreAction(0, &e2));
}

int main() {
    test_reverse_completion_and_single_pass();
    test_unended_subencoder_refuses_without_pass();
    test_post_end_and_failure_refusals();
    std::puts("P1596 parallel render coordinator: simultaneous threads, reverse completion, single pass, state reset, refusals PASS");
    return 0;
}
