# P1596: storage alias and completion observations (local only)

A follow-up to d4696c3. Not a renderer release, repair confirmation, or CI candidate.

## What the pinned stack actually acknowledges

| Boundary | Verified code behavior | Does not imply |
| --- | --- | --- |
| Native GPU result/transition | metal2vulkan 720ef1ce, `command_buffer/mod.rs:2618-2622,2639-2643,2748-2786`. Native completion status is posted before the completed callbacks; native wait also includes completion callbacks, retained-resource release and gate ownership. | Successful CPU invalidation, validity of bytes after a native Error, compositor import. |
| Host memory processing | Scion 0001/0002/0006/0008 process noncoherent imported ranges and copied no-copy backing. On native success, invalidate and copy-out are visited before status/callback; 0006 avoids overwriting caller-changed chunks where the device did not write. Frontend `finish` then visits IOSurface cache ranges before releasing owners and dispatching app handlers. | A checked maintenance result. Scion 0001 ignores the Vulkan result of flush/invalidate. Also PanVK's `panvk-host-memory.patch` checks the kernel cache ioctl only with an assertion that is removed in the release build (`tools/mk-panvk.sh` uses `b_ndebug=true`); its Vulkan entrypoints unconditionally return success. Adding a check at only one layer is insufficient. |
| App completed handlers | Frontend executes them inline on native thread if no custom completion queue is set; otherwise asynchronously on the queue selected by the caller. The separate handler group is left after they return. | Device or CPU cache status. `docs/metal.md:1463-1478` independently documents a non-Pride case where waiting even all commands did not imply correct pixels in the compositor. This is historical evidence, not a diagnosis of current logs. |

## Narrow local test candidate

- Pinned AdrenoMetal ce5e19e patch 0002 recognizes object/heap/virtual address overlap. That cannot recognize one retained IOSurface imported into distinct CPU mappings; the bridge's own import cache intentionally keys on ID **and** virtual address and size. Add a positive same-IOSurface-ID match from already retained owners, frozen before `gInFlight` publication. This does not remove any native overlap, does not classify unknown as unrelated, and does not claim to recognize arbitrary aliases across processes or remapped anonymous no-copy address ranges.
- Record native outcome, return of the existing maintenance path, and app handler return separately. A standalone present waiting on an already captured known dependency cannot treat native Error as valid new pixels just because native wait returned. Leave the successful legacy completion path unchanged; a maintenance-return marker is not and cannot be promoted to a verified cache receipt by this branch. No global storage waits or callbacks are enabled.
- Do not change private void `waitUntilComplete` or introduce an exception or busy wait without proof of its caller contract. Existing repo evidence identifies a direct-drawable caller and its older GPU hang, not a customer-side private-resource SPI call that we can safely route. Same-queue unresolved reuse from a synchronous callback can be a real cycle; a bridge phase alone cannot make such a read safe.

Host C++ fixtures use two actual shared anonymous-file mappings to validate bytes crossing a page and unchanged sentinels, plus staged copy-back buffers; there is no real iOS IOSurface, no PanVK or CUDA/Metal execution, and no claim of hardware cache correctness. The full frontend is compiled (not linked) against the actual iPhoneOS16.5 SDK mirror. Offline status must not authorize shipping.

## Sparse capability: actual P1596 driver pin

The fetched Mesa 25.0.7 archive matched the SHA-256 in `tools/mk-panvk.sh`. `panvk_physical_device.c:1034-1040` advertises a single queue with graphics, compute, transfer, **no** `VK_QUEUE_SPARSE_BINDING_BIT`. The zero-initialized feature structure does not enable sparse binding or residency, and `sparseAddressSpaceSize=0` (line 540); applied all four local hunks that touch the physical-device source to a separate copy and rechecked that they do not add those flags. The independent metal2vulkan `sparse/device.rs:98-153` requires both enabled sparse-binding feature and a sparse-capable queue; sparse image type/sample/format must be separately verified before use. Therefore the present pinned PanVK does not qualify for a genuine sparse ABI. No emulation, fake selectors, or inference from public Apple-family flags was added.

## Open gate and minimum next work

1. Prove the real CPU-visible boundary on the production entry points, from existing kernel/PanVK sync result to Rust invalidation/copy-back result and Objective-C surface maintenance. Preserve the original operation order/ranges. Propagate cache failures from **both** layers before considering a cache receipt; don't infer bytes from return, host tests or app handler groups.
2. Obtain an actual private SPI call/contract before changing its void return semantics. Where the caller is controlled, off-thread continuation is safe only when its GPU/cache and publication dependencies are explicit. The synchronous truly cyclic case must remain distinguishable, not success or infinite wait.
3. Run real platform fixtures before release: two actual IOSurface views/imports, a real imported noncoherent no-copy case and a runtime fallback copied no-copy case, separate assertions for previous/new bytes, padding and non-overlap under injected ioctl/driver failure in mocks; test the present path with held app handlers and verify scanout/compositor separately. No hardware change or runtime compliance claim from this checkpoint.
4. Retain the parallel/acceleration/conformance gates from the command-order checkpoint. New sparse work requires an actual backend meeting Vulkan feature, queue and image-format gates; the present one does not. No partial CI.
