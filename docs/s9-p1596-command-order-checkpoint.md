# P1596: offline command-order adapter checkpoint

This is NOT a Metal conformance change, is not yet included by the production frontend, and must not trigger an installer build.

## Upstream reference and bounded decision

* AdrenoMetal pin ce5e19e33e05e1873d38d818e23cabfe0ac708c3 has an empty `enqueue`. Its newer a28c12ee2abee7ad6297c43f54a2629a6c3c33d1 frontend drains its much newer encoder then calls `nmb_command_buffer_enqueue`, whose Rust implementation forwards to runtime `CommandBuffer::enqueue`. Neither pinned nor newer reference provides the five missing MTLCommandBuffer encoder selectors in the frontend.
* Under our steelbrain/metal2vulkan pin 720ef1ce9ae2a2068999a8675717418b9416283e, the public runtime does not expose `enqueue`; our existing C ABI has commit/status/waits, not reservation. The first queue ordering fix should preserve that runtime build and Scion's storage-aware resource-wait optimization. Importing the entire newer frontend and runtime would change that contract, dependency graph, scheduling, memory and display behavior all at once.

## Prototype

`userland/src/metalvk/p1596_command_order.h` uses a per-queue reservation list, independent async executor, and one backend handoff per accepted commit. A reservation is placed when `enqueue` is called, or implicitly at `commit`. A later commit registers readiness and returns without waiting for its predecessor; unrelated queues preserve progress. Abandonment removes a reservation and releases its captures outside the lock. Backend scheduling/completion remain separate from commit, present is emitted only after successful confirmed completion, callbacks run exactly once out of lock, and waiting from inside an unresolved callback on that queue fails fast. The executor has to post work, not execute it inline.

The C++ fixture exercises the adapter directly with fake asynchronous backend; it neither touches a device nor validates the Objective-C frontend, runtime linking or hardware reorder. It passed strict C++17 ASan/UBSan, including 79 of 80 reserved tickets marked ready by four concurrent callers before the head releases the queue, with backend submissions observed in reservation order.

```sh
c++ -std=c++17 -O1 -g -Wall -Wextra -Wconversion -Werror -pedantic -pthread \
    -fsanitize=address,undefined tools/tests/test_s9_p1596_command_order.cpp -o /tmp/test-s9-p1596-order
/tmp/test-s9-p1596-order
```

## Do not merge or release until

1. Hook the explicit-enqueue case to the real NBQueue path with ARC-correct handles, status and group publication before any native callback. Preserve ordinary commit behavior unless the queue has a reserved predecessor. Move native handoff/flush into the scheduler at the submission point; distinguish deferred (committed) from submitted. Tie abandoned uncommitted buffers to deallocation without tearing down a running completion reference.
2. Keep the existing exact resource storage-overlap test. For a deferred commit, check whether its frozen encoding references the given resource; unrelated work must not block CPU access. Actual submission and scanout still require verified dependency and completion. Current `gInFlight`, `NBWaitInFlight` and render present must be reviewed together. At the Rust pin, `used_resources.rs` explicitly says that resource references reached only indirectly may be absent before native commit. The current frontend does not expose an indirect-command executor; do not carry forward a general “not found means no dependency” promise when expanding supported encoders. Maintain existing callback dispatch routing and ordering; don't duplicate earlier callbacks or synthesize submission receipts when an item remains queued.
3. Validate all five encoder contracts against iPhoneOS 16.5: real parallel-render object/finalization or documented nullable refusal for truly unsupported cases, sparse/resource-state and acceleration forms with capability checks, valid error semantics for the descriptor method whose return is nonnull. Do not pass conformance with placeholder methods. Verify signatures and strong lifetimes using target compiler SDK and actual adapter/bridge fixtures; portable tests alone cannot do so.
4. Only then declare protocol for NBCommandBuffer and run the one authorized combined CI. This checkpoint does not modify device code paths, release or dispatch CI.
