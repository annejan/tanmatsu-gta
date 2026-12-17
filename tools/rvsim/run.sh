#!/bin/sh
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Draws captured frames with the rasteriser as the badge's compiler makes it,
# in the simulator, and on the PC, whose picture (replay.ppm) has the same sum.
# Usage: tools/rvsim/run.sh FRAME.bin...   (build/rvsim/ gets the programs)
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
GCC=${RV_GCC:-$(ls -d "$HOME"/.espressif/tools/riscv32-esp-elf/esp-15*/riscv32-esp-elf/bin | tail -1)/riscv32-esp-elf-g++}
out=$ROOT/build/rvsim.d; src=$ROOT/tools/rvsim
SOURCE=${SOURCE:-$ROOT/engine/openrw/rwengine/src/render/SoftRasterizer.cpp}
INC="-I $ROOT/engine/openrw/rwengine/src -I $ROOT/engine/openrw/rwengine/include"
mkdir -p "$out"
[ "$out/rvsim" -nt "$src/rvsim.c" ] || gcc -O2 -fno-strict-aliasing -o "$out/rvsim" "$src/rvsim.c" -lm
"$GCC" -std=gnu++17 -O2 -march=rv32imafc_zicsr_zifencei -mabi=ilp32f -fno-jump-tables \
    -fno-tree-switch-conversion -fno-exceptions -fno-rtti -fno-threadsafe-statics -ffunction-sections \
    -nostartfiles -Wl,-Ttext-segment=0x10000000 -Wl,--gc-sections -Wl,-e,_start -DRW_TANMATSU \
    $INC "$src/replay.cpp" "$SOURCE" -o "$out/replay.elf"
g++ -std=gnu++17 -O2 $INC "$src/replay.cpp" "$SOURCE" -o "$out/replay"
cd "$out"
for frame; do
    echo "== $(basename "$frame")"
    ./replay "$frame" | tr '\n' ' '; echo
    ./rvsim replay.elf "$frame" > run.txt
    grep -v '^F' run.txt | tr '\n' ' '; echo
    grep '^F' run.txt | sort -k2 -rn | head -"${TOP:-14}" | "${GCC%g++}c++filt" | sed 's/soft:://g; s/Batch::WaitingState const&.*//' | cut -c1-110
done
