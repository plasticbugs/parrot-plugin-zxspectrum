// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// zx.c -- see zx.h.
#include "zx.h"

#include <limits.h>
#include <string.h>

#include "fdc.h"
#include "tape.h"
#include "zxsnd.h"

zx_t zx;
void (*zx_picture)(void);
void (*zx_vblank)(void);
#ifdef ZX_HOST
void (*zx_host_out)(uint16_t port, uint8_t v);
void (*zx_host_in)(uint16_t port, uint8_t v);
#endif

// ---- memory --------------------------------------------------------------------------------
static void map(int q, int bank) {
    specz80_t *z = &zx.z;
    z->rb[q] = z->wb[q] = zx.ram + bank * 0x4000;
    const bool held = zx.model == ZX_PLUS3 ? bank >= 4 : (bank & 1) && (zx.model != ZX_48 || bank == 5);
    const int shown = zx.p7ffd & 8 ? 7 : 5;
    z->pf[q] = (uint8_t)((held ? SPECZ80_HELD : 0) | (bank == shown ? SPECZ80_SCREEN : 0));
}
void zx_paging(void) {
    specz80_t *z = &zx.z;
    if (zx.model == ZX_PLUS3 && (zx.p1ffd & 1)) {               // all RAM: one of four layouts
        static const uint8_t M[4][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {4, 5, 6, 3}, {4, 7, 6, 3}};
        for (int q = 0; q < 4; q++) map(q, M[zx.p1ffd >> 1 & 3][q]);
    } else {
        map(1, 5);
        map(2, 2);
        map(3, zx_paged() ? zx.p7ffd & 7 : 0);
        const int r = zx.model == ZX_48 ? 0 : (zx.p7ffd >> 4 & 1) | (zx.model == ZX_PLUS3 ? zx.p1ffd >> 1 & 2 : 0);
        z->rb[0] = zx.rom + r * 0x4000;
        z->wb[0] = NULL;
        z->pf[0] = SPECZ80_ROM;
    }
    tape_paged();
}

// ---- the picture -----------------------------------------------------------------------------
// The ULA fetches two cells every 8 clocks: a byte and its attribute, twice.
#define FETCHED 3                       // clocks into the 8 when the pair is safely in
static ZX_HOT void beam_to(int pairs) {
    if (!zx.taking) return;
    const uint8_t *s = zx.ram + (zx.p7ffd & 8 ? 7 : 5) * 0x4000;
    const uint8_t *lut = zx.lut + (zx.flash ? 256 : 0);
    int p = zx.beam;
    while (p < pairs) {
        const int y = p >> 4, x = p & 15;
        int n = pairs - p;
        if (n > 16 - x) n = 16 - x;
        const uint8_t *d = s + ((y & 0xC0) << 5 | (y & 7) << 8 | (y & 0x38) << 2) + 2 * x;
        const uint8_t *a = s + 0x1800 + (y >> 3) * 32 + 2 * x;
        uint8_t *to = zx.pix + (y & 0xF8) * 32 + (y & 7) + 16 * x, *ta = zx.att + (y & 0xF8) * 32 + (y & 7) + 16 * x;
        p += n;
        do {
            to[0] = d[0];
            to[8] = d[1];
            ta[0] = lut[a[0]];
            ta[8] = lut[a[1]];
            d += 2;
            a += 2;
            to += 16;
            ta += 16;
        } while (--n);
    }
    zx.beam = p;
}
static ZX_HOT void beam(specz80_t *z) {
    const int d = z->t - zx.disp_t - FETCHED;
    int pairs = 0;
    if (d >= 0) {
        const int y = d / zx.line_t, x = d % zx.line_t;
        pairs = y >= 192 ? 3072 : y * 16 + (x >= 128 ? 16 : (x >> 3) + 1);
    }
    beam_to(pairs);
    z->beam_t = pairs >= 3072 ? INT_MAX : zx.disp_t + FETCHED + (pairs >> 4) * zx.line_t + (pairs & 15) * 8;
}

static void frame_begin(void) {
    zx.taking = zx.want && zx.pix;
    zx.flash = zx.frames >> 4 & 1;
    zx.beam = 0;
    zx.z.beam_t = zx.taking ? zx.disp_t + FETCHED : INT_MAX;
}

// ---- the ports -------------------------------------------------------------------------------
// what the ULA is reading now, which is what an empty port gives
static ZX_HOT uint8_t floating(int t) {
    const int d = t - zx.disp_t;
    if (d < 0) return 0xFF;
    const int y = d / zx.line_t, x = d % zx.line_t;
    if (y >= 192 || x >= 128 || (x & 7) >= 4) return 0xFF;
    const uint8_t *s = zx.ram + (zx.p7ffd & 8 ? 7 : 5) * 0x4000;
    const int c = (x >> 3) * 2 + (x >> 1 & 1);
    return x & 1 ? s[0x1800 + (y >> 3) * 32 + c] : s[((y & 0xC0) << 5 | (y & 7) << 8 | (y & 0x38) << 2) + c];
}

static ZX_HOT void held(specz80_t *z) {
    const int d = z->t - z->ct0;
    if ((unsigned)d >= (unsigned)z->ctn) return;
    const int x = d % z->line;
    if (x < 128 + z->cttail) z->t += z->ct[x & 7];
}
// the ULA's hold on an I/O cycle: before the port is read or written, and after
static ZX_HOT void io_before(specz80_t *z, uint16_t port) {
    if (z->idle_held && (z->pf[port >> 14] & SPECZ80_HELD)) held(z);
    z->t++;
}
static ZX_HOT void io_after(specz80_t *z, uint16_t port) {
    if (!z->idle_held) {
        z->t += 3;
    } else if (!(port & 1)) {
        held(z);
        z->t += 3;
    } else if (z->pf[port >> 14] & SPECZ80_HELD) {
        for (int i = 0; i < 3; i++) {
            held(z);
            z->t++;
        }
    } else {
        z->t += 3;
    }
}

static ZX_HOT uint8_t in(specz80_t *z, uint16_t port) {
    io_before(z, port);
#ifdef ZX_HOST
    const int at = z->t;
#endif
    io_after(z, port);
    uint8_t v = 0xFF;
    if (!(port & 1)) {
        const uint32_t now = (uint32_t)zx_now();
        const uint8_t step = (uint8_t)(z->bc.b.h - zx.ear_b);
        if (now - zx.ear_last < 512 && (step == 1 || step == 0xFF)) zx.ear_reads++;
        zx.ear_last = now;
        zx.ear_b = z->bc.b.h;
        v = 0x1F;
        for (int r = 0; r < 8; r++)
            if (!(port >> (8 + r) & 1)) v &= zx.keys[r];
        v |= 0xA0;
        if (tape_playing() ? tape_ear(zx_now()) : zx.model != ZX_PLUS3 && (zx.fe & 0x10) && !zx.as_mame) v |= 0x40;
    } else if (zx_paged() && (port & 0xC002) == 0xC000) {
        v = ay8910_data_r(&zx.ay);
    } else if (zx.model == ZX_PLUS3 && (port & 0xC002) == 0x8000) {
        v = ay8910_data_r(&zx.ay);
    } else if (zx.model == ZX_PLUS3 && (port & 0xF002) == 0x2000) {
        v = fdc_status();
    } else if (zx.model == ZX_PLUS3 && (port & 0xF002) == 0x3000) {
        v = fdc_data_r();
    } else if (!(port & 0xE0) && !zx.as_mame) {
        v = zx.kempston;
    } else if (zx.model != ZX_PLUS3) {
        v = floating(z->t - 1);
    }
#ifdef ZX_HOST
    if (zx_host_in) {
        const int t = z->t;
        z->t = at;
        zx_host_in(port, v);
        z->t = t;
    }
#endif
    return v;
}

static ZX_HOT void out(specz80_t *z, uint16_t port, uint8_t v) {
    io_before(z, port);
#ifdef ZX_HOST
    if (zx_host_out) zx_host_out(port, v);
#endif
    if (!(port & 1)) {
        if ((v ^ zx.fe) & 0x18) {
            zxsnd_beeper(v);
            zx.beeps++;
        }
        zx.fe = v;
        zx.border = v & 7;
    }
    if (zx_paged() && !(port & 0x8002)) {
        if (zx.model == ZX_PLUS3 ? (port & 0x4000) : true) {
            if (!(zx.p7ffd & 0x20) && v != zx.p7ffd) {
                if ((v ^ zx.p7ffd) & 8 && z->t >= z->beam_t) beam(z);
                zx.p7ffd = v;
                zx_paging();
            }
        } else if ((port & 0xF000) == 0x1000) {
            if (!(zx.p7ffd & 0x20) && v != zx.p1ffd) {
                zx.p1ffd = v;
                zx_paging();
            }
            fdc_motor(v & 8);
        } else if ((port & 0xF000) == 0x3000) {
            fdc_data_w(v);
        }
    }
    if (zx_paged() && (port & 0x8002) == 0x8000) {
        if (port & 0x4000) {
            ay8910_address_w(&zx.ay, v);
        } else {
            if (zx.ay.active) {
                const uint8_t r = zx.ay.latch;
                if (r == 13) zx.env_writes++;
                else if (r >= 8 && r <= 10 && zx.ay.regs[r] != v) zx.vol_writes++;
            }
            if (ay8910_queued(&zx.ay) > AY8910_QUEUE - 8) zxsnd_run();
            ay8910_data_w(&zx.ay, zx_now() >> 4, v);
        }
    }
    io_after(z, port);
}

uint64_t fdc_now(void) { return zx_now() * 5000u / 35469u; }

// ---- power, and time ----------------------------------------------------------------------------
void zx_key(int k, bool down) {
    const uint8_t b = (uint8_t)(1 << (k % 5));
    zx.keys[k / 5] = (uint8_t)(down ? zx.keys[k / 5] & ~b : zx.keys[k / 5] | b);
}

void zx_reset(void) {
    specz80_reset(&zx.z);
    zx.p7ffd = zx.p1ffd = 0;
    ay8910_reset(&zx.ay, zx_now() >> 4);
    fdc_motor(false);
    fdc_reset();
    zx_paging();
}

void zx_init(int model, uint8_t *ram, const uint8_t *rom) {
    static const struct { uint32_t hz; int frame, line, disp, ct0, int_t; uint8_t ct[8], tail; } M[ZX_MODELS] = {
        {3500000, 69888, 224, 14338, 14335, 32, {6, 5, 4, 3, 2, 1, 0, 0}, 0},
        {3546900, 70908, 228, 14364, 14361, 36, {6, 5, 4, 3, 2, 1, 0, 0}, 0},
        {3546900, 70908, 228, 14364, 14361, 36, {6, 5, 4, 3, 2, 1, 0, 0}, 0},
        {3546900, 70908, 228, 14364, 14365, 32, {5, 4, 3, 2, 1, 0, 7, 6}, 0},
    };
    uint8_t *const pix = zx.pix, *const att = zx.att;           // (the caller's, set once)
    const uint8_t *const lut = zx.lut;
    memset(&zx, 0, sizeof zx);
    zx.pix = pix;
    zx.att = att;
    zx.lut = lut;
    specz80_init(&zx.z);
    memset(ram, 0, 0x20000);
    zx.ram = ram;
    zx.rom = rom;
    zx.model = (uint8_t)model;
    zx.hz = M[model].hz;
    zx.frame_t = M[model].frame;
    zx.line_t = M[model].line;
    zx.disp_t = M[model].disp;
    zx.want = true;
    zx.border = 7;
    memset(zx.keys, 0xFF, sizeof zx.keys);
    zx.z.ct0 = M[model].ct0;
    zx.z.line = zx.line_t;
    zx.z.ctn = 191 * zx.line_t + 128 + M[model].tail;
    zx.z.cttail = M[model].tail;
    memcpy(zx.z.ct, M[model].ct, 8);
    zx.z.idle_held = model != ZX_PLUS3;
    zx.z.int_t = M[model].int_t;
    zx.z.beam = beam;
    zx.z.in = in;
    zx.z.out = out;
    zx.z.trap_pc = ~0u;
    zx.z.trap = tape_trap;
    const ay8910_config_t c = {.clock = zx.hz / 2, .type = AY8910_AY, .flags = AY8910_LEGACY_OUTPUT};
    ay8910_init(&zx.ay, &c);
    zx.ay.mask_reads = 0;
    fdc_reset();
    zx_paging();
    frame_begin();
}

ZX_HOT void zx_run(int clocks) {
    static int over;                    // what the last run went over
    int left = clocks - over;
    while (left > 0) {
        const int from = zx.z.t, to = from + left < zx.frame_t ? from + left : zx.frame_t;
        specz80_run(&zx.z, to);
        left -= zx.z.t - from;
        if (zx.z.t < zx.frame_t) continue;
        if (zx.taking) {
            beam_to(3072);
            if (zx_picture) zx_picture();
        }
        zx.z.t -= zx.frame_t;
        zx.z.ei_t -= zx.frame_t;
        zx.t += (uint32_t)zx.frame_t;
        zx.frames++;
        frame_begin();
        tape_frame();
        zx.ear_reads = 0;
        if (zx_vblank) zx_vblank();
    }
    over = -left;
}
