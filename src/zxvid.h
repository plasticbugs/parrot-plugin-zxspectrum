// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// zxvid.h -- the Spectrum's picture on the console's Graphics II screen, dot
// for dot: a byte of dots and a byte of two colours for each line of each
// cell. Two pictures: the one being taken from the beam (zx.h), and the one
// the console is being brought to, by the bytes that differ from what its
// video RAM holds. Time the lists have over goes to writing that RAM again.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arcade/arcdac.h"
#include "arcade/arclist.h"

#define ZXVID_CELLS 6144

typedef struct {
    uint32_t pictures, same;            // pictures finished, and those among them with nothing to send
    uint32_t bytes, runs, heals;        // sent, and what of them only wrote the same again
    uint32_t lists, busy;               // lists, and those a picture was still being sent in at the end
} zxvid_stats_t;
extern zxvid_stats_t zxvid_stats;

void zxvid_init(void);                  // the tables, and zx.pix, zx.att, zx.lut
void zxvid_taken(void);                 // the machine's picture is whole (zx_picture)
bool zxvid_wants(void);                 // another can be taken (zx.want)
void zxvid_border(uint8_t c);           // the Spectrum's colour 0-7

// a picture of the plugin's own (a page): its 6144 bytes each, in the tables' order,
// drawn into the place of the one being taken (while zxvid_wants()), then
// zxvid_taken()
uint8_t *zxvid_pat(void);
uint8_t *zxvid_col(void);

// the next list, back to back with samples, or plain
size_t zxvid_pcm_list(uint8_t *buf, arc_dac_t *dac, const int16_t *s);
size_t zxvid_plain_list(uint8_t *buf, const uint8_t *psg, int n);
