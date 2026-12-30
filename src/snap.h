// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// snap.h -- snapshots: .z80 (versions 1 to 3), .sna (48K and 128K) and .szx,
// and the plugin's own saved state.
#pragma once
#include <stdbool.h>
#include <stdint.h>

int snap_model(const uint8_t *d, uint32_t n);   // the machine it needs (ZX_*), -1: not a snapshot
bool snap_load(const uint8_t *d, uint32_t n);   // after zx_init() with that machine

// the machine as it is now, the disk's and the tape's places with it
#define SNAP_STATE (512 * 266)                  // bytes at most: 133K
uint32_t snap_save(uint8_t *to);                // into SNAP_STATE bytes: how many it used
bool snap_restore(const uint8_t *d, uint32_t n);
int snap_state_model(const uint8_t *d);          // which machine one is of (-1: not one)
