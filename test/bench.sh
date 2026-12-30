#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Parrot Cart contributors
# Builds test/bench.c with the plugin's own flags a file: sh test/bench.sh OUT.elf
set -e
R=$(cd "$(dirname "$0")/.." && pwd)
D=$(mktemp -d "${TMPDIR:-/tmp}/zxbench.XXXXXX")
trap 'rm -rf "$D"' EXIT
S=$R/sdk/firmware/revc/sdk
cc="arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -march=armv8-m.main+fp+dsp -mfloat-abi=softfp -ffunction-sections -fdata-sections
    -DNDEBUG -DCVF_BACK_TO_BACK=1 -DCVF_CTRL2 -I$R/src -I$R/lib -I$R/lib/ay8910 -I$R/lib/arcade -I$S -I$R/tools/armcount -I$R/tools/armcount/include"
for f in src/disk.c src/fdc.c src/snap.c src/tape.c lib/ay2sn/ay2sn.c test/bench.c; do $cc -Os -c "$R/$f" -o "$D/$(basename "$f").o"; done
for f in src/specz80.c src/zx.c src/zxsnd.c lib/ay8910/ay8910.c; do $cc -O2 -c "$R/$f" -o "$D/$(basename "$f").o"; done
for f in src/zxvid.c lib/arcade/arclist.c lib/arcade/arcdac.c; do $cc -O3 -c "$R/$f" -o "$D/$(basename "$f").o"; done
$cc "$D"/*.o -nostartfiles -T "$R/tools/armcount/bench.ld" --specs=nosys.specs -Wl,--gc-sections -lm -o "$1"
