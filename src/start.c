// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// start.c -- see start.h.
#include "start.h"

#include <stdio.h>
#include <string.h>

#include "disk.h"
#include "snap.h"
#include "tape.h"
#include "typist.h"
#include "zx.h"

// a .tap says nothing of itself, but its blocks add up to its size
static bool is_tap(const uint8_t *d, uint32_t n) {
    uint32_t o = 0;
    int k = 0;
    while (o + 2 < n) {
        const uint32_t len = (uint32_t)(d[o] | d[o + 1] << 8);
        if (len < 2 || len > n - o - 2) return false;
        o += 2 + len;
        k++;
    }
    return k && o == n;
}

int file_kind(const uint8_t *d, uint32_t n) {
    if (n < 21) return FILE_NONE;
    if (disk_is_image(d, n)) return FILE_DISK;
    if (!memcmp(d, "ZXTape!\x1A", 8)) return FILE_TAPE;
    if (!memcmp(d, "ZXST", 4) || n == 49179 || n == 131103 || n == 147487) return snap_model(d, n) < 0 ? FILE_NONE : FILE_SNAP;
    if (is_tap(d, n)) return FILE_TAPE;
    return snap_model(d, n) < 0 ? FILE_NONE : FILE_SNAP;
}

int file_model(int kind, const uint8_t *d, uint32_t n, const char *name) {
    if (kind == FILE_DISK || kind == FILE_NONE) return ZX_PLUS3;
    if (kind == FILE_SNAP) return snap_model(d, n);
    if (tape_hardware()) return tape_hardware() == 128 ? ZX_128 : ZX_48;
    return strstr(name, "128") ? ZX_128 : ZX_48;
}

void start_type(int kind, int model, const catalog_t *c, int file) {
    char s[64];
    if (kind == FILE_DISK && model == ZX_PLUS3) {
        if (file < 0 && !c->boots && c->n) file = 0;
        if (file >= 0 && file < c->n) {                         // +3 BASIC, and LOAD "it"
            snprintf(s, sizeof s, TYPE_DOWN "\n" TYPE_WAIT TYPE_WAIT "load \"%s\"\n", c->f[file].name);
            typist_start(s, 200);
        } else {
            typist_start("\n", 200);                            // Loader
        }
    } else if (kind == FILE_TAPE) {
        if (model == ZX_48) typist_start("j\"\"\n", 110);
        else if (model == ZX_PLUS3) typist_start(TYPE_DOWN "\n" TYPE_WAIT TYPE_WAIT "load \"t:\": load \"\"\n", 200);
        else typist_start("\n", 150);                           // Tape Loader
    } else {
        typist_stop();
    }
}
