// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// pages.c -- see pages.h. From the Amstrad CPC plugin's.
#include "pages.h"

#include <stdio.h>
#include <string.h>

#include "font8.h"
#include "zx.h"

static char ch[24][32];
static uint8_t clr[24][32];             // ink << 4 | paper
static uint32_t version = 1;

uint32_t pg_version(void) { return version; }

void pg_clear(void) {
    memset(ch, ' ', sizeof ch);
    memset(clr, C_WHITE << 4 | C_BLACK, sizeof clr);
    version++;
}

void pg_text(int row, int col, uint8_t i, uint8_t p, const char *s) {
    if (row < 0 || row > 23) return;
    for (; *s && col < 32; s++, col++) {
        if (col < 0) continue;
        char c = *s >= 'a' && *s <= 'z' ? (char)(*s - 32) : *s;
        if (c < 32 || c > 95) c = '?';
        ch[row][col] = c;
        clr[row][col] = (uint8_t)(i << 4 | p);
    }
    version++;
}

void pg_bar(int row, uint8_t p) {
    for (int c = 0; c < 32; c++) clr[row][c] = (uint8_t)(C_WHITE << 4 | p);
    version++;
}

// the menu's letters, and the Spectrum's signs that they leave out
static const uint8_t *letter(int c) {
    static const struct { char c; uint8_t g[8]; } MORE[] = {
        {'"', {0x00, 0x36, 0x36, 0x24, 0x00, 0x00, 0x00, 0x00}}, {'@', {0x00, 0x3C, 0x66, 0x6E, 0x6E, 0x60, 0x3E, 0x00}},
        {'^', {0x00, 0x18, 0x3C, 0x66, 0x00, 0x00, 0x00, 0x00}}, {'_', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x00}},
        {'=', {0x00, 0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00}}, {'<', {0x00, 0x0C, 0x18, 0x30, 0x18, 0x0C, 0x00, 0x00}},
        {'>', {0x00, 0x30, 0x18, 0x0C, 0x18, 0x30, 0x00, 0x00}}, {'$', {0x18, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x18, 0x00}},
        {'%', {0x00, 0x62, 0x64, 0x08, 0x10, 0x26, 0x46, 0x00}}, {';', {0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x30, 0x00}},
        {'[', {0x00, 0x1C, 0x30, 0x78, 0x30, 0x30, 0x7E, 0x00}},    // (a pound sign)
    };
    for (unsigned i = 0; i < sizeof MORE / sizeof *MORE; i++)
        if (MORE[i].c == c) return MORE[i].g;
    return font8[(c >= 32 && c < 96 ? c : '?') - 32];
}

static void cell(uint8_t *pat, uint8_t *col, int row, int x, int c, uint8_t ink_paper) {
    const int o = (row * 32 + x) * 8;
    memcpy(pat + o, letter(c), 8);
    memset(col + o, ink_paper, 8);
}

void pg_draw(uint8_t *pat, uint8_t *col) {
    for (int r = 0; r < 24; r++)
        for (int c = 0; c < 32; c++) cell(pat, col, r, c, ch[r][c], clr[r][c]);
}

// ---- the keyboard -------------------------------------------------------------------------
typedef struct { uint8_t w, key; const char *name; } kb_t;      // w: in letters, the last of them the gap
static const kb_t KB[4][10] = {
    {{3, K_1, " 1"}, {3, K_2, " 2"}, {3, K_3, " 3"}, {3, K_4, " 4"}, {3, K_5, " 5"}, {3, K_6, " 6"}, {3, K_7, " 7"}, {3, K_8, " 8"}, {3, K_9, " 9"}, {3, K_0, " 0"}},
    {{3, K_Q, " Q"}, {3, K_W, " W"}, {3, K_E, " E"}, {3, K_R, " R"}, {3, K_T, " T"}, {3, K_Y, " Y"}, {3, K_U, " U"}, {3, K_I, " I"}, {3, K_O, " O"}, {3, K_P, " P"}},
    {{3, K_A, " A"}, {3, K_S, " S"}, {3, K_D, " D"}, {3, K_F, " F"}, {3, K_G, " G"}, {3, K_H, " H"}, {3, K_J, " J"}, {3, K_K, " K"}, {3, K_L, " L"}, {4, K_ENTER, "ENT"}},
    {{4, K_CAPS, "CAP"}, {3, K_Z, " Z"}, {3, K_X, " X"}, {3, K_C, " C"}, {3, K_V, " V"}, {3, K_B, " B"}, {3, K_N, " N"}, {3, K_M, " M"}, {4, K_SYM, "SYM"}, {3, K_SPACE, "SP"}},
};
// what the 48K's BASIC makes of a key: at a line's start (a digit: with CAPS SHIFT), and with SYMBOL SHIFT
static const char *const WORD[4][10] = {
    {"EDIT", "CAPS LOCK", "TRUE VIDEO", "INV VIDEO", "LEFT", "DOWN", "UP", "RIGHT", "GRAPHICS", "DELETE"},
    {"PLOT", "DRAW", "REM", "RUN", "RANDOMIZE", "RETURN", "IF", "INPUT", "POKE", "PRINT"},
    {"NEW", "SAVE", "DIM", "FOR", "GO TO", "GO SUB", "LOAD", "LIST", "LET", ""},
    {"", "COPY", "CLEAR", "CONTINUE", "CLS", "BORDER", "NEXT", "PAUSE", "", "BREAK"},
};
static const char *const SYM[4][10] = {
    {"!", "@", "#", "$", "%", "&", "'", "(", ")", "_"},
    {"<=", "<>", ">=", "<", ">", "AND", "OR", "AT", ";", "\""},
    {"STOP", "NOT", "STEP", "TO", "THEN", "^", "-", "+", "=", ""},
    {"", ":", "[", "?", "/", "*", ",", ".", "", ""},
};
static int kr = 2, kc = 9;

int kb_key(void) { return KB[kr][kc].key; }

const char *kb_name(int key) {
    if (key == K_ENTER) return "ENTER";
    if (key == K_SPACE) return "SPACE";
    if (key == K_CAPS) return "CAPS SHIFT";
    if (key == K_SYM) return "SYMBOL SHIFT";
    for (int r = 0; r < 4; r++)
        for (int i = 0; i < 10; i++)
            if (KB[r][i].key == key) return KB[r][i].name + 1;
    return "";
}

void kb_move(int dx, int dy) {
    kc = (kc + dx + 10) % 10;
    kr = (kr + dy + 4) % 4;
}

static void line(uint8_t *pat, uint8_t *col, int row, const char *s, uint8_t ink) {
    for (int c = 0; c < 32; c++) {
        cell(pat, col, row, c, *s ? *s : ' ', (uint8_t)(ink << 4 | C_BLACK));
        if (*s) s++;
    }
}

void kb_draw(int row, uint8_t *pat, uint8_t *col, const char *help, const uint8_t *down) {
    for (int r = 0; r < 4; r++) {
        int x = 0;
        for (int i = 0; i < 10; i++) {
            const kb_t *k = &KB[r][i];
            const bool here = r == kr && i == kc, held = !(down[k->key / 5] >> (k->key % 5) & 1);
            const uint8_t p = here ? C_YELLOW : held ? C_GREEN : C_BLUE, t = here || held ? C_BLACK : C_WHITE;
            const char *s = k->name;
            for (int c = 0; c < k->w; c++, x++) {
                cell(pat, col, row + r, x, *s ? *s : ' ', (uint8_t)(t << 4 | p));
                if (*s) s++;
                const int o = ((row + r) * 32 + x) * 8;
                if (c == k->w - 1)      // the gap to the next one
                    for (int y = 0; y < 7; y++) pat[o + y] = 1, col[o + y] = (uint8_t)(C_BLACK << 4 | p);
                pat[o + 7] = 0;
                col[o + 7] = C_BLACK << 4 | C_BLACK;
            }
        }
        for (; x < 32; x++) cell(pat, col, row + r, x, ' ', C_BLACK << 4 | C_BLACK);
    }
    char s[33];
    const char *w = WORD[kr][kc], *y = SYM[kr][kc];
    snprintf(s, sizeof s, "%s%s%s%s%s", kb_name(kb_key()), *w ? kr ? "  " : "  CAPS: " : "", w, *y ? "  SYM: " : "", y);
    line(pat, col, row + 4, s, C_WHITE);
    line(pat, col, row + 5, help, C_GREY);
}
