// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// catalog.h -- what is on a +3 disk: whether it starts by itself, and the
// BASIC programs it has.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "disk.h"

#define CAT_MAX 32
typedef struct {
    bool boots;                         // it has a boot sector, or a program called DISK
    int n;                              // BASIC programs: the likeliest to be the game's first
    struct { char name[13]; uint16_t line; } f[CAT_MAX];    // line: 32768 or more, it doesn't start by itself
} catalog_t;

bool disk_sector(const disk_t *d, int track, int side, int r, uint8_t *to);     // a sector of 512 bytes
void catalog_read(const disk_t *d, const char *title, catalog_t *c);
