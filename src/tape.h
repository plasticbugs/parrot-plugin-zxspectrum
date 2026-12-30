// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// tape.h -- a tape (.tap or .tzx): the ROM's loader is answered at once with
// the next block, and any other loader hears the real pulses.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "specz80.h"

bool tape_open(const uint8_t *data, uint32_t size);     // false: not a tape. data stays the caller's
void tape_close(void);
bool tape_in(void);
void tape_rewind(void);
int tape_blocks(void);
int tape_at(void);                      // the block it's at
void tape_go(int block);                // wound to there, stopped
int tape_hardware(void);                // the machine a .tzx asks for: 48, 128, or 0 (it doesn't say)
bool tape_playing(void);
bool tape_ear(uint64_t now);            // the signal now
void tape_play(bool on);
// the machine's (zx.c)
bool tape_trap(specz80_t *z);           // the ROM's loader was called
void tape_paged(void);                  // the memory changed: is that ROM there?
void tape_frame(void);                  // once a frame: starts for a loader, stops when nobody listens
#ifdef ZX_HOST
void tape_dump(void);
#endif
