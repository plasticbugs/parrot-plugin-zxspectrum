#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Parrot Cart contributors
# Builds test/host.c, the machine alone on a computer: sh test/host.sh OUT [flags]
set -e
R=$(cd "$(dirname "$0")/.." && pwd)
O=$1
shift
${CC:-cc} -std=gnu11 -O2 -Wall -Wextra -DZX_HOST "$@" -I"$R/src" -I"$R/lib" -I"$R/lib/ay8910" -I"$R/sdk/firmware/revc/sdk" \
    "$R/test/host.c" "$R/src/zx.c" "$R/src/specz80.c" "$R/src/zxsnd.c" "$R/src/fdc.c" "$R/src/disk.c" "$R/src/tape.c" "$R/src/snap.c" "$R/src/zxvid.c" "$R/src/start.c" "$R/src/catalog.c" "$R/src/typist.c" "$R/lib/arcade/arclist.c" "$R/lib/arcade/arcdac.c" \
    "$R/sdk/firmware/revc/sdk/swzip.c" "$R/lib/ay8910/ay8910.c" "$R/lib/ay2sn/ay2sn.c" -lm -o "$O"
