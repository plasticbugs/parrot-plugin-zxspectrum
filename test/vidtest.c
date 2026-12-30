// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// vidtest.c -- src/zxvid.c alone: pictures of every kind of change go out
// as lists into a model of the console's video RAM, and when a picture has
// all been sent, each of its dots there has the colour it should.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cvframes.h"
#include "zx.h"
#include "zxvid.h"

zx_t zx;
static uint8_t vram[0x4000], vreg[8];
static uint8_t pix[6144], att8[6144];   // a picture: each line of each cell, and its attribute
static uint32_t seed = 1;
static uint32_t rnd(void) { return seed = seed * 1664525u + 1013904223u, seed >> 8; }

static void play(const uint8_t *l, size_t n, uint32_t *t) {
    size_t i = 0;
    int ends = 0;
    *t = 0;
    while (ends < 2) {
        switch (l[i++]) {
        case 0: *t += ends++ ? 52 : 54; break;
        case 1: {
            const int k = l[i + 2], at = l[i] | (l[i + 1] & 0x3F) << 8;
            if (at + k > 0x1B01 && at < 0x2000) printf("FAIL: a run at %04X\n", at), exit(1);
            memcpy(vram + at, l + i + 3, (size_t)k);
            i += 3u + (size_t)k;
            *t += 106 + 31 * (uint32_t)k;
            break;
        }
        case 2: *t += 75 + 52u * l[i]; i += 1u + l[i]; break;
        case 3: vreg[l[i + 1] & 7] = l[i]; i += 2; *t += 114; break;
        default: printf("FAIL: a bad list\n"); exit(1);
        }
    }
    if (i != n || n > CVF_LIST_MAX) printf("FAIL: a list of %u bytes\n", (unsigned)n), exit(1);
}

int main(void) {
    static uint8_t list[CVF_LIST_MAX];
    static arc_dac_t dac;
    int16_t s[ARC_PCM_N];
    arc_dac_init(&dac);
    zxvid_init();
    memset(vram, 0xA5, sizeof vram);
    int whole = 0;
    uint32_t longest = 0, shortest = ~0u;
    for (int pic = 0; pic < 600; pic++) {
        const int kind = (int)(rnd() % 7);
        const int n = kind == 6 ? 0 : 1 << rnd() % 13;
        for (int i = 0; i < n; i++) {
            const int c = (int)(rnd() % 768), l = (int)(rnd() & 7);
            switch (kind) {
            case 0: pix[c * 8 + l] = (uint8_t)rnd(); break;
            case 1: memset(att8 + c * 8, (int)(rnd() & 0xFF), 8); break;
            case 2: pix[c * 8 + l] ^= 0xFF; break;
            case 3: att8[c * 8 + l] = (uint8_t)rnd(); break;
            case 4: memset(pix + c * 8, rnd() & 1 ? 0xFF : 0, 8); break;
            case 5: {                                           // ink and paper changed over, the dots with them
                const uint8_t a = att8[c * 8];
                for (int k = 0; k < 8; k++) pix[c * 8 + k] ^= 0xFF;
                memset(att8 + c * 8, (a & 0xC0) | (a & 7) << 3 | (a >> 3 & 7), 8);
                break;
            }
            }
        }
        const int flash = (int)(rnd() & 1);
        memcpy(zx.pix, pix, sizeof pix);
        for (int i = 0; i < 6144; i++) zx.att[i] = zx.lut[(flash ? 256 : 0) + att8[i]];
        static uint8_t col[6144];
        memcpy(col, zx.att, sizeof col);
        zxvid_border((uint8_t)(rnd() & 7));
        zxvid_taken();
        const uint32_t done = zxvid_stats.pictures;
        int lists = 0;
        while (zxvid_stats.pictures == done) {
            uint32_t t;
            for (int i = 0; i < ARC_PCM_N; i++) s[i] = pic & 8 ? (int16_t)rnd() : 0;
            size_t len;
            if (pic % 50 < 40) {
                len = zxvid_pcm_list(list, &dac, s);
                play(list, len, &t);
                if (t > longest) longest = t;
                if (t < shortest) shortest = t;
            } else {
                static const uint8_t off[4] = {0x9F, 0xBF, 0xDF, 0xFF};
                len = zxvid_plain_list(list, off, 4);
                play(list, len, &t);
            }
            if (++lists > 60) printf("FAIL: a picture that never ends\n"), exit(1);
        }
        for (int i = 0; i < 6144; i++) {
            const uint8_t p = vram[i], k = vram[0x2000 + i];
            for (int b = 7; b >= 0; b--) {
                const int is = p >> b & 1 ? k >> 4 : k & 15, want = pix[i] >> b & 1 ? col[i] >> 4 : col[i] & 15;
                if (is != want) {
                    printf("FAIL: picture %d, byte %d: colour %d, not %d\n", pic, i, is, want);
                    return 1;
                }
            }
        }
        whole++;
    }
    for (int i = 0; i < 768; i++)
        if (vram[0x1800 + i] != (uint8_t)i) printf("FAIL: the names\n"), exit(1);
    // ink and paper that differ never look the same
    for (int a = 0; a < 128; a++)
        if ((a & 7) != (a >> 3 & 7) && zx.lut[a] >> 4 == (zx.lut[a] & 15)) printf("FAIL: attribute %02X\n", a), exit(1);
    if (longest > ARC_PCM_LIST_T || shortest < ARC_PCM_LIST_T - 700) printf("FAIL: lists of %u to %u cycles\n", shortest, longest), exit(1);
    printf("  %d pictures, every dot right, lists of %u to %u cycles\n", whole, shortest, longest);
    return 0;
}
