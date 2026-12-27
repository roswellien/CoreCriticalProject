#!/bin/sh
# Builds mech3ax.wasm (gamez read and write only) from a checkout of the mech3ax fork.
#   MECH3AX_SRC=<checkout, at the fix4 build or later>  RUSTUP_HOME / CARGO_HOME / PATH for a Rust with the
#   wasm32-unknown-unknown target (rustup target add wasm32-unknown-unknown)  [OUT=<where to put it>]
# The wrapper crate is copied into the checkout's crates/ (and removed again); the target folder is CARGO_TARGET_DIR.
set -e
: "${MECH3AX_SRC:?set MECH3AX_SRC to a checkout of the mech3ax fork}"
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$HERE/../web/mech3ax-gamez.wasm}
rm -rf "$MECH3AX_SRC/crates/mech3ax-wasm"
cp -R "$HERE/mech3ax-wasm" "$MECH3AX_SRC/crates/mech3ax-wasm"
trap 'rm -rf "$MECH3AX_SRC/crates/mech3ax-wasm"' EXIT
cd "$MECH3AX_SRC"
# no build path (the checkout's, the cargo home's, the toolchain's) goes into the file's panic messages
RUSTFLAGS="--remap-path-prefix=$MECH3AX_SRC=mech3ax --remap-path-prefix=${CARGO_HOME:-$HOME/.cargo}=cargo --remap-path-prefix=${RUSTUP_HOME:-$HOME/.rustup}=rustup" \
CARGO_PROFILE_RELEASE_OPT_LEVEL=s CARGO_PROFILE_RELEASE_LTO=true CARGO_PROFILE_RELEASE_PANIC=abort \
  CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1 \
  cargo build --release --target wasm32-unknown-unknown -p mech3ax-wasm
cp "${CARGO_TARGET_DIR:-target}/wasm32-unknown-unknown/release/mech3ax_wasm.wasm" "$OUT"
echo "wrote $OUT ($(wc -c < "$OUT") bytes)"
