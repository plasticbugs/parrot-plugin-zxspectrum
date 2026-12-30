// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// pages.h -- the plugin's own pages (32 x 24 letters) and the keyboard on
// the screen, drawn as bytes of dots and of colours like the Spectrum's
// picture (zxvid.h).
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { C_BLACK = 1, C_GREEN = 2, C_BLUE = 4, C_LBLUE = 5, C_CYAN = 7, C_RED = 8, C_YELLOW = 11, C_GREY = 14, C_WHITE = 15 };

void pg_clear(void);
void pg_text(int row, int col, uint8_t ink, uint8_t paper, const char *s);     // capitals (small letters become them), cut at the edge
void pg_bar(int row, uint8_t paper);                                            // a row's paper
void pg_draw(uint8_t *pat, uint8_t *col);                                       // the whole page, 6144 bytes each
uint32_t pg_version(void);              // changes with what's on the page

// ---- the keyboard: 6 rows of the screen --------------------------------------------------
#define KB_ROWS 6
void kb_move(int dx, int dy);
int kb_key(void);                       // the Spectrum's key under the mark (zx.h's K_*)
const char *kb_name(int key);           // a key's name
void kb_draw(int row, uint8_t *pat, uint8_t *col, const char *help, const uint8_t *down);   // from that row of the picture; down: zx.keys
