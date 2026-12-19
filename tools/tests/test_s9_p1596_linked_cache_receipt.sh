#!/bin/sh
# Run the real Rust/C bridge + software Vulkan using an isolated, test-only
# injection into its existing incoherent-memory shim; never production source.
# Usage: sh test_s9_p1596_linked_cache_receipt.sh <scratch dir with patched src/> [libvulkan.so.1] [lvp manifest]
set -eu
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=$(cd "$1" && pwd)
driver=${2:-/lib/x86_64-linux-gnu/libvulkan.so.1}
manifest=${3:-/usr/share/vulkan/icd.d/lvp_icd.x86_64.json}
case "$driver" in */libvulkan.so.1) ;; *) exit 2 ;; esac
case "$manifest" in */lvp_icd.*.json) ;; *) exit 2 ;; esac
test -f "$driver"
python3 - "$manifest" <<'PY'
from pathlib import Path
import json,sys
with open(sys.argv[1]) as f:
    assert Path(json.load(f)['ICD']['library_path']).name == 'libvulkan_lvp.so'
PY
export VK_DRIVER_FILES="$manifest" VK_ICD_FILENAMES="$manifest" VK_LOADER_LAYERS_DISABLE='~implicit~'
ulimit -c 0
test -f "$work/src/crates/metal2vulkan-runtime/src/host_sync.rs"
test "$(cd "$work" && pwd)" != "$repo"
cd "$work"
# The bridge manifest expects the patched runtime sources in ../src.
mkdir -p linked-fixture-bridge linked-fixture-cache
cp "$repo"/tools/metal/bridge/* linked-fixture-bridge/
python3 - <<'PY'
from pathlib import Path
p=Path('linked-fixture-bridge/incoherent.rs')
x=p.read_text()
def replace(before,after):
    global x
    assert x.count(before)==1, before
    x=x.replace(before,after)
replace('static REAL: [AtomicUsize; 11]', '''// Scratch build only; the release source never exports this control.
static FIXTURE_FAULT: AtomicUsize = AtomicUsize::new(0);
#[unsafe(no_mangle)]
pub extern "C" fn nmb_fixture_cache_fault(phase: u32) {
    FIXTURE_FAULT.store(phase as usize, Ordering::Release);
}
static REAL: [AtomicUsize; 11]''')
replace('''    let Some(pointer) = driver else { return None };
    let Ok(name) = name.to_str() else { return driver };
    let Some(index) = NAMES.iter().position(|n| *n == name) else { return driver };
    // the import hidden alone: only the device's extensions are this file's
    if !on() && index != 10 && index != 3 {
        return driver;
    }
    let _ = REAL[index].compare_exchange(0, pointer as usize, Ordering::AcqRel, Ordering::Acquire);''','''    let Ok(name) = name.to_str() else { return driver };
    let Some(index) = NAMES.iter().position(|n| *n == name) else { return driver };
    // the import hidden alone: only the device's extensions are this file's
    if !on() && index != 10 && index != 3 {
        return driver;
    }
    // Software Vulkan (Lavapipe) may return NULL for flush/invalidate on Linux;
    // still expose our incoherent shadow hooks when driver is None for index 8/9.
    let pointer = match driver {
        Some(p) => p as usize,
        None if on() && (index == 8 || index == 9) => 0usize,
        None => return None,
    };
    if pointer != 0 {
        let _ = REAL[index].compare_exchange(0, pointer, Ordering::AcqRel, Ordering::Acquire);
    }''')
replace('''    exchange(count, ranges, true);
    let f: vk::PFN_vkFlushMappedMemoryRanges = real(8);
    unsafe { f(device, count, ranges) }''','''    if FIXTURE_FAULT.load(Ordering::Acquire) == 1 {
        return vk::Result::ERROR_UNKNOWN;
    }
    exchange(count, ranges, true);
    if REAL[8].load(Ordering::Acquire) == 0 {
        return vk::Result::SUCCESS;
    }
    let f: vk::PFN_vkFlushMappedMemoryRanges = real(8);
    unsafe { f(device, count, ranges) }''')
replace('''    let f: vk::PFN_vkInvalidateMappedMemoryRanges = real(9);
    let result = unsafe { f(device, count, ranges) };''','''    if FIXTURE_FAULT.load(Ordering::Acquire) == 2 {
        return vk::Result::ERROR_UNKNOWN;
    }
    let result = if REAL[9].load(Ordering::Acquire) == 0 {
        vk::Result::SUCCESS
    } else {
        let f: vk::PFN_vkInvalidateMappedMemoryRanges = real(9);
        unsafe { f(device, count, ranges) }
    };''')
p.write_text(x)
PY
export M2V_RUNTIME_ID=host-receipt-fixture-not-production
export CARGO_TARGET_DIR="$work/linked-fixture-target"
# Use the production dispatch behavior. The existing debug exit-guard table
# does not include cache entrypoints; optimization remains off for this test.
export CARGO_PROFILE_DEV_DEBUG=0 CARGO_PROFILE_DEV_DEBUG_ASSERTIONS=false CARGO_INCREMENTAL=0
(cd linked-fixture-bridge && "${CARGO:-cargo}" build --locked -j "${CARGO_BUILD_JOBS:-2}")
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic \
    "$repo/tools/tests/test_s9_p1596_linked_cache_receipt.c" -I linked-fixture-bridge \
    -L "$CARGO_TARGET_DIR/debug" -lmetal2vulkan_bridge -ldl -Wl,-rpath,"$CARGO_TARGET_DIR/debug" \
    -o "$work/linked-cache-receipt-test"
if [ "${P1596_CACHE_FIXTURE_MODE:-fixed}" = retry-control ]; then
    status=0
    (
        unset HAKIOS_VK_COHERENCE
        HAKIOS_VK_INCOHERENT=1 HAKIOS_VK_NO_HOST_IMPORT=1 \
            "$work/linked-cache-receipt-test" "$driver" "$work/linked-fixture-cache" retry-control
    ) || status=$?
    test "$status" = 3
    exit 0
fi
(
    unset HAKIOS_VK_INCOHERENT HAKIOS_VK_NO_HOST_IMPORT HAKIOS_VK_COHERENCE
    exec "$work/linked-cache-receipt-test" "$driver" "$work/linked-fixture-cache" smoke
)
(
    unset HAKIOS_VK_COHERENCE
    HAKIOS_VK_INCOHERENT=1 HAKIOS_VK_NO_HOST_IMPORT=1 \
        "$work/linked-cache-receipt-test" "$driver" "$work/linked-fixture-cache" fault
)
