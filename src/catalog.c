// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// catalog.c -- see catalog.h. The directory is +3DOS's as its manual gives it.
#include "catalog.h"

#include <string.h>

bool disk_sector(const disk_t *d, int track, int side, int r, uint8_t *to) {
    if (!d->data || track >= DISK_TRACKS) return false;
    const disk_track_t *t = disk_track(d, track, side);
    for (int i = 0; i < t->nmarks && i < DISK_MARKS; i++) {
        uint32_t c = t->mark[i] >> 8;
        if ((t->mark[i] & 0xFF) != 0xFE) continue;
        if (disk_byte(t, c + 32) != r || disk_byte(t, c + 48) != 2) continue;
        const uint32_t m = t->mark[i + 1 < t->nmarks ? i + 1 : 0];
        if ((m & 0xFF) != 0xFB && (m & 0xFF) != 0xF8) continue;
        c = m >> 8;
        for (int k = 0; k < 512; k++) to[k] = disk_byte(t, c + 16 * (uint32_t)k);
        return true;
    }
    return false;
}

static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

// how much a file's name is like the game's
static int alike(const char *file, const char *title) {
    int n = 0;
    while (file[n] && file[n] != '.' && file[n] != ' ') n++;
    int best = 0;
    for (int i = 0; title[i]; i++) {
        int k = 0;
        for (int j = i; title[j] && k < n; j++) {
            if (title[j] == ' ' || title[j] == '-' || title[j] == '\'') continue;
            if (upper(title[j]) != upper(file[k])) break;
            k++;
        }
        if (k > best) best = k;
    }
    return best;
}

void catalog_read(const disk_t *d, const char *title, catalog_t *c) {
    static uint8_t s[512], h[512];
    memset(c, 0, sizeof *c);
    if (!d->data) return;
    int base = 1, res = 1, side = d->two_heads ? 0 : d->flip;
    const disk_track_t *t0 = disk_track(d, 0, side);
    for (int i = 0; i < t0->nmarks && i < DISK_MARKS; i++)
        if ((t0->mark[i] & 0xFF) == 0xFE) {                     // (the CPC's two formats: sectors from &41 or &C1)
            const int r = disk_byte(t0, (t0->mark[i] >> 8) + 32);
            if (r > 0x40 && r < 0x4A) base = 0x41, res = 2;
            else if (r > 0xC0 && r < 0xCA) base = 0xC1, res = 0;
            break;
        }
    if (base == 1 && disk_sector(d, 0, side, 1, s)) {
        uint8_t sum = 0;
        for (int i = 0; i < 512; i++) sum = (uint8_t)(sum + s[i]);
        c->boots = sum == 3;
        if (s[5] && s[5] < 5 && s[3] == 9) res = s[5];
    }
    int score[CAT_MAX];
    for (int k = 0; k < 4; k++) {
        if (!disk_sector(d, res, side, base + k, s)) return;
        for (int e = 0; e < 16; e++) {
            const uint8_t *q = s + 32 * e;
            if (q[0] > 15 || q[12] || !q[16]) continue;
            char name[13];
            int n = 0;
            bool ok = true;
            for (int i = 1; i < 12; i++) {
                const char ch = (char)(q[i] & 0x7F);
                if (ch < 32 || ch > 126) ok = false;
                if (i == 9 && ch != ' ') name[n++] = '.';
                if (ch != ' ') name[n++] = ch;
            }
            name[n] = 0;
            if (!ok || !n) continue;
            // its first 128 bytes: +3DOS's own header, if it has one
            const int sec = q[16] * 2;
            if (!disk_sector(d, res + sec / 9, side, base + sec % 9, h) || memcmp(h, "PLUS3DOS\x1A", 9) || h[15] != 0) continue;
            const uint16_t line = (uint16_t)(h[18] | h[19] << 8);
            if (!strcmp(name, "DISK")) c->boots = true;
            const int sc = alike(name, title) * 4 + (line < 32768 ? 2 : 0) - (int)c->n;
            if (c->n == CAT_MAX) continue;
            int at = c->n++;
            while (at > 0 && score[at - 1] < sc) {
                c->f[at] = c->f[at - 1];
                score[at] = score[at - 1];
                at--;
            }
            strcpy(c->f[at].name, name);
            c->f[at].line = line;
            score[at] = sc;
        }
    }
}
