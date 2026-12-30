// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// snap.c -- see snap.h. Written from the formats' public descriptions.
#include "snap.h"

#include <stddef.h>
#include <string.h>

#include "fdc.h"
#include "swzip.h"
#include "tape.h"
#include "zx.h"
#include "zxsnd.h"

static uint16_t w16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t w32(const uint8_t *p) { return w16(p) | (uint32_t)w16(p + 2) << 16; }

static int z80_model(const uint8_t *d, uint32_t n) {
    if (n < 31 || (d[29] & 3) == 3) return -1;
    if (w16(d + 6)) {                       // version 1: all of the 48K, or packed with an end of its own
        static const uint8_t END[4] = {0, 0xED, 0xED, 0};
        return n == 30 + 49152 || !memcmp(d + n - 4, END, 4) ? ZX_48 : -1;
    }
    const int ext = w16(d + 30), hw = n > 38 ? d[34] : 0;
    if (ext != 23 && ext != 54 && ext != 55) return -1;
    if (hw == 7 || hw == 8 || hw == 13) return ZX_PLUS3;
    if (hw == 12) return ZX_PLUS2;
    if (hw == 9 || hw == 10) return ZX_128;
    if (ext == 23) return hw == 3 || hw == 4 ? ZX_128 : hw < 3 ? ZX_48 : -1;
    return hw >= 4 && hw <= 6 ? ZX_128 : hw < 4 ? ZX_48 : -1;
}
static int szx_model(const uint8_t *d, uint32_t n) {
    static const int8_t M[] = {ZX_48, ZX_48, ZX_128, ZX_PLUS2, ZX_PLUS3, ZX_PLUS3, ZX_PLUS3};
    return n > 16 && d[6] < sizeof M ? M[d[6]] : -1;
}
int snap_model(const uint8_t *d, uint32_t n) {
    if (n > 8 && !memcmp(d, "ZXST", 4)) return szx_model(d, n);
    if (n == 49179) return ZX_48;
    if (n == 131103 || n == 147487) return ZX_128;
    return z80_model(d, n);
}

static void set_r(uint8_t r) {
    zx.z.r = r;
    zx.z.r7 = r & 0x80;
}
static void set_ay(int latch, const uint8_t *r) {
    for (int i = 0; i < 16; i++) ay8910_write(&zx.ay, zx_now() >> 4, i, r[i]);
    ay8910_address_w(&zx.ay, (uint8_t)(latch & 15));
}

// ED ED n v: v, n times
static bool unpack(const uint8_t *s, const uint8_t *end, uint8_t *to, uint32_t n) {
    uint32_t o = 0;
    while (o < n) {
        if (s >= end) return false;
        if (end - s >= 4 && s[0] == 0xED && s[1] == 0xED) {
            for (int k = s[2]; k > 0 && o < n; k--) to[o++] = s[3];
            s += 4;
        } else {
            to[o++] = *s++;
        }
    }
    return true;
}

static bool z80_load(const uint8_t *d, uint32_t n) {
    specz80_t *z = &zx.z;
    const uint8_t *end = d + n;
    const uint8_t fl = d[12] == 255 ? 1 : d[12];
    z->af.w = (uint16_t)(d[0] << 8 | d[1]);
    z->bc.w = w16(d + 2);
    z->hl.w = w16(d + 4);
    z->pc.w = w16(d + 6);
    z->sp.w = w16(d + 8);
    z->i = d[10];
    set_r((uint8_t)((d[11] & 0x7F) | fl << 7));
    zx.border = fl >> 1 & 7;
    z->de.w = w16(d + 13);
    z->bc2.w = w16(d + 15);
    z->de2.w = w16(d + 17);
    z->hl2.w = w16(d + 19);
    z->af2.w = (uint16_t)(d[21] << 8 | d[22]);
    z->iy.w = w16(d + 23);
    z->ix.w = w16(d + 25);
    z->iff1 = d[27] != 0;
    z->iff2 = d[28] != 0;
    z->im = d[29] & 3;
    if (z->pc.w) {                                              // version 1: 48K in one piece
        static const uint8_t B[3] = {5, 2, 0};
        if (!(fl & 0x20)) {
            if (n < 30 + 49152) return false;
            for (int i = 0; i < 3; i++) memcpy(zx.ram + B[i] * 0x4000, d + 30 + i * 0x4000, 0x4000);
            return true;
        }
        const uint8_t *s = d + 30;
        uint32_t o = 0;
        while (o < 49152 && s < end) {
            int k = 1;
            uint8_t v = *s;
            if (end - s >= 4 && s[0] == 0xED && s[1] == 0xED) {
                k = s[2];
                v = s[3];
                s += 4;
            } else {
                s++;
            }
            for (; k > 0 && o < 49152; k--, o++) zx.ram[B[o >> 14] * 0x4000 + (o & 0x3FFF)] = v;
        }
        return o == 49152;
    }
    const int ext = w16(d + 30);
    z->pc.w = w16(d + 32);
    if (zx_paged()) {
        zx.p7ffd = d[35];
        if (ext == 55) zx.p1ffd = d[86];
        set_ay(d[38], d + 39);
    }
    for (const uint8_t *s = d + 32 + ext; s + 3 <= end;) {
        const uint32_t len = w16(s);
        const int page = s[2];
        int bank = page - 3;
        if (!zx_paged()) bank = page == 8 ? 5 : page == 4 ? 2 : page == 5 ? 0 : -1;
        s += 3;
        const uint32_t have = len == 0xFFFF ? 0x4000 : len;
        if (have > (uint32_t)(end - s)) return false;
        if (bank >= 0 && bank < 8) {
            if (len == 0xFFFF) memcpy(zx.ram + bank * 0x4000, s, 0x4000);
            else if (!unpack(s, s + have, zx.ram + bank * 0x4000, 0x4000)) return false;
        }
        s += have;
    }
    return true;
}

static bool sna_load(const uint8_t *d, uint32_t n) {
    specz80_t *z = &zx.z;
    z->i = d[0];
    z->hl2.w = w16(d + 1);
    z->de2.w = w16(d + 3);
    z->bc2.w = w16(d + 5);
    z->af2.w = w16(d + 7);
    z->hl.w = w16(d + 9);
    z->de.w = w16(d + 11);
    z->bc.w = w16(d + 13);
    z->iy.w = w16(d + 15);
    z->ix.w = w16(d + 17);
    z->iff1 = z->iff2 = d[19] >> 2 & 1;
    set_r(d[20]);
    z->af.w = w16(d + 21);
    z->sp.w = w16(d + 23);
    z->im = d[25] & 3;
    zx.border = d[26] & 7;
    memcpy(zx.ram + 5 * 0x4000, d + 27, 0x4000);
    memcpy(zx.ram + 2 * 0x4000, d + 27 + 0x4000, 0x4000);
    if (n == 49179) {
        memcpy(zx.ram, d + 27 + 0x8000, 0x4000);
        const uint16_t sp = z->sp.w;                            // its PC is on the stack
        const uint8_t *m = d + 27 - 0x4000;
        if (sp < 0x4000 || sp > 0xFFFE) return false;
        z->pc.w = w16(m + sp);
        z->sp.w = (uint16_t)(sp + 2);
        return true;
    }
    const uint8_t *e = d + 49179;
    z->pc.w = w16(e);
    zx.p7ffd = e[2];
    memcpy(zx.ram + (e[2] & 7) * 0x4000, d + 27 + 0x8000, 0x4000);
    const uint8_t *s = e + 4;
    for (int b = 0; b < 8; b++) {
        if (b == 5 || b == 2 || b == (e[2] & 7)) continue;
        if (s + 0x4000 > d + n) break;
        memcpy(zx.ram + b * 0x4000, s, 0x4000);
        s += 0x4000;
    }
    return true;
}

static bool szx_load(const uint8_t *d, uint32_t n) {
    specz80_t *z = &zx.z;
    bool cpu = false;
    for (uint32_t o = 8; o + 8 <= n;) {
        const uint8_t *b = d + o + 8;
        const uint32_t len = w32(d + o + 4);
        if (len > n - o - 8) break;
        if (!memcmp(d + o, "Z80R", 4) && len >= 29) {
            specz80_pair_t *const R[12] = {&z->af, &z->bc, &z->de, &z->hl, &z->af2, &z->bc2, &z->de2, &z->hl2, &z->ix, &z->iy, &z->sp, &z->pc};
            for (int i = 0; i < 12; i++) R[i]->w = w16(b + 2 * i);
            z->i = b[24];
            set_r(b[25]);
            z->iff1 = b[26] != 0;
            z->iff2 = b[27] != 0;
            z->im = b[28] % 3;
            if (len >= 35 && (b[34] & 2)) z->halt = 1;
            cpu = true;
        } else if (!memcmp(d + o, "SPCR", 4) && len >= 4) {
            zx.border = b[0] & 7;
            zx.fe = b[3];
            if (zx_paged()) zx.p7ffd = b[1];
            if (zx.model == ZX_PLUS3) zx.p1ffd = b[2];
        } else if (!memcmp(d + o, "AY\0", 4) && len >= 18) {
            if (zx_paged()) set_ay(b[1], b + 2);
        } else if (!memcmp(d + o, "RAMP", 4) && len > 3 && b[2] < 8) {
            uint8_t *to = zx.ram + b[2] * 0x4000;
            if (b[0] & 1) {
                if (len < 10 || !swzip_inflate(b + 5, len - 9, to, 0x4000)) return false;  // (inside a zlib stream's 2 + 4 bytes)
            } else {
                if (len < 3 + 0x4000) return false;
                memcpy(to, b + 3, 0x4000);
            }
        }
        o += 8 + len;
    }
    return cpu;
}

static void settled(void) {
    if (zx.model != ZX_PLUS3) zx.p1ffd = 0;
    zx.z.wz.w = 0;
    zx.fe = (uint8_t)((zx.fe & ~7) | zx.border);
    fdc_motor(zx.p1ffd & 8);
    zx_paging();
}
bool snap_load(const uint8_t *d, uint32_t n) {
    bool ok;
    if (n > 8 && !memcmp(d, "ZXST", 4)) ok = szx_load(d, n);
    else if (n == 49179 || n == 131103 || n == 147487) ok = sna_load(d, n);
    else ok = z80_load(d, n);
    settled();
    return ok;
}

// ---- the plugin's own state --------------------------------------------------------------------
typedef struct {
    char magic[8];
    uint32_t size;
    uint8_t model, p7ffd, p1ffd, border, fe, latch, tape_on, flip;
    uint16_t r[13];
    uint8_t i, rr, r7, im, iff1, iff2, halt, q;
    int32_t t, tape;
    uint8_t ay[16];
    uint64_t zt;                        // zx.t, that the disk controller's times are in
    uint32_t frames;
    int32_t ei;
    uint8_t fdc[FDC_STATE_MAX];
} state_t;
_Static_assert(sizeof(state_t) <= 512, "one sector of the card");
#define MAGIC "ZXSTATE1"

uint32_t snap_save(uint8_t *to) {
    static state_t s;
    const specz80_t *z = &zx.z;
    memset(&s, 0, sizeof s);
    memcpy(s.magic, MAGIC, 8);
    s.size = 512 + 0x20000;
    s.model = zx.model;
    s.p7ffd = zx.p7ffd;
    s.p1ffd = zx.p1ffd;
    s.border = zx.border;
    s.fe = zx.fe;
    s.latch = zx.ay.latch;
    s.flip = fdc_disk.flip;
    const uint16_t r[13] = {z->af.w, z->bc.w, z->de.w, z->hl.w, z->af2.w, z->bc2.w, z->de2.w, z->hl2.w, z->ix.w, z->iy.w, z->sp.w, z->pc.w, z->wz.w};
    memcpy(s.r, r, sizeof r);
    s.i = z->i;
    s.rr = z->r;
    s.r7 = z->r7;
    s.im = z->im;
    s.iff1 = z->iff1;
    s.iff2 = z->iff2;
    s.halt = z->halt;
    s.q = z->q;
    s.t = z->t;
    s.tape = tape_at();
    memcpy(s.ay, zx.ay.regs, 16);
    s.zt = zx.t;
    s.frames = zx.frames;
    s.ei = z->ei_t;
    memcpy(s.fdc, &fdc_state, fdc_state_size);
    memset(to, 0, 512);
    memcpy(to, &s, sizeof s);
    memcpy(to + 512, zx.ram, 0x20000);
    return s.size;
}

int snap_state_model(const uint8_t *d) {
    return memcmp(d, MAGIC, 8) || d[offsetof(state_t, model)] >= ZX_MODELS ? -1 : d[offsetof(state_t, model)];
}

bool snap_restore(const uint8_t *d, uint32_t n) {
    static state_t s;
    specz80_t *z = &zx.z;
    if (n < 512 + 0x20000) return false;
    memcpy(&s, d, sizeof s);
    if (memcmp(s.magic, MAGIC, 8) || s.model != zx.model || s.t < 0 || s.t >= zx.frame_t) return false;
    memcpy(zx.ram, d + 512, 0x20000);
    zx.t = s.zt;
    zx.frames = s.frames;
    z->t = s.t;
    z->ei_t = s.ei;
    zx.taking = false;
    zxsnd_reset();
    zx.p7ffd = s.p7ffd;
    zx.p1ffd = s.p1ffd;
    zx.border = s.border;
    zx.fe = s.fe;
    specz80_pair_t *const R[13] = {&z->af, &z->bc, &z->de, &z->hl, &z->af2, &z->bc2, &z->de2, &z->hl2, &z->ix, &z->iy, &z->sp, &z->pc, &z->wz};
    for (int i = 0; i < 13; i++) R[i]->w = s.r[i];
    z->i = s.i;
    z->r = s.rr;
    z->r7 = s.r7;
    z->im = s.im;
    z->iff1 = s.iff1;
    z->iff2 = s.iff2;
    z->halt = s.halt;
    z->q = s.q;
    if (zx_paged()) set_ay(s.latch, s.ay);
    tape_go(s.tape);
    memcpy(&fdc_state, s.fdc, fdc_state_size);
    fdc_disk.flip = s.flip;
    zx_paging();
    return true;
}
