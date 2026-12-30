// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// zxsnd.h -- the beeper and the AY on the console's sound chip: as samples
// through its three tones used as a DAC, or as tones of its own.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define ZXSND_RING 1024                 // samples waiting, at most (a power of 2)

void zxsnd_init(uint32_t list_t, uint32_t per_list);    // the samples: per_list of them every list_t console cycles
void zxsnd_reset(void);                 // after zx_init()
void zxsnd_beeper(uint8_t fe);          // from zx.c: port FE is about to change to this
void zxsnd_run(void);                   // the sound up to now, into the ring
int zxsnd_take(int16_t *s, int n);      // n samples for a list (fewer waiting: down to rest); returns how many there were
void zxsnd_drop(void);                  // forget what's waiting (after a fast loading)
int zxsnd_waiting(void);
void zxsnd_frame(void);                 // once a list
bool zxsnd_busy(void);                  // the beeper or samples are heard now: tones can't play those
int zxsnd_tones(uint8_t *psg);          // the AY as the console's own tones, for a frame: up to 16 bytes
