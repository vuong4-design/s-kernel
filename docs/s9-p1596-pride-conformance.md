# P1596: formal MTLCommandBuffer conformance for PridePosterExtension (local only)

Built on top of the verified local cache-receipt branch (`s9/p1596-cache-receipt-local`, commit `51a3db7`). Not pushed, no CI run dispatched, no device touched, no kernel/thermal/MIF policy changed.

## Root cause of PridePosterExtension `SIGSEGV` at `MPSCore + 0x41b9c`

- `v4-hostv2-A` crash report (`PridePosterExtension-2026-12-19-000408.ips`, PID 151) faults with `EXC_BAD_ACCESS / SIGSEGV`, `FAR = 0x18` (byte read translation fault) at `MPSAutoCache::MPSAutoCache(id<MTLCommandBuffer>, id<MTLTexture>) + 156` (`MPSCore + 0x41b9c`), `0x74` bytes after `userDictionary` read #2 (`MPSCore + 0x41b28`), with `x21 = 0`, `x22 = commandBuffer`, `x23 = userDictionary`.
- As independently documented in `userland/src/HakiosMetalCA.m:5121-5125`, `MPSCommandBufferImageCache` tests `[cmdBuf conformsToProtocol:@protocol(MTLCommandBuffer)]` before accepting the command buffer; returning `NO` causes `initWithCommandBuffer:` to return `nil` (`x21 = 0`), and `MPSAutoCache` immediately dereferences `[nil + 0x18]`.
- `NBCommandBuffer` previously omitted `<MTLCommandBuffer>` because:
  1. `enqueue` previously lacked real per-queue reservation semantics (closed in `b4a360c` / `d4696c3` via `p1596_command_order.h` and verified cache receipts in `78e86f1` / `51a3db7`), and
  2. Five required methods in iPhoneOS 16.5 `MTLCommandBuffer.h` (plus explicit `device` property forwarding) were missing.

## Honest implementation on PanVK (Mesa 25.0.7 / Mali-G72)

1. **Formal `<MTLCommandBuffer>` declaration + explicit `-device`**: `@interface NBCommandBuffer : NBObject <MTLCommandBuffer>` with explicit `- (id<MTLDevice>)device { return [super device]; }` (zero `-Wobjc-protocol-property-synthesis` warnings).
2. **Real `MTLParallelRenderCommandEncoder` (`p1596_parallel_render.h` + `NBParallelRenderEncoder` + `NBParallelSubRenderEncoder`)**: Thread-safe ordered command collection across simultaneous subencoders with out-of-order/reverse completion, finalized store-action overrides, per-subencoder default render-state reset, fail-closed refusal on unended/failed subencoders, and replay into **one single** native `NBRenderEncoder` pass at `[parallel endEncoding]` (no render-pass duplication; loads/clears/stores/resolves run once).
3. **Capability-gated `resourceStateCommandEncoder` / `resourceStateCommandEncoderWithDescriptor:`**: PanVK's verified Mesa 25.0.7 pin has `sparseAddressSpaceSize = 0` and no `VK_QUEUE_SPARSE_BINDING_BIT`; `NBDeviceMethods` explicitly returns `sparseTileSizeInBytes = 0`, and both nullable methods refuse the command buffer and return `nil`.
4. **Capability-gated `accelerationStructureCommandEncoder` / `accelerationStructureCommandEncoderWithDescriptor:`**: PanVK Mali-G72 has no raytracing (`NBDeviceMethods` explicitly returns `supportsRaytracing = NO`, `supportsRaytracingFromRender = NO`, `supportsPrimitiveMotionBlur = NO`). The nullable overload refuses and returns `nil`; the iOS 16.5 SDK nonnull descriptor overload refuses, reports through `gMissing`, and raises `NSInternalInconsistencyException` instead of returning a fake encoder or silently returning `nil`.

## Offline verification gates

- Strict iPhoneOS 16.5 arm64 compile of the real `NativeBridgeMetalFrontend.mm` with `-Werror=protocol -Werror=objc-property-implementation -Werror=return-type -Werror=objc-method-access -Werror=nonnull`: 0 errors, 0 protocol/property warnings.
- Strict C++17 ASan/UBSan tests:
  - `tools/tests/test_s9_p1596_parallel_render.cpp` (simultaneous threads, reverse completion, single pass, state reset, refusals)
  - `tools/tests/test_s9_p1596_command_order.cpp` (FIFO queue reservation, waits, async handoff, reentry)
  - `tools/tests/test_s9_p1596_storage_observation.cpp` (surface aliases, copy-back, error filter)
- All 7 cache-receipt gates from `51a3db7` preserved untouched (no changes to PanVK/Rust/kernel/thermal/MIF policy).
- Hardware verification of `PridePosterExtension` rendering without `SIGSEGV` still requires the single authorized combined CI build + on-device boot test.
