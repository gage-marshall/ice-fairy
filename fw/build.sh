#!/bin/sh
# Build the board firmware (drag the UF2 onto the board's USB drive, or psx_flash_firmware):
#   fw/build.sh            both targets
#   fw/build.sh rp2350     build/fw/psx_pio.uf2          (Waveshare RP2350-Plus, Pico 2)
#   fw/build.sh rp2040     build/fw/psx_pio_rp2040.uf2   (Pico, RP2040-Plus)
set -e
cd "$(dirname "$0")"
T=$(cd .toolchain && pwd)
export PICO_SDK_PATH="$T/pico-sdk"
export PICO_TOOLCHAIN_PATH="$(ls -d "$T"/arm-gnu-toolchain-*/ | head -1)"
python3 ../tools/gen.py > /dev/null                 # refresh src/pins_gen.h from the board's GPIO map

build() {   # chip, build dir
    cmake -S . -B "$2" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSX_CHIP="$1" > /dev/null
    ninja -C "$2"
}
case "${1:-all}" in
    rp2350|all) build rp2350 ../build/fw; ls -la ../build/fw/psx_pio.uf2 ;;
esac
case "${1:-all}" in
    rp2040|all) build rp2040 ../build/fw-rp2040
                cp ../build/fw-rp2040/psx_pio.uf2 ../build/fw/psx_pio_rp2040.uf2 2>/dev/null ||
                    { mkdir -p ../build/fw; cp ../build/fw-rp2040/psx_pio.uf2 ../build/fw/psx_pio_rp2040.uf2; }
                ls -la ../build/fw/psx_pio_rp2040.uf2 ;;
esac
