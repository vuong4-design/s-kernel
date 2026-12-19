#!/usr/bin/env bash
set -euo pipefail
: "${VK_ICD_FILENAMES:?Set VK_ICD_FILENAMES to an installed CPU Lavapipe ICD JSON}"
here=$(cd "$(dirname "$0")" && pwd)
source=${1:?path to pinned metal2vulkan tree with patches through 0022 applied}
scratch=${2:?path to writable scratch on your data drive}
source=$(cd "$source/crates/metal2vulkan" && pwd)
lock=$(cd "$here/../bridge" && pwd)/Cargo.lock
mkdir -p "$scratch"
scratch=$(cd "$scratch" && pwd)
cp "$here/p1596-typed-storage-translator.rs" "$scratch/main.rs"
"${LLVM_AS:-llvm-as}" "$here/p1596-typed-storage-air.ll" -o "$scratch/probe.bc"
cat >"$scratch/Cargo.toml" <<TOML
[package]
name = "p1596-typed-storage-translator"
version = "0.1.0"
edition = "2021"
[[bin]]
name = "p1596-typed-storage-translator"
path = "main.rs"
[dependencies]
ash = { version = "=0.38.0", default-features = false, features = ["std", "loaded"] }
metal2vulkan = { path = "$source", features = ["ash"] }
[workspace]
TOML
# Preserve versions already pinned and cached even if upstream has since yanked one.
cp "$lock" "$scratch/Cargo.lock"
"${CARGO:-cargo}" run --offline --manifest-path "$scratch/Cargo.toml" -- "$scratch/probe.bc"
