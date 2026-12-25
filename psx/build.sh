#!/bin/sh
# Build the PSX-side code with newscc (Sony NEWS-OS 4.2.1R MIPS compilers 2.11, the BIOS's own compiler).
#   NEWSCC=<prefix>  (default: ~/scph5501/build/newscc)
# Outputs in build/psx/: stage0.bin (the 2 KB boot image) and mon0.bin (payload, loaded at 0x8000C160).
set -e
cd "$(dirname "$0")/.."
N=${NEWSCC:-$HOME/scph5501/build/newscc}
CC="env NEWSCC_TIME=0 $N/usr/bin/cc2.11 -c -EL -G 0 -Ipsx/include"
LD="env NEWSCC_TIME=0 $N/usr/bin/ld2.11 -N"
O=build/psx
mkdir -p $O $O/gen

# stage 0: runs in place from the window, linked at 0xBF000000, at most 2 KB
$CC -o $O/head.o psx/stage0/head.s
$CC -O2 -o $O/stage0.o psx/stage0/stage0.c
$LD -T bf000000 -e stage0_entry -o $O/stage0.out $O/head.o $O/stage0.o
python3 tools/ecoff.py bin $O/stage0.out $O/stage0.bin --base 0xBF000000 --max 0x800

# mon0: test payload in the kernel gap 0x8000C160..0x8000DFFF (bss included)
$CC -o $O/mon0_entry.o psx/mon0/entry.s
$CC -O2 -o $O/mon0_main.o psx/mon0/main.c
$LD -T 8000c160 -e mon_break -o $O/mon0.out $O/mon0_entry.o $O/mon0_main.o
python3 tools/ecoff.py bin $O/mon0.out $O/mon0.bin --base 0x8000C160 --limit 0x8000E000

# the monitor: kernel gap 0x8000C160..0x8000DFFF, bss (frame + 1 KB stack) included
$CC -o $O/mon_entry.o psx/mon/entry.s
$CC -O2 -o $O/mon.o psx/mon/mon.c
python3 tools/mkmonfont.py $O/gen/monfont.h psx/mon/mon.c   # the status screen's glyphs
$CC -O2 -I$O/gen -o $O/mon_screen.o psx/mon/screen.c
$LD -T 8000c160 -e mon_vector_debug -o $O/mon.out $O/mon_entry.o $O/mon.o $O/mon_screen.o
python3 tools/ecoff.py bin $O/mon.out $O/mon.bin --base 0x8000C160 --limit 0x8000E000

# disc boot loader: too big for the monitor's gap, so the host streams it with MON_DISCBOOT and the
# monitor calls it at 0x801F8000. Its sector buffer is 0x801FD000..0x801FD7FF, hence the limit.
$CC -o $O/discboot_entry.o psx/mon/discboot_entry.s
$CC -O2 -o $O/discboot.o psx/mon/discboot.c
$LD -T 801f8000 -e discboot_entry -o $O/discboot.out $O/discboot_entry.o $O/discboot.o
python3 tools/ecoff.py bin $O/discboot.out $O/discboot.bin --base 0x801F8000 --limit 0x801FD000
# the same loader logging every CD command to the board's EVENT register (PSX.disc_boot(log=True))
$CC -O2 -DDISCBOOT_LOG -o $O/discboot_log.o psx/mon/discboot.c
$LD -T 801f8000 -e discboot_entry -o $O/discboot_log.out $O/discboot_entry.o $O/discboot_log.o
python3 tools/ecoff.py bin $O/discboot_log.out $O/discboot_log.bin --base 0x801F8000 --limit 0x801FD000

# hello: the end-to-end test program (PS-X EXE at 0x80010000)
$CC -o $O/bios.o psx/lib/bios.s
$CC -o $O/gte.o psx/menu/gte.s
$CC -o $O/crt0.o psx/lib/crt0.s
$CC -O2 -o $O/hello.o psx/hello/main.c
$LD -T 80010000 -e _start -o $O/hello.out $O/crt0.o $O/hello.o $O/bios.o
python3 tools/mkexe.py $O/hello.out $O/hello.exe

# demo: visible test program (display on, bouncing square)
$CC -O2 -o $O/demo.o psx/demo/main.c
$LD -T 80010000 -e _start -o $O/demo.out $O/crt0.o $O/demo.o $O/bios.o
python3 tools/mkexe.py $O/demo.out $O/demo.exe

# Cirno's Perfect Boot Disc: the menu (PS-X EXE) and its disc image
python3 tools/mkfont.py $O/gen/font_data.h
python3 tools/mkfrogs.py $O/gen/frogs_data.h
for f in main gpu pad cd badapple license report bounce reboot spu save frogs mathclass; do
    $CC -O2 -I$O/gen -o $O/menu_$f.o psx/menu/$f.c
done
$LD -T 80010000 -e _start -o $O/menu.out $O/crt0.o $O/menu_main.o $O/menu_gpu.o $O/menu_pad.o \
    $O/menu_cd.o $O/menu_badapple.o $O/menu_license.o $O/menu_report.o $O/menu_bounce.o $O/menu_reboot.o $O/menu_spu.o $O/menu_save.o $O/menu_frogs.o $O/menu_mathclass.o $O/gte.o $O/bios.o
python3 tools/mkexe.py $O/menu.out $O/menu.exe

# Ice Knot: a GTE + SPU demo (psx/fx), built from the menu's GPU, pad and SPU runtime
python3 tools/mkfx.py $O/gen/fx_data.h
$CC -O2 -Ipsx/menu -I$O/gen -o $O/fx_main.o psx/fx/main.c
$CC -o $O/fx_gte3d.o psx/fx/gte3d.s
$LD -T 80010000 -e _start -o $O/fx.out $O/crt0.o $O/fx_main.o $O/menu_gpu.o $O/menu_pad.o $O/menu_spu.o \
    $O/fx_gte3d.o $O/bios.o
python3 tools/mkexe.py $O/fx.out $O/fx.exe
# Reboot's BIOS-menu path copies the shell over 0x80030000+: its own code must sit below that
$N/usr/bin/nm2.11 $O/menu.out | awk '/ (bios_shell|shell_hook)$/ { if ($1 >= "80030000") { print "menu: " $3 " at " $1 " would be overwritten by the BIOS shell copy"; exit 1 } }'
mkdir -p build/disc
# Bad Apple!! goes on the disc if its stream has been built (it takes a few minutes):
#   cc -O2 -o build/disc/xaenc tools/disc/xaenc.c
#   python3 tools/disc/mkstr.py <video> build/disc/badapple/badapple
BA=build/disc/badapple/badapple
EXTRA=""
if [ -f $BA.str ]; then
    EXTRA="--xafile BADAPPLE.STR=$BA.str --file BADAPPLE.IDX=$BA.idx --credits assets/credits/badapple.txt"
fi
# No --pad-to: on a SCPH-5501 both 50-minute padded burns failed at spin-up, while the same files unpadded,
# with the boot files at the hub, read flawlessly (2026-12-24).
python3 tools/disc/mkdisc.py build/disc/perfect.bin --exe $O/menu.exe --volume CIRNO_PERFECT $EXTRA
