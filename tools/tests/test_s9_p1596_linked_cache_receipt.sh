#!/bin/sh
# Run the real Rust/C bridge + software Vulkan using an isolated, test-only
# injection into its existing incoherent-memory shim; never production source.
# Usage: sh test_s9_p1596_linked_cache_receipt.sh <scratch dir with patched src/> [libvulkan_lvp.so]
set -eu
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=$(cd "$1" && pwd)
driver=${2:-/lib/x86_64-linux-gnu/libvulkan_lvp.so}
case "$driver" in */libvulkan_lvp.so) ;; *) exit 2 ;; esac
test -f "$driver"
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
replace('    exchange(count, ranges, true);','''    if FIXTURE_FAULT.load(Ordering::Acquire) == 1 {
        return vk::Result::ERROR_UNKNOWN;
    }
    exchange(count, ranges, true);''')
replace('    let f: vk::PFN_vkInvalidateMappedMemoryRanges = real(9);','''    if FIXTURE_FAULT.load(Ordering::Acquire) == 2 {
        return vk::Result::ERROR_UNKNOWN;
    }
    let f: vk::PFN_vkInvalidateMappedMemoryRanges = real(9);''')
p.write_text(x)
PY
export M2V_RUNTIME_ID=host-receipt-fixture-not-production
export CARGO_TARGET_DIR="$work/linked-fixture-target"
export CARGO_PROFILE_DEV_DEBUG=0 CARGO_INCREMENTAL=0
(cd linked-fixture-bridge && "${CARGO:-cargo}" build --locked -j "${CARGO_BUILD_JOBS:-2}")
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic \
    "$repo/tools/tests/test_s9_p1596_linked_cache_receipt.c" -I linked-fixture-bridge \
    -L "$CARGO_TARGET_DIR/debug" -lmetal2vulkan_bridge -Wl,-rpath,"$CARGO_TARGET_DIR/debug" \
    -o "$work/linked-cache-receipt-test"
HAKIOS_VK_INCOHERENT=1 HAKIOS_VK_NO_HOST_IMPORT=1 \
    "$work/linked-cache-receipt-test" "$driver" "$work/linked-fixture-cache"
