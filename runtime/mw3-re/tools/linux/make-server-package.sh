#!/usr/bin/env bash
# Builds the dedicated server and packs it for another Linux computer (x86-64):
#
#   tools/linux/make-server-package.sh BUILD_DIR OUTPUT.tar.gz
#
# The package holds no game files. Its programs need the C library of the computer that
# built them or a newer one, so build on the oldest system that is to host. Debian 12's own
# g++ 12 crashes while compiling this project; run the script with CXX=g++-11 there.
set -euo pipefail

if [ $# -ne 2 ]; then
  echo "Usage: $0 BUILD_DIR OUTPUT.tar.gz" >&2
  exit 2
fi
source_dir=$(cd "$(dirname "$0")/../.." && pwd)
build_dir=$1
output=$2

# The C++ library goes into the programs: the host may have an older one. The prefix map keeps
# this computer's folders out of them.
cmake -S "$source_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE=Release -DMW3_DEDICATED_ROUNDS=ON \
  -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$source_dir=." \
  -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc"
cmake --build "$build_dir" --parallel "${JOBS:-4}" --target mw3server mw3world

staging=$(mktemp -d)
trap 'rm -rf "$staging"' EXIT
package=$staging/mw3server
mkdir "$package"
install -m 755 "$build_dir/mw3server" "$build_dir/mw3world" "$package/"
strip "$package/mw3server" "$package/mw3world"
install -m 644 "$source_dir/docs/dedicated-server.example.toml" "$package/server.example.toml"
install -m 644 "$source_dir/docs/dedicated-server.md" "$package/README.md"
install -m 644 "$source_dir/tools/linux/mw3server.service" "$package/"
install -m 644 "$source_dir/third_party/enet/LICENSE" "$package/LICENSE-enet.txt"
install -m 644 "$source_dir/third_party/tomlplusplus/LICENSE" "$package/LICENSE-tomlplusplus.txt"
"$package/mw3server" --check-config "$package/server.example.toml"
tar -C "$staging" --owner=0 --group=0 -czf "$output" mw3server
echo "$output"
