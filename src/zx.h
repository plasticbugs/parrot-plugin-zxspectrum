// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// zx.h -- the ZX Spectrum 48K, 128K, +2 and +3: the ULA with its hold on the
// memory it shares, the paging, the AY, the keyboard, a Kempston joystick,
// the tape and the disk. Portable C.
//
// Time is in the Z80's clocks. A frame begins where the ULA raises INT.
// The picture follows the beam: the bytes the ULA would have fetched by now
// are taken before a write to the screen changes them.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "ay8910/ay8910.h"
#include "specz80.h"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#define ZX_HOT __attribute__((section(".time_critical.zx")))
#else
#define ZX_HOT
#endif

enum { ZX_48, ZX_128, ZX_PLUS2, ZX_PLUS3, ZX_MODELS };

// the keyboard's 40 places: half row * 5 + bit
enum {
    K_CAPS = 0, K_Z, K_X, K_C, K_V, K_A, K_S, K_D, K_F, K_G, K_Q, K_W, K_E, K_R, K_T, K_1, K_2, K_3, K_4, K_5,
    K_0, K_9, K_8, K_7, K_6, K_P, K_O, K_I, K_U, K_Y, K_ENTER, K_L, K_K, K_J, K_H, K_SPACE, K_SYM, K_M, K_N, K_B, K_COUNT
};
enum { JOY_RIGHT = 1, JOY_LEFT = 2, JOY_DOWN = 4, JOY_UP = 8, JOY_FIRE = 16 };

typedef struct {
    specz80_t z;
    uint64_t t;                         // clocks since power on, at the frame's start
    uint32_t hz;                        // clocks a second
    int frame_t, line_t, disp_t;        // the frame, a line, and when the ULA fetches the first bytes
    uint8_t model;
    uint8_t p7ffd, p1ffd;               // the paging ports
    uint8_t border, fe;                 // the last write to port FE
    uint8_t keys[8];                    // a bit low: down
    uint8_t kempston;                   // JOY_*
    bool as_mame;                       // (for comparing: no Kempston joystick, and port FE's bit 4 isn't heard in its bit 6)
    uint8_t bus;                        // +3: what the last held access read
    ay8910_t ay;
    uint32_t env_writes, vol_writes, beeps; // writes to the AY's register 13, changes of its volumes and of the beeper
    uint8_t *ram;                       // 128K: eight banks (a 48K has 5, 2 and 0)
    const uint8_t *const *rom;          // its 1, 2 or 4 ROMs, 16K each
    uint32_t frames;
    uint32_t ear_reads;                 // reads of port FE this frame soon after another, with B counting: a tape loader's
    uint32_t ear_last;
    uint8_t ear_b;

    // the picture being taken, in the order of the console's tables: a byte
    // for each line of a cell, cell by cell, row by row
    int beam;                           // pairs of cells taken so far (line * 16 + pair)
    bool want, taking;                  // want: take the next frame's
    bool flash;                         // FLASH's phase in it
    uint8_t *pix, *att;                 // 6144 each: the dots, and their attributes through lut
    const uint8_t *lut;                 // 512: an attribute as pix's reader wants it, and in FLASH's other phase
} zx_t;

extern zx_t zx;
extern void (*zx_picture)(void);        // a picture was taken: zx.pix, zx.att, before the next frame begins
extern void (*zx_vblank)(void);         // every frame's end

void zx_init(int model, uint8_t *ram, const uint8_t *const *rom);  // power on; ram is cleared
void zx_reset(void);
void zx_run(int clocks);                // that many more (an instruction may go over, and the next run is shorter)
void zx_paging(void);                   // the Z80's memory from the ports (a snapshot sets them)
void zx_key(int k, bool down);
static inline uint64_t zx_now(void) { return zx.t + (uint64_t)(int64_t)zx.z.t; }
static inline bool zx_paged(void) { return zx.model != ZX_48; }
#ifdef ZX_HOST
extern void (*zx_host_out)(uint16_t port, uint8_t v);
extern void (*zx_host_in)(uint16_t port, uint8_t v);
#endif
