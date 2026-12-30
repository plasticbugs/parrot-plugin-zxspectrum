// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// specz80.h -- the Spectrum's Z80: every instruction with the undocumented
// flags, WZ and R, each memory access at its own clock (a "T state", 3.5
// million a second), and the ULA's hold on the memory it shares.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef union {
    uint16_t w;
    struct { uint8_t l, h; } b;
} specz80_pair_t;

typedef struct specz80 specz80_t;

enum { SPECZ80_HELD = 1, SPECZ80_SCREEN = 2, SPECZ80_ROM = 4 };

struct specz80 {
    // The registers: af.b.h is A and af.b.l is F, and so on. R is r's low 7
    // bits with r7's bit 7 (specz80_r).
    specz80_pair_t af, bc, de, hl, ix, iy, sp, pc, af2, bc2, de2, hl2, wz;
    uint8_t i, r, r7, im, iff1, iff2, halt;
    uint8_t q;                          // 0 if the last instruction set the flags, 0x28 if not (SCF, CCF)

    // The memory, 16K at a time: where each quarter is read and written, and
    // what is special about it (SPECZ80_*)
    uint8_t pf[4];
    const uint8_t *rb[4];
    uint8_t *wb[4];

    int t;                              // the clock, from the start of the frame (where INT begins)
    int int_t;                          // INT is held until then
    int int_from;                       // and from then (0)
    int ei_t;                           // when an EI ended: no interrupt before the next instruction
    // the ULA's hold: from ct0, for ctn clocks, in each line's first 128, ct[clock & 7] more
    int ct0, ctn, line, cttail;
    uint8_t ct[8];
    bool idle_held;                     // in the clocks between accesses too (not on a +3)
    // the beam: a write to the screen at beam_t or later calls beam() first
    int beam_t;
    void (*beam)(specz80_t *z);
    uint8_t (*in)(specz80_t *z, uint16_t port);     // these add the 4 clocks (and the holds) themselves
    void (*out)(specz80_t *z, uint16_t port, uint8_t v);
    uint32_t trap_pc;                   // when PC is here, trap() first (true: it did the work, PC has moved)
    bool (*trap)(specz80_t *z);
    uint32_t idle_t;                    // clocks spent halted
};

void specz80_init(specz80_t *z);        // power on: then set the memory and hooks
void specz80_reset(specz80_t *z);
void specz80_run(specz80_t *z, int until);      // whole instructions, until z->t is there or past it
static inline uint8_t specz80_r(const specz80_t *z) { return (uint8_t)((z->r & 0x7F) | z->r7); }
