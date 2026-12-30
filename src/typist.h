// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// typist.h -- types on the Spectrum's keyboard: what starts a tape or a
// disk. Keys go down and up as a person's would.
#pragma once
#include <stdbool.h>

#define TYPE_WAIT "\x01"                // half a second
#define TYPE_DOWN "\x02"                // the cursor key

int zx_char_key(int c, int *shift);     // the key that types a character (ASCII), or -1; shift: K_CAPS, K_SYM or -1
void typist_start(const char *text, int wait);  // after `wait` frames; '\n' is ENTER
void typist_frame(void);                // once a frame of the Spectrum's
bool typist_busy(void);
void typist_stop(void);
