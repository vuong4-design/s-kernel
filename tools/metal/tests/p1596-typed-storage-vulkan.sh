#!/usr/bin/env bash
# Run only a local CPU Vulkan ICD. The CARGO_HOME and ash 0.38 source must already be cached.
set -euo pipefail
: "${VK_ICD_FILENAMES:?Point VK_ICD_FILENAMES at the installed CPU Lavapipe ICD JSON}"
here=$(cd "$(dirname "$0")" && pwd)
scratch=${1:?Provide an existing writable scratch directory (keeps target/assets off the system drive)}
mkdir -p "$scratch"
scratch=$(cd "$scratch" && pwd)
cp "$here/p1596-typed-storage-vulkan.rs" "$scratch/main.rs"
cat >"$scratch/Cargo.toml" <<'TOML'
[package]
name = "p1596-typed-storage-vulkan"
version = "0.1.0"
edition = "2021"
[[bin]]
name = "p1596-typed-storage-vulkan"
path = "main.rs"
[dependencies]
ash = { version = "=0.38.0", default-features = false, features = ["std", "debug", "loaded"] }
[workspace]
TOML
"${CARGO:-cargo}" run --offline --manifest-path "$scratch/Cargo.toml"
