// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// store.h -- the card: the Spectrum's ROMs, the game's files (zipped or
// not), what it writes on its disks, saved states, and each game's settings.
// From the Amstrad CPC plugin's.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "disk.h"

#define HOME "/ZX Spectrum"

bool store_start(void);                 // the card and its file system: false if there's none
const char *store_error(void);          // why the last thing didn't work (a line of the screen)

// ---- the ROMs ----------------------------------------------------------------------------
void store_scan_roms(void);             // looks for them in /BIOS and the plugin's folder
bool store_has_rom(int model);          // ZX_*
// a machine's: its last two, that games use, into fast (32K), a +3's others into the PSRAM
const uint8_t *const *store_rom(int model, uint8_t *fast);  // NULL: it isn't all there
const char *store_bad_rom(void);        // a file with a ROM's name that isn't one: what's wrong ("" for none)

// ---- the game's files --------------------------------------------------------------------
#define STORE_SET 12
typedef struct {
    char name[64];
    uint32_t clus, size;
    bool contig, blank;                 // blank: the disk to save on
} store_file_t;
extern char store_folder[256], store_name[256];     // the game opened: where, and its name
extern store_file_t store_set[STORE_SET + 1];       // its disks or tapes (names alike up to "(Disk")
extern int store_nset, store_in;        // how many, and which one is in (-1: none)
extern int store_kind;                  // FILE_*
extern const uint8_t *store_data;       // a tape's or a snapshot's bytes
extern uint32_t store_size;
bool store_open(void);                  // the file the menu opened
bool store_scan(void);                  // looks for the game's other files, some of the folder each call: true when done
bool store_insert(int i);               // file i of the set
// Writes: a disk that changed is kept in a file beside its image, NAME.sav,
// and the image itself is never written.
void store_step(uint32_t now_us);       // often: writes what changed, a sector at a time, once the disk has rested
void store_flush(void);                 // all of it now
bool store_unsaved(void);

// ---- saved states: NAME.state, one for each game --------------------------------------------
bool store_state_save(void);
const uint8_t *store_state_load(void);  // its bytes (snap.h's), NULL: none

// ---- settings, one for each game -----------------------------------------------------------
typedef struct {
    uint32_t hash;                      // of the game's name (0: an empty place)
    uint8_t model;                      // 0 as the file says, else ZX_* + 1
    uint8_t sound;                      // 0 samples, 1 the console's tones
    uint8_t stick, stick2;              // STICK_*
    uint8_t own[5];                     // the stick's own keys + 1: up right down left fire
    uint8_t fire2;                      // the right fire's key + 1 (0: the stick's)
    uint8_t key[10];                    // the Spectrum's key for each digit of the keypad + 1 (0: the digit's)
    uint8_t start;                      // the disk's program it starts with + 1 (0: as the disk does)
    uint8_t spare[7];
} store_opts_t;                         // 32 bytes
extern store_opts_t opts;
void store_opts_load(void);             // for store_name
void store_opts_save(void);             // if they changed
