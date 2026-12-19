# P1596 Pride typed storage, local candidate after CI #24

## Observed failure and scope

The matching #24 trace–hostv2-A has 12 witnesses for kernel slot 0, access=2
(write), 2D, one sample, identity view (alias=0). Eleven show Metal
R16Float -> VK_FORMAT_R16_SFLOAT -> R16f; one shows R8Unorm ->
VK_FORMAT_R8_UNORM -> R8. R16 had planned VkImageCreateFlags=0 and R8 had
MUTABLE_FORMAT (8); both had planned usage 15 (TRANSFER_SRC, TRANSFER_DST,
SAMPLED, STORAGE). These trace fields were plans, not evidence of successful
dispatch, actual image views or pixels. Four observed command submissions
were refused; the trace cap means we do not know all later slots or formats.

The source patch is `tools/metal/m2v/0022-p1596-pride-typed-storage.patch`,
on top of the exact #24 bridge and diagnostics. It does not patch PanVK, change
device features, bypass guards, change GPU/MIF/USB/PSCI controls, or modify
the existing #24 logs. It is not a full Pride fix claim.

## What the implementation checks

1. **Compiler:** allows only direct R16f or R8 typed stores from a float,
   non-arrayed, non-multisampled 2D compute texture slot 0, with a supported
   optimal storage format. The ordinary R16 float conversion class is
   preserved. Reads, atomics, ulong, formatless substitution, sparse accesses,
   other dimensions/slots, mip-view arrays, and alias formats do not use this
   route.
2. **SPIR-V:** keeps `OpCapability StorageImageExtendedFormats` and emits the
   real typed `OpTypeImage`. For the two scoped 2D compute storage types,
   records the individual storage image format requirement in place of the
   aggregate feature. The derived analysis retains the old requirement for
   reads and texel pointers; all other capabilities remain checked normally.
3. **Descriptor:** checks the plan's typed format against the actual storage
   view and binds exactly that view. Checks native Metal format/type/usage,
   ordinary non-external backing, OPTIMAL image path, base=view, one sample and
   one layer, observed usage and flags, allowed view format list, valid mip
   range, and un-swizzled color view. Shared/imported/aliasable, sparse,
   detached, switched storage form, linear, wrapped and shadowed images remain
   outside scope. Before the first view of this configuration, reuses the
   runtime's exact `VkImageCreateInfo`/format list to query
   `vkGetPhysicalDeviceImageFormatProperties2`, checks the limits, then
   requires successful `vkCreateImageView`. Existing views are not recreated.
   The only descriptor change is for these defined typed compute stores.

Khronos [SPIR-V environment](https://docs.vulkan.org/spec/latest/appendices/spirvenv.html#spirvenv-capabilities-table)
lists the capability as core Vulkan 1.0. The optional
[`shaderStorageImageExtendedFormats` feature](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceFeatures.html)
is a guarantee about *all* formats in its list, not the availability of that
SPIR-V capability. The pinned repo's generated registry agrees. Mesa
25.0.7 PanVK's `panvk_physical_device.c` does not expose the aggregate feature.
Its physical device format code reports optimal storage support per format and
its image format query checks STORAGE for ordinary images. None of those
queries alone tests GPU writes.

The #24 diagnostic remains bounded. A descriptor refusal adds
`p1596-pride-format: ... event=refused ... branch=5` with slot, pipeline and
formats/plan if available, rather than hiding the refusal or converting it to
success. Branch 1 still denotes the normal typed lowering rejection.
No row from the old refusal sampler is *not* proof of a working wallpaper.

## Local tests (no phone, no full installer)

- `p1596-typed-storage-translator.sh <patched-m2v-source> <scratch>` under
  the local Lavapipe CPU ICD: compiles actual AIR using the patched
  translator with the aggregate flag removed and checks typed
  SPIR-V emit/link; tests wrong slot, read/write, alias and absent per-format
  support as negative controls. Set `LLVM_AS` and `CARGO` if not on PATH.
- `p1596-typed-storage-vulkan.sh <scratch>` under local Lavapipe: no
  aggregate feature enabled; exact image query, create/bind, known-valid
  typed storage shader, GPU-fence-equivalent completion in the software
  implementation, copy back and compare all 16 pixels plus canaries. Covers
  R16 flags 0 and R8 flags 8 with and without an explicit format list. This
  probe does not execute the translator's module nor Mali hardware.
- Set `VK_ICD_FILENAMES` to the installed Lavapipe ICD JSON. Both scripts
  build offline and use a caller-chosen scratch directory. Do not point the
  probe at arbitrary hardware. No validation layers or SPIR-V Tools
  executable are required for these two tests; they do not replace running
  an independent validator when one is available.

## Next on an intentionally authorized test image

Match source fingerprints to the new image and verify PanVK `_opt`. First test
both formats on Mali via small deterministic typed-write/byte-check fixtures.
Then trace Pride on the same image; require accepted submissions, completed
command buffers, verified visible/rendered output, and no return of the
MPSAutoCache crash signature. Stop and classify branch 5 as a configuration
or runtime view issue rather than broadly enabling a feature. Keep thermal
guards, grace, and MIF policy unchanged. Do not interpret a compile or CPU
fixture pass as a device-level pass.
