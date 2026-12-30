// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// typist.c -- see typist.h.
#include "typist.h"

#include <stdint.h>
#include <string.h>

#include "zx.h"

static const uint8_t LETTERS[26] = {K_A, K_B, K_C, K_D, K_E, K_F, K_G, K_H, K_I, K_J, K_K, K_L, K_M,
                                    K_N, K_O, K_P, K_Q, K_R, K_S, K_T, K_U, K_V, K_W, K_X, K_Y, K_Z};
static const uint8_t DIGITS[10] = {K_0, K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9};
// what SYMBOL SHIFT gives
static const struct { char c; uint8_t key; } SYMBOLS[] = {
    {'!', K_1}, {'@', K_2}, {'#', K_3}, {'$', K_4}, {'%', K_5}, {'&', K_6}, {'\'', K_7}, {'(', K_8}, {')', K_9}, {'_', K_0},
    {'<', K_R}, {'>', K_T}, {';', K_O}, {'"', K_P}, {'^', K_H}, {'-', K_J}, {'+', K_K}, {'=', K_L}, {':', K_Z},
    {'?', K_C}, {'/', K_V}, {'*', K_B}, {',', K_N}, {'.', K_M},
};

int zx_char_key(int c, int *shift) {
    *shift = -1;
    if (c >= 'a' && c <= 'z') return LETTERS[c - 'a'];
    if (c >= '0' && c <= '9') return DIGITS[c - '0'];
    if (c == ' ') return K_SPACE;
    if (c == '\n') return K_ENTER;
    if (c >= 'A' && c <= 'Z') {
        *shift = K_CAPS;
        return LETTERS[c - 'A'];
    }
    if (c == TYPE_DOWN[0]) {
        *shift = K_CAPS;
        return K_6;
    }
    *shift = K_SYM;
    for (unsigned i = 0; i < sizeof SYMBOLS / sizeof *SYMBOLS; i++)
        if (SYMBOLS[i].c == c) return SYMBOLS[i].key;
    *shift = -1;
    return -1;
}

static char text[64];
static int at, wait, step, down, with;

void typist_start(const char *t, int w) {
    memset(text, 0, sizeof text);
    strncpy(text, t, sizeof text - 1);
    at = step = 0;
    wait = w;
    down = with = -1;
}
void typist_stop(void) { typist_start("", 0); }

bool typist_busy(void) { return text[at] || down >= 0; }

void typist_frame(void) {
    if (!typist_busy()) return;
    if (wait) {
        wait--;
        return;
    }
    if (text[at] == TYPE_WAIT[0]) {
        at++;
        wait = 25;
        return;
    }
    // four frames down, four up; the shift a frame before its key
    if (step == 0) {
        down = zx_char_key((uint8_t)text[at], &with);
        if (with >= 0) zx_key(with, true);
    } else if (step == 1) {
        if (down >= 0) zx_key(down, true);
    } else if (step == 5) {
        if (down >= 0) zx_key(down, false);
    } else if (step == 6) {
        if (with >= 0) zx_key(with, false);
        down = with = -1;
        at++;
    }
    step = (step + 1) % 9;
    if (!step) wait = 0;
}
