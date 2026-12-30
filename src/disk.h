// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// disk.h -- a disk as the drive sees it: each track the string of 2 us cells
// that turns under the head, from an SPS image (.ipf) or a sector image
// (.dsk, "MV - CPC" and "EXTENDED"). Sectors inside others, of odd sizes,
// with wrong IDs or checksums are then simply what is there.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define DISK_TRACKS 84
#define DISK_BLOCK  14336u              // a side of a track's place, with its marks: 28 sectors of the card
#define DISK_MARKS  120
#define DISK_CELLS  ((DISK_BLOCK - 512) * 8)
#define DISK_BYTES  (2 * DISK_TRACKS * DISK_BLOCK)

// a track's block. A mark is a place where the controller finds its three
// sync bytes: the cell after the byte that follows them << 8, and that byte.
typedef struct {
    uint32_t ncells;                    // 0: nothing recorded
    uint16_t nmarks;
    uint8_t weak_n, spare;
    struct { uint32_t from, to; } weak[2];  // cells that read as something else each time
    uint32_t mark[DISK_MARKS];
    uint32_t pad[2];
    uint8_t cells[DISK_BLOCK - 512];
} disk_track_t;

typedef struct {
    uint8_t *data;                      // DISK_BYTES (in the PSRAM on the cart), NULL: no disk
    uint8_t tracks, sides;
    bool wp;
    bool two_heads;                     // an 80-track image of both sides: a drive with two heads
    uint8_t flip;                       // 1: put in the other way up (a 3 inch disk has a side B)
    uint8_t dirty[2 * DISK_TRACKS / 8]; // a bit for each track changed: track * 2 + side
    uint32_t writes;                    // sectors written so far
} disk_t;

// The image into to (DISK_BYTES of it). task: called now and then. False: not one.
bool disk_open(disk_t *d, uint8_t *to, const uint8_t *image, uint32_t size, void (*task)(void));
bool disk_is_image(const uint8_t *image, uint32_t size);
void disk_blank(disk_t *d, uint8_t *to);    // an empty +3 data disk, 173K
static inline disk_track_t *disk_track(const disk_t *d, int t, int side) {
    return (disk_track_t *)(void *)(d->data + (uint32_t)(t * 2 + side) * DISK_BLOCK);
}
void disk_marks(disk_track_t *t);       // finds a track's marks again
uint16_t disk_crc(uint16_t crc, uint8_t v);

// a byte from cell c on (16 cells, the data bits of them), and one written
// there as MFM after a cell of value prev (returns its last cell)
uint8_t disk_byte(const disk_track_t *t, uint32_t c);
int disk_put(disk_track_t *t, uint32_t c, uint8_t v, int prev);
void disk_put_sync(disk_track_t *t, uint32_t c, uint16_t cells);
