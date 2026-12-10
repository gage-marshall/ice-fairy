#!/bin/sh
# Check a BIN's EDC/ECC with PCSX-Redux's iec-60908b (emu/pcsx-redux must be cloned).
set -e
cd "$(dirname "$0")/../.."
T=emu/pcsx-redux/third_party/iec-60908b
mkdir -p build/disc
cc -O2 -I$T tools/disc/edccheck.c $T/edcecc.c $T/correct.c $T/tables.c -o build/disc/edccheck
build/disc/edccheck "$@"
