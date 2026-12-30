// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// tape.c -- see tape.h. The .tzx blocks are written from the format's
// public description (TZX 1.20).
#include "tape.h"

#include <string.h>

#include "zx.h"
#include "zxsnd.h"

#define BLOCKS 512
#define LOADER 0x0556                   // LD-BYTES in the 48K's ROM: A the flag, IX where, DE how many, carry to load

static const uint8_t *d;
static uint32_t size;
static bool tzx;
static uint32_t at[BLOCKS];
static int nblock, cur;
static bool playing, level;
static bool by_us;                      // started here, not by hand: it stops here too
static uint64_t edge_t;                 // when the level changes next
static int quiet;                       // frames nobody has listened

// what is being played: pulses first, then bits
typedef struct {
    uint32_t pilot, pilot_n;            // a tone, pulses left
    uint16_t pulse[256];                // then these
    int npulse, ipulse;
    const uint8_t *bits;
    uint32_t nbits, ibit;               // then bits, each two pulses
    uint8_t half;
    uint16_t zero, one;
    uint16_t direct;                    // or a level for this long each
    uint32_t pause_ms;
    bool paused;
} play_t;
static play_t p;
static uint32_t loop_at, loop_n;

static uint32_t le16(uint32_t o) { return o + 1 < size ? (uint32_t)(d[o] | d[o + 1] << 8) : 0; }
static uint32_t le24(uint32_t o) { return le16(o) | (o + 2 < size ? (uint32_t)d[o + 2] << 16 : 0); }
static uint32_t le32(uint32_t o) { return le16(o) | le16(o + 2) << 16; }

static uint32_t block_len(uint32_t o) {     // a whole block, with its ID
    if (!tzx) return 2 + le16(o);
    const uint32_t b = o + 1;
    switch (d[o]) {
    case 0x10: return 5 + le16(b + 2);
    case 0x11: return 0x13 + le24(b + 0x0F);
    case 0x12: return 5;
    case 0x13: return 2 + 2u * d[b];
    case 0x14: return 0x0B + le24(b + 7);
    case 0x15: return 9 + le24(b + 5);
    case 0x20: case 0x23: case 0x24: return 3;
    case 0x21: case 0x30: return 2 + (uint32_t)d[b];
    case 0x22: case 0x25: case 0x27: return 1;
    case 0x26: return 3 + 2 * le16(b);
    case 0x28: case 0x32: return 3 + le16(b);
    case 0x31: return 3 + (uint32_t)d[b + 1];
    case 0x33: return 2 + 3u * d[b];
    case 0x34: return 9;
    case 0x35: return 0x15 + le32(b + 0x10);
    case 0x5A: return 10;
    default: return 5 + le32(b);        // (the rest say their length first)
    }
}

bool tape_open(const uint8_t *data, uint32_t n) {
    tape_close();
    d = data;
    size = n;
    tzx = n > 10 && !memcmp(data, "ZXTape!\x1A", 8);
    uint32_t o = tzx ? 10 : 0;
    if (!tzx) {                                     // a .tap: its blocks must add up
        if (n < 4 || le16(0) < 2) return false;
        if (le16(0) + 2 > n) return false;
    }
    while (o + 1 < n && nblock < BLOCKS) {
        const uint32_t len = block_len(o);
        if (!tzx && len < 3) break;
        at[nblock++] = o;
        if (len > n - o) break;
        o += len;
    }
    tape_paged();
    return nblock > 0;
}
void tape_close(void) {
    d = NULL;
    nblock = cur = 0;
    playing = level = false;
    loop_n = 0;
    tape_paged();
}
bool tape_in(void) { return d != NULL; }
bool tape_playing(void) { return playing; }
int tape_blocks(void) { return nblock; }
int tape_at(void) { return cur; }
void tape_go(int b) {
    playing = false;
    cur = b < 0 ? 0 : b > nblock ? nblock : b;
    memset(&p, 0, sizeof p);
}
int tape_hardware(void) {
    int is = 0;
    for (int i = 0; tzx && i < nblock; i++) {
        const uint32_t o = at[i];
        if (d[o] != 0x33 || o + 2 + 3u * d[o + 1] > size) continue;
        for (int k = 0; k < d[o + 1]; k++) {        // a kind of machine, which, and how it gets on with it
            const uint8_t *e = d + o + 2 + 3 * k;
            if (e[0]) continue;
            if ((e[1] == 3 && e[2] == 1) || (e[1] < 3 && e[2] == 3)) return 128;
            if ((e[1] >= 3 && e[1] < 6 && e[2] == 3) || (e[1] < 3 && e[2] < 2)) is = 48;
        }
    }
    return is;
}
void tape_rewind(void) { tape_go(0); }
void tape_play(bool on) {
    if (on == playing || !d) return;
    playing = on && cur < nblock;
    by_us = false;
    memset(&p, 0, sizeof p);
    edge_t = zx_now();
    quiet = 0;
}

// the block being played, if it had hardly begun, is the next one again
static void back_up(void) {
    if (cur && !p.ibit && (p.pilot_n || p.nbits)) cur--;
}

// ---- the ROM's loader ----------------------------------------------------------------------
void tape_paged(void) {                 // the trap is set only while the 48K's ROM is there, and a tape in
    const uint8_t *r = zx.z.rb[0];
    static const uint8_t SIG[8] = {0x14, 0x08, 0x15, 0xF3, 0x3E, 0x0F, 0xD3, 0xFE};
    zx.z.trap_pc = d && r && !zx.z.wb[0] && !memcmp(r + LOADER, SIG, 8) ? LOADER : ~0u;
}

// block cur's bytes if it is one the ROM can load (false: it isn't)
static bool rom_block(uint32_t *from, uint32_t *n) {
    const uint32_t o = at[cur];
    if (!tzx) {
        *from = o + 2;
        *n = le16(o);
    } else if (d[o] == 0x10) {
        *from = o + 5;
        *n = le16(o + 3);
    } else if (d[o] == 0x11 && le16(o + 1) > 1900 && le16(o + 1) < 2400 && le16(o + 7) > 700 && le16(o + 7) < 1000 && le16(o + 9) > 1400 && le16(o + 9) < 2000) {
        *from = o + 0x13;
        *n = le24(o + 0x10);
    } else {
        return false;
    }
    if (*from > size) return false;
    if (*n > size - *from) *n = size - *from;
    return *n > 0;
}
static bool no_sound(void) {            // a block with nothing on the tape itself
    if (!tzx) return false;
    const uint8_t id = d[at[cur]];
    return id == 0x20 || id == 0x21 || id == 0x22 || (id >= 0x28 && id != 0x2B);
}

bool tape_trap(specz80_t *z) {
    if (!d) return false;
    if (playing && by_us) {             // it was running on for a loader: that one is done
        back_up();
        tape_play(false);
    }
    if (playing) return false;
    while (cur < nblock && no_sound()) cur++;
    uint32_t from, n;
    if (cur >= nblock || !rom_block(&from, &n)) return false;
    cur++;
    const bool load = z->af.b.l & 1;
    uint16_t to = z->ix.w, left = z->de.w;
    uint8_t x = d[from];
    bool ok = x == z->af.b.h;
    uint32_t i = 1;
    if (ok) {
        while (left && i < n) {
            const uint8_t v = d[from + i++];
            x ^= v;
            if (load) {
                if (z->wb[to >> 14]) z->wb[to >> 14][to & 0x3FFF] = v;
            } else if (z->rb[to >> 14][to & 0x3FFF] != v) {
                ok = false;
                break;
            }
            to++;
            left--;
        }
        if (left || i >= n) ok = false;
        else if (ok) ok = (x ^ d[from + i]) == 0;
    }
    z->ix.w = to;
    z->de.w = left;
    z->af.b.h = 0;
    z->hl.b.h = ok ? 0 : 1;
    z->af.b.l = ok ? 0x01 : 0x00;       // carry: it loaded
    z->iff1 = z->iff2 = 0;
    z->pc.w = 0x053F;                   // SA/LD-RET, as the loader returns to
    z->t += 20;
    return true;
}

// ---- pulses -----------------------------------------------------------------------------------
static void standard(uint32_t from, uint32_t n, uint32_t pause) {
    p.pilot = 2168;
    p.pilot_n = from < size && d[from] < 128 ? 8063 : 3223;
    p.pulse[0] = 667;
    p.pulse[1] = 735;
    p.npulse = 2;
    p.zero = 855;
    p.one = 1710;
    p.bits = d + from;
    p.nbits = n * 8;
    p.pause_ms = pause;
}

// Set up the next block that has something on it. False: the end, or a stop.
static bool next_block(void) {
    memset(&p, 0, sizeof p);
    for (int guard = 0; guard < 4 * BLOCKS; guard++) {
        if (cur >= nblock) return false;
        const uint32_t o = at[cur++], b = o + 1;
        if (o + block_len(o) > size) return false;
        if (!tzx) {
            standard(o + 2, le16(o), 1000);
            return true;
        }
        switch (d[o]) {
        case 0x10: standard(b + 4, le16(b + 2), le16(b)); return true;
        case 0x11:
            p.pilot = le16(b);
            p.pulse[0] = (uint16_t)le16(b + 2);
            p.pulse[1] = (uint16_t)le16(b + 4);
            p.npulse = 2;
            p.zero = (uint16_t)le16(b + 6);
            p.one = (uint16_t)le16(b + 8);
            p.pilot_n = le16(b + 10);
            p.nbits = le24(b + 15) * 8 - (d[b + 12] ? 8 - d[b + 12] : 0);
            p.pause_ms = le16(b + 13);
            p.bits = d + b + 18;
            return true;
        case 0x12:
            p.pilot = le16(b);
            p.pilot_n = le16(b + 2);
            return true;
        case 0x13:
            p.npulse = d[b];
            for (int i = 0; i < p.npulse; i++) p.pulse[i] = (uint16_t)le16(b + 1 + 2 * (uint32_t)i);
            return true;
        case 0x14:
            p.zero = (uint16_t)le16(b);
            p.one = (uint16_t)le16(b + 2);
            p.nbits = le24(b + 7) * 8 - (d[b + 4] ? 8 - d[b + 4] : 0);
            p.pause_ms = le16(b + 5);
            p.bits = d + b + 10;
            return true;
        case 0x15:
            p.direct = (uint16_t)le16(b);
            p.nbits = le24(b + 5) * 8 - (d[b + 4] ? 8 - d[b + 4] : 0);
            p.pause_ms = le16(b + 2);
            p.bits = d + b + 8;
            return true;
        case 0x20:
            if (!le16(b)) return false;             // stop the tape
            p.pause_ms = le16(b);
            return true;
        case 0x23: cur += (int16_t)le16(b) - 1; if (cur < 0) return false; break;
        case 0x24: loop_n = le16(b); loop_at = (uint32_t)cur; break;
        case 0x25: if (loop_n > 1) loop_n--, cur = (int)loop_at; break;
        case 0x2A: if (zx.model == ZX_48) return false; break;
        case 0x2B: level = d[b + 4]; break;
        default: break;
        }
    }
    return false;
}

static ZX_HOT void next_edge(void) {    // the level from edge_t on, and until when
    for (;;) {
        if (p.pilot_n) {
            p.pilot_n--;
            level = !level;
            edge_t += p.pilot;
            return;
        }
        if (p.ipulse < p.npulse) {
            level = !level;
            edge_t += p.pulse[p.ipulse++];
            return;
        }
        if (p.ibit < p.nbits) {
            const bool one = p.bits[p.ibit >> 3] >> (7 - (p.ibit & 7)) & 1;
            if (p.direct) {
                p.ibit++;
                level = one;
                edge_t += p.direct;
                return;
            }
            level = !level;
            edge_t += one ? p.one : p.zero;
            if (p.half) p.ibit++;
            p.half ^= 1;
            return;
        }
        if (p.pause_ms) {
            if (!p.paused) {            // a millisecond more of the last pulse, then low
                p.paused = true;
                level = !level;
                p.pause_ms--;
                edge_t += zx.hz / 1000;
            } else {
                level = false;
                edge_t += (uint64_t)p.pause_ms * (zx.hz / 1000);
                p.pause_ms = 0;
            }
            return;
        }
        if (!next_block()) {
            playing = false;
            return;
        }
    }
}

ZX_HOT bool tape_ear(uint64_t now) {
    while (playing && now >= edge_t) next_edge();
    return level;
}

// A loader of the program's own reads port FE again and again, a few dozen
// clocks apart, and counts in B as it does.
void tape_frame(void) {
    if (!d) return;
    const bool listening = zx.ear_reads > 200;
    if (playing) {
        quiet = zx.ear_reads > 40 ? 0 : quiet + 1;
        if (by_us && quiet > 40) {
            back_up();
            tape_play(false);
        }
        return;
    }
    if (listening && cur < nblock) {
        if (++quiet < 3) return;
        while (cur < nblock && no_sound()) cur++;
        tape_play(true);
        by_us = true;
    } else {
        quiet = 0;
    }
}
