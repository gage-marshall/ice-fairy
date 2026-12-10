#!/bin/sh
# Rebuild the emulator shim: PCSX-Redux at the pinned commit + pipe-cart.patch. The patch compiles the board
# firmware's own window/link code (../fw/src, via the src/core/fw symlink) into Redux, so the shim runs the same
# protocol code as the RP2350.
# Run:  emu/pcsx-redux/pcsx-redux -bios <bios.bin> -pipe [-pipe-port 6698] -interpreter -run
set -e
cd "$(dirname "$0")"
BASE=$(cat pcsx-redux.base)
if [ ! -d pcsx-redux ]; then
  git clone https://github.com/grumpycoders/pcsx-redux.git
  (cd pcsx-redux && git checkout "$BASE" && git submodule update --init --recursive --depth 1 --jobs 8)
fi
cd pcsx-redux
git apply --check ../pipe-cart.patch 2>/dev/null && git apply ../pipe-cart.patch || echo "patch already applied"
# brew install pkg-config capstone curl ffmpeg freetype libuv sdl3 zlib
export PKG_CONFIG_PATH=/opt/homebrew/opt/zlib/lib/pkgconfig:/opt/homebrew/opt/curl/lib/pkgconfig:$PKG_CONFIG_PATH
make -j"$(sysctl -n hw.ncpu)"
