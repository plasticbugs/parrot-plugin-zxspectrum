// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// specz80.c -- see specz80.h. The kit's lib/z80lite by way of the Amstrad CPC
// plugin's Z80 (both MIT, the Parrot Cart contributors), changed for the
// Spectrum: every memory access is made at its own clock, because the ULA
// holds the Z80 at some of them. The machine cycles are those of Zilog's
// manual, and what is on the address bus in the clocks between them is as the
// Spectrum's documents list it.
#include "specz80.h"

#include <stddef.h>
#include <string.h>

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#define HOT __attribute__((section(".time_critical.specz80")))
#else
#define HOT
#endif
#define ALWAYS __attribute__((always_inline)) inline
#define NOINLINE __attribute__((noinline))

enum { CF = 1, NF = 2, PF = 4, VF = 4, XF = 8, HF = 16, YF = 32, ZF = 64, SF = 128 };

// the flags of a result, shared by every CPU (specz80_init fills them)
static uint8_t SZ[256], SZP[256], SZHV_INC[256], SZHV_DEC[256];

// (every function here has the CPU as z)
#define A  z->af.b.h
#define F  z->af.b.l
#define B  z->bc.b.h
#define C  z->bc.b.l
#define D  z->de.b.h
#define E  z->de.b.l
#define H  z->hl.b.h
#define L  z->hl.b.l
#define BC z->bc.w
#define DE z->de.w
#define HL z->hl.w
#define SP z->sp.w
#define PC z->pc.w
#define WZ z->wz.w
#define Q_NONE (YF | XF)                    // z->q: the last instruction left the flags alone

// ---- memory and I/O ---------------------------------------------------------------------------
// what isn't plain memory: held by the ULA, on the screen, or a ROM written to
static NOINLINE HOT void hold(specz80_t *z) {
    const int d = z->t - z->ct0;
    if ((unsigned)d >= (unsigned)z->ctn) return;
    const int x = d % z->line;
    if (x < 128 + z->cttail) z->t += z->ct[x & 7];
}
static NOINLINE HOT uint8_t rd_slow(specz80_t *z, uint16_t a) {
    hold(z);
    z->t += 3;
    return z->rb[a >> 14][a & 0x3FFF];
}
static NOINLINE HOT void wr_slow(specz80_t *z, uint16_t a, uint8_t v) {
    const uint8_t f = z->pf[a >> 14];
    if (f & SPECZ80_HELD) hold(z);
    if (!(f & SPECZ80_ROM)) {
        const unsigned o = a & 0x3FFF;
        if ((f & SPECZ80_SCREEN) && o < 0x1B00 && z->t >= z->beam_t) z->beam(z);
        z->wb[a >> 14][o] = v;
    }
    z->t += 3;
}
static NOINLINE HOT void idle_slow(specz80_t *z, int n) {
    while (n-- > 0) {
        hold(z);
        z->t++;
    }
}
static ALWAYS uint8_t rd(specz80_t *z, uint16_t a) {
    if (__builtin_expect(z->pf[a >> 14] & SPECZ80_HELD, 0)) return rd_slow(z, a);
    z->t += 3;
    return z->rb[a >> 14][a & 0x3FFF];
}
static ALWAYS void wr(specz80_t *z, uint16_t a, uint8_t v) {
    if (__builtin_expect(z->pf[a >> 14], 0)) {
        wr_slow(z, a, v);
        return;
    }
    z->t += 3;
    z->wb[a >> 14][a & 0x3FFF] = v;
}
// n clocks with nothing asked of the memory, address a on the bus
static ALWAYS void idle(specz80_t *z, uint16_t a, int n) {
    if (__builtin_expect(z->idle_held && (z->pf[a >> 14] & SPECZ80_HELD), 0)) idle_slow(z, n);
    else z->t += n;
}
#define IR ((uint16_t)(z->i << 8))
static ALWAYS uint8_t in_port(specz80_t *z, uint16_t port) { return z->in(z, port); }
static ALWAYS void out_port(specz80_t *z, uint16_t port, uint8_t v) { z->out(z, port, v); }

static ALWAYS uint16_t rd16(specz80_t *z, uint16_t a) {
    const uint8_t l = rd(z, a);
    return (uint16_t)(l | rd(z, (uint16_t)(a + 1)) << 8);
}
static ALWAYS void wr16(specz80_t *z, uint16_t a, uint16_t v) {
    wr(z, a, (uint8_t)v);
    wr(z, (uint16_t)(a + 1), (uint8_t)(v >> 8));
}
static ALWAYS uint8_t fetch(specz80_t *z) {
    const uint8_t v = rd(z, PC);
    PC++;
    return v;
}
// an opcode: 4 clocks, not 3
static ALWAYS uint8_t fetch_op(specz80_t *z) {
    const uint8_t v = rd(z, PC);
    PC++;
    z->t++;
    z->r++;
    return v;
}
static ALWAYS uint16_t fetch16(specz80_t *z) {
    const uint8_t l = fetch(z);
    return (uint16_t)(l | fetch(z) << 8);
}
static ALWAYS void push(specz80_t *z, uint16_t v) {     // high byte first, as the Z80 does
    wr(z, --SP, (uint8_t)(v >> 8));
    wr(z, --SP, (uint8_t)v);
}
static ALWAYS uint16_t pop(specz80_t *z) {
    const uint16_t v = rd16(z, SP);
    SP += 2;
    return v;
}

// ---- the arithmetic ---------------------------------------------------------------------------
static ALWAYS void add8(specz80_t *z, uint8_t v) {
    const unsigned r = A + v;
    F = (uint8_t)(SZ[r & 0xFF] | (r >> 8 & CF) | ((A ^ r ^ v) & HF) | (((v ^ A ^ 0x80) & (v ^ r) & 0x80) >> 5));
    A = (uint8_t)r;
}
static ALWAYS void adc8(specz80_t *z, uint8_t v) {
    const unsigned r = A + v + (F & CF);
    F = (uint8_t)(SZ[r & 0xFF] | (r >> 8 & CF) | ((A ^ r ^ v) & HF) | (((v ^ A ^ 0x80) & (v ^ r) & 0x80) >> 5));
    A = (uint8_t)r;
}
static ALWAYS void sub8(specz80_t *z, uint8_t v) {
    const unsigned r = (unsigned)A - v;
    F = (uint8_t)(SZ[r & 0xFF] | (r >> 8 & CF) | NF | ((A ^ r ^ v) & HF) | (((v ^ A) & (A ^ r) & 0x80) >> 5));
    A = (uint8_t)r;
}
static ALWAYS void sbc8(specz80_t *z, uint8_t v) {
    const unsigned r = (unsigned)A - v - (F & CF);
    F = (uint8_t)(SZ[r & 0xFF] | (r >> 8 & CF) | NF | ((A ^ r ^ v) & HF) | (((v ^ A) & (A ^ r) & 0x80) >> 5));
    A = (uint8_t)r;
}
static ALWAYS void cp8(specz80_t *z, uint8_t v) {
    const unsigned r = (unsigned)A - v;
    F = (uint8_t)((SZ[r & 0xFF] & ~(YF | XF)) | (v & (YF | XF)) | (r >> 8 & CF) | NF | ((A ^ r ^ v) & HF) |
                  (((v ^ A) & (A ^ r) & 0x80) >> 5));
}
static ALWAYS void and8(specz80_t *z, uint8_t v) { A &= v; F = SZP[A] | HF; }
static ALWAYS void xor8(specz80_t *z, uint8_t v) { A ^= v; F = SZP[A]; }
static ALWAYS void or8(specz80_t *z, uint8_t v) { A |= v; F = SZP[A]; }
static ALWAYS uint8_t inc8(specz80_t *z, uint8_t v) { v++; F = (F & CF) | SZHV_INC[v]; return v; }
static ALWAYS uint8_t dec8(specz80_t *z, uint8_t v) { v--; F = (F & CF) | SZHV_DEC[v]; return v; }

static ALWAYS void alu(specz80_t *z, int op, uint8_t v) {
    switch (op) {
    case 0: add8(z, v); break;
    case 1: adc8(z, v); break;
    case 2: sub8(z, v); break;
    case 3: sbc8(z, v); break;
    case 4: and8(z, v); break;
    case 5: xor8(z, v); break;
    case 6: or8(z, v); break;
    default: cp8(z, v); break;
    }
}

static ALWAYS uint16_t add16(specz80_t *z, uint16_t a, uint16_t b) {
    const uint32_t r = (uint32_t)a + b;
    WZ = (uint16_t)(a + 1);
    F = (uint8_t)((F & (SF | ZF | VF)) | (((a ^ r ^ b) >> 8) & HF) | ((r >> 16) & CF) | ((r >> 8) & (YF | XF)));
    return (uint16_t)r;
}
static ALWAYS void adc16(specz80_t *z, uint16_t b) {
    const uint32_t r = (uint32_t)HL + b + (F & CF);
    WZ = (uint16_t)(HL + 1);
    F = (uint8_t)((((HL ^ r ^ b) >> 8) & HF) | ((r >> 16) & CF) | ((r >> 8) & (SF | YF | XF)) | ((r & 0xFFFF) ? 0 : ZF) |
                  (((b ^ HL ^ 0x8000) & (b ^ r) & 0x8000) >> 13));
    HL = (uint16_t)r;
}
static ALWAYS void sbc16(specz80_t *z, uint16_t b) {
    const uint32_t r = (uint32_t)HL - b - (F & CF);
    WZ = (uint16_t)(HL + 1);
    F = (uint8_t)((((HL ^ r ^ b) >> 8) & HF) | NF | ((r >> 16) & CF) | ((r >> 8) & (SF | YF | XF)) | ((r & 0xFFFF) ? 0 : ZF) |
                  (((b ^ HL) & (HL ^ r) & 0x8000) >> 13));
    HL = (uint16_t)r;
}

// CB's shifts and rotates (op 0-7: RLC RRC RL RR SLA SRA SLL SRL)
static ALWAYS uint8_t rot(specz80_t *z, int op, uint8_t v) {
    uint8_t r, c;
    switch (op) {
    case 0: c = v >> 7; r = (uint8_t)(v << 1 | c); break;
    case 1: c = v & 1; r = (uint8_t)(v >> 1 | c << 7); break;
    case 2: c = v >> 7; r = (uint8_t)(v << 1 | (F & CF)); break;
    case 3: c = v & 1; r = (uint8_t)(v >> 1 | (F & CF) << 7); break;
    case 4: c = v >> 7; r = (uint8_t)(v << 1); break;
    case 5: c = v & 1; r = (uint8_t)(v >> 1 | (v & 0x80)); break;
    case 6: c = v >> 7; r = (uint8_t)(v << 1 | 1); break;
    default: c = v & 1; r = v >> 1; break;
    }
    F = SZP[r] | c;
    return r;
}

static ALWAYS void bit(specz80_t *z, int b, uint8_t v, uint8_t xy) {
    F = (uint8_t)((F & CF) | HF | (xy & (YF | XF)));
    if (!(v & (1 << b))) F |= ZF | PF;
    else if (b == 7) F |= SF;
}

static ALWAYS bool cond(const specz80_t *z, int c) {
    switch (c) {
    case 0: return !(F & ZF);
    case 1: return F & ZF;
    case 2: return !(F & CF);
    case 3: return F & CF;
    case 4: return !(F & PF);
    case 5: return F & PF;
    case 6: return !(F & SF);
    default: return F & SF;
    }
}

// the main table's instructions that set the flags (the rest leave Q_NONE
// in z->q, which SCF and CCF read)
static ALWAYS bool sets_flags(int op) {
    if (op >= 0x80 && op < 0xC0) return true;               // ALU A,r
    if (op >= 0xC0) return (op & 7) == 6;                   // ALU A,n
    if (op >= 0x40) return false;                           // LD r,r'
    switch (op & 7) {
    case 1: return op & 8;                                  // ADD HL,rr
    case 4: case 5: case 7: return true;                    // INC r, DEC r, RLCA .. CCF
    default: return false;
    }
}

// ---- an instruction ---------------------------------------------------------------------------
// The prefix: xy is HL, IX or IY; px says which (0 none). They're the
// parameters of exec_body() and cb(), and the macros below pass them on (in
// the copy of exec_body() the loop has for no prefix, they're constants).
static ALWAYS uint8_t get_r_(specz80_t *z, specz80_pair_t *xy, int r) {    // r != 6, IXH/IXL under a prefix
    switch (r) {
    case 0: return B;
    case 1: return C;
    case 2: return D;
    case 3: return E;
    case 4: return xy->b.h;
    case 5: return xy->b.l;
    default: return A;
    }
}
static ALWAYS void set_r_(specz80_t *z, specz80_pair_t *xy, int r, uint8_t v) {
    switch (r) {
    case 0: B = v; break;
    case 1: C = v; break;
    case 2: D = v; break;
    case 3: E = v; break;
    case 4: xy->b.h = v; break;
    case 5: xy->b.l = v; break;
    default: A = v; break;
    }
}
// H and L themselves (beside (IX+d))
static ALWAYS uint8_t get_real(specz80_t *z, int r) { return get_r_(z, &z->hl, r); }
static ALWAYS void set_real(specz80_t *z, int r, uint8_t v) { set_r_(z, &z->hl, r, v); }
// (HL), or (IX+d) with d fetched
static ALWAYS uint16_t ea_(specz80_t *z, int px, specz80_pair_t *xy) {
    if (!px) return HL;
    const uint16_t a = (uint16_t)(xy->w + (int8_t)fetch(z));
    idle(z, (uint16_t)(PC - 1), 5);
    WZ = a;
    return a;
}
static ALWAYS uint16_t *rp_(specz80_t *z, specz80_pair_t *xy, int p) {     // BC DE HL SP (HL: xy)
    switch (p) {
    case 0: return &BC;
    case 1: return &DE;
    case 2: return &xy->w;
    default: return &SP;
    }
}
static ALWAYS uint16_t *rp2_(specz80_t *z, specz80_pair_t *xy, int p) {    // BC DE HL AF
    switch (p) {
    case 0: return &BC;
    case 1: return &DE;
    case 2: return &xy->w;
    default: return &z->af.w;
    }
}

// where B C D E H L A are in a specz80_t, by their number in an opcode
// (6, (HL), isn't one)
static const uint8_t REG[8] = {
    offsetof(specz80_t, bc.b.h), offsetof(specz80_t, bc.b.l), offsetof(specz80_t, de.b.h), offsetof(specz80_t, de.b.l),
    offsetof(specz80_t, hl.b.h), offsetof(specz80_t, hl.b.l), 0, offsetof(specz80_t, af.b.h),
};

#define get_r(r) get_r_(z, xy, r)
#define set_r(r, v) set_r_(z, xy, r, v)
#define ea() ea_(z, px, xy)
#define rp(p) rp_(z, xy, p)
#define rp2(p) rp2_(z, xy, p)

static HOT void cb(specz80_t *z, int px, specz80_pair_t *xy);
static HOT void cb_hl(specz80_t *z);
static HOT void ed(specz80_t *z);
static HOT void prefixed(specz80_t *z, uint8_t op);

// one instruction from the main table, its prefix (if any) and opcode
// fetched
static ALWAYS void exec_body(specz80_t *z, uint8_t op, const int px, specz80_pair_t *const xy) {
    const int y = op >> 3 & 7, zz = op & 7, p = y >> 1;
    const uint8_t q = z->q;                 // (the last instruction's, for SCF and CCF)
    if (op != 0xCB && op != 0xED && op != 0xDD && op != 0xFD) z->q = sets_flags(op) ? 0 : Q_NONE;
    switch (op >> 6) {
    case 1:                                 // LD r,r' and HALT
        if (op == 0x76) {
            z->halt = 1;                    // (PC past it, as MAME's)
        } else if (zz == 6) {
            set_real(z, y, rd(z, ea()));
        } else if (y == 6) {
            wr(z, ea(), get_real(z, zz));
        } else {
            set_r(y, get_r(zz));
        }
        return;
    case 2:                                 // ALU A,r
        if (zz == 6) {
            alu(z, y, rd(z, ea()));
        } else {
            alu(z, y, get_r(zz));
        }
        return;
    }
    switch (op) {
    case 0x00: break;                                               // NOP
    case 0x01: case 0x11: case 0x21: case 0x31: *rp(p) = fetch16(z); break;   // LD rr,nn
    case 0x02: wr(z, BC, A); z->wz.b.l = (uint8_t)(BC + 1); z->wz.b.h = A; break;
    case 0x12: wr(z, DE, A); z->wz.b.l = (uint8_t)(DE + 1); z->wz.b.h = A; break;
    case 0x0A: A = rd(z, BC); WZ = (uint16_t)(BC + 1); break;
    case 0x1A: A = rd(z, DE); WZ = (uint16_t)(DE + 1); break;
    case 0x22: { const uint16_t a = fetch16(z); wr16(z, a, xy->w); WZ = (uint16_t)(a + 1); break; }
    case 0x2A: { const uint16_t a = fetch16(z); xy->w = rd16(z, a); WZ = (uint16_t)(a + 1); break; }
    case 0x32: { const uint16_t a = fetch16(z); wr(z, a, A); z->wz.b.l = (uint8_t)(a + 1); z->wz.b.h = A; break; }
    case 0x3A: { const uint16_t a = fetch16(z); A = rd(z, a); WZ = (uint16_t)(a + 1); break; }
    case 0x03: case 0x13: case 0x23: case 0x33: (*rp(p))++; idle(z, IR, 2); break;  // INC rr
    case 0x0B: case 0x1B: case 0x2B: case 0x3B: (*rp(p))--; idle(z, IR, 2); break;  // DEC rr
    case 0x09: case 0x19: case 0x29: case 0x39: idle(z, IR, 7); xy->w = add16(z, xy->w, *rp(p)); break;   // ADD HL,rr
    case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x3C: set_r(y, inc8(z, get_r(y))); break;
    case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x3D: set_r(y, dec8(z, get_r(y))); break;
    case 0x34: { const uint16_t a = ea(); const uint8_t v = inc8(z, rd(z, a)); idle(z, a, 1); wr(z, a, v); break; }
    case 0x35: { const uint16_t a = ea(); const uint8_t v = dec8(z, rd(z, a)); idle(z, a, 1); wr(z, a, v); break; }
    case 0x06: case 0x0E: case 0x16: case 0x1E: case 0x26: case 0x2E: case 0x3E: set_r(y, fetch(z)); break;
    case 0x36: {                                                    // LD (HL),n (LD (IX+d),n: the sum while n is read)
        uint16_t a = HL;
        if (px) {
            a = (uint16_t)(xy->w + (int8_t)fetch(z));
            WZ = a;
        }
        const uint8_t v = fetch(z);
        if (px) idle(z, (uint16_t)(PC - 1), 2);
        wr(z, a, v);
        break;
    }
    case 0x07: A = (uint8_t)(A << 1 | A >> 7); F = (F & (SF | ZF | PF)) | (A & (YF | XF | CF)); break;   // RLCA
    case 0x0F: F = (F & (SF | ZF | PF)) | (A & CF); A = (uint8_t)(A >> 1 | A << 7); F |= A & (YF | XF); break;   // RRCA
    case 0x17: { const uint8_t r = (uint8_t)(A << 1 | (F & CF)); F = (F & (SF | ZF | PF)) | (A >> 7) | (r & (YF | XF)); A = r; break; }   // RLA
    case 0x1F: { const uint8_t r = (uint8_t)(A >> 1 | (F & CF) << 7); F = (F & (SF | ZF | PF)) | (A & CF) | (r & (YF | XF)); A = r; break; }   // RRA
    case 0x08: { const uint16_t t = z->af.w; z->af.w = z->af2.w; z->af2.w = t; break; }   // EX AF,AF'
    case 0x10: {
        idle(z, IR, 1);
        const int8_t d = (int8_t)fetch(z);
        if (--B) { idle(z, (uint16_t)(PC - 1), 5); PC = (uint16_t)(PC + d); WZ = PC; }
        break;
    }   // DJNZ
    case 0x18: { const int8_t d = (int8_t)fetch(z); idle(z, (uint16_t)(PC - 1), 5); PC = (uint16_t)(PC + d); WZ = PC; break; }   // JR
    case 0x20: case 0x28: case 0x30: case 0x38: {                   // JR cc
        const int8_t d = (int8_t)fetch(z);
        if (cond(z, y - 4)) { idle(z, (uint16_t)(PC - 1), 5); PC = (uint16_t)(PC + d); WZ = PC; }
        break;
    }
    case 0x27: {                                                    // DAA
        uint8_t a = A;
        if (F & NF) {
            if ((F & HF) || (A & 15) > 9) a -= 6;
            if ((F & CF) || A > 0x99) a -= 0x60;
        } else {
            if ((F & HF) || (A & 15) > 9) a += 6;
            if ((F & CF) || A > 0x99) a += 0x60;
        }
        F = (uint8_t)((F & (CF | NF)) | (A > 0x99) | ((A ^ a) & HF) | SZP[a]);
        A = a;
        break;
    }
    case 0x2F: A ^= 0xFF; F = (F & (SF | ZF | PF | CF)) | HF | NF | (A & (YF | XF)); break;   // CPL
    // SCF and CCF: X and Y from A, and from F too when the last instruction
    // left the flags alone (the Q rule; MAME's z80.cpp does the same)
    case 0x37: F = (uint8_t)((F & (SF | ZF | PF)) | CF | (((F & q) | A) & (YF | XF))); break;   // SCF
    case 0x3F: F = (uint8_t)(((F & (SF | ZF | PF | CF)) | ((F & CF) << 4) | (((F & q) | A) & (YF | XF))) ^ CF); break;   // CCF
    case 0xC0: case 0xC8: case 0xD0: case 0xD8: case 0xE0: case 0xE8: case 0xF0: case 0xF8:   // RET cc
        idle(z, IR, 1);
        if (cond(z, y)) { PC = pop(z); WZ = PC; }
        break;
    case 0xC1: case 0xD1: case 0xE1: case 0xF1: *rp2(p) = pop(z); break;
    case 0xC5: case 0xD5: case 0xE5: case 0xF5: idle(z, IR, 1); push(z, *rp2(p)); break;
    case 0xC2: case 0xCA: case 0xD2: case 0xDA: case 0xE2: case 0xEA: case 0xF2: case 0xFA: {   // JP cc
        const uint16_t a = fetch16(z);
        WZ = a;
        if (cond(z, y)) { PC = a; }
        break;
    }
    case 0xC3: { const uint16_t a = fetch16(z); PC = a; WZ = PC; break; }
    case 0xC4: case 0xCC: case 0xD4: case 0xDC: case 0xE4: case 0xEC: case 0xF4: case 0xFC: {   // CALL cc
        const uint16_t a = fetch16(z);
        WZ = a;
        if (cond(z, y)) { idle(z, (uint16_t)(PC - 1), 1); push(z, PC); PC = a; }
        break;
    }
    case 0xCD: { const uint16_t a = fetch16(z); idle(z, (uint16_t)(PC - 1), 1); push(z, PC); PC = a; WZ = a; break; }
    case 0xC6: case 0xCE: case 0xD6: case 0xDE: case 0xE6: case 0xEE: case 0xF6: case 0xFE: alu(z, y, fetch(z)); break;
    case 0xC7: case 0xCF: case 0xD7: case 0xDF: case 0xE7: case 0xEF: case 0xF7: case 0xFF:   // RST
        idle(z, IR, 1);
        push(z, PC);
        PC = (uint16_t)(op & 0x38);
        WZ = PC;
        break;
    case 0xC9: PC = pop(z); WZ = PC; break;
    case 0xCB: if (px) cb(z, px, xy); else cb_hl(z); break;
    case 0xD3: {                                                    // OUT (n),A
        const uint8_t n = fetch(z);
        out_port(z, (uint16_t)(A << 8 | n), A);
        z->wz.b.l = (uint8_t)(n + 1);
        z->wz.b.h = A;
        break;
    }
    case 0xDB: {                                                    // IN A,(n)
        const uint16_t port = (uint16_t)(A << 8 | fetch(z));
        A = in_port(z, port);
        WZ = (uint16_t)(port + 1);
        break;
    }
    case 0xD9: {                                                    // EXX
        uint16_t t;
        t = BC; BC = z->bc2.w; z->bc2.w = t;
        t = DE; DE = z->de2.w; z->de2.w = t;
        t = HL; HL = z->hl2.w; z->hl2.w = t;
        break;
    }
    case 0xE3: {                                                    // EX (SP),HL
        const uint16_t t = rd16(z, SP);
        idle(z, (uint16_t)(SP + 1), 1);
        wr(z, (uint16_t)(SP + 1), xy->b.h);     // (high byte first)
        wr(z, SP, xy->b.l);
        idle(z, SP, 2);
        xy->w = t;
        WZ = t;
        break;
    }
    case 0xE9: PC = xy->w; break;                                   // JP (HL)
    case 0xEB: { const uint16_t t = DE; DE = HL; HL = t; break; }   // EX DE,HL (never IX)
    case 0xED: ed(z); break;
    case 0xF3: z->iff1 = z->iff2 = 0; break;                        // DI
    case 0xFB: z->iff1 = z->iff2 = 1; z->ei_t = z->t; break;              // EI
    case 0xF9: idle(z, IR, 2); SP = xy->w; break;                                   // LD SP,HL
    case 0xDD: case 0xFD:                                           // a prefix (a second one: prefixed() takes it)
        if (!px) prefixed(z, op);
        break;
    default: break;
    }
}

// CB: under a prefix, DD CB d op: the operand is (IX+d), and a register
// in the op gets the result too (undocumented)
static ALWAYS void cb_body(specz80_t *z, const int px, specz80_pair_t *const xy) {
    uint16_t a = 0;
    uint8_t op;
    if (px) {                               // DD CB d op: both read as data, the sum while op is
        a = (uint16_t)(xy->w + (int8_t)fetch(z));
        WZ = a;
        op = fetch(z);
        idle(z, (uint16_t)(PC - 1), 2);
    } else {
        op = fetch_op(z);
    }
    const int y = op >> 3 & 7, zz = op & 7;
    z->q = op >= 0x80 ? Q_NONE : 0;         // (RES and SET leave the flags alone)
    const bool mem = px || zz == 6;
    if (mem && !px) a = HL;
    uint8_t *const reg = (uint8_t *)z + REG[zz];
    const uint8_t v = mem ? rd(z, a) : *reg;
    if (mem) idle(z, a, 1);
    uint8_t r;
    switch (op >> 6) {
    case 0: r = rot(z, y, v); break;
    case 1: bit(z, y, v, px ? (uint8_t)(a >> 8) : mem ? z->wz.b.h : v); return;
    case 2: r = (uint8_t)(v & ~(1 << y)); break;
    default: r = (uint8_t)(v | 1 << y); break;
    }
    if (mem) {
        wr(z, a, r);
        if (px && zz != 6) *reg = r;
        return;
    }
    *reg = r;
}

// (two copies: with no prefix, fewer registers to save)
static NOINLINE HOT void cb(specz80_t *z, const int px, specz80_pair_t *const xy) { cb_body(z, px, xy); }
static NOINLINE HOT void cb_hl(specz80_t *z) { cb_body(z, 0, &z->hl); }

// INI .. OTDR's flags (and, repeating, the ones an interrupted one leaves)
static ALWAYS void block_io(specz80_t *z, uint8_t v, unsigned t, bool rep, uint16_t bus) {
    F = (uint8_t)(SZ[B] | (v & 0x80 ? NF : 0) | (t > 0xFF ? HF | CF : 0) | (SZP[(t & 7) ^ B] & PF));
    if (rep && B) {
        PC -= 2;
        idle(z, bus, 5);
        F = (F & ~(YF | XF)) | ((PC >> 8) & (YF | XF));
        uint8_t pv;
        if (F & CF) {
            F &= ~HF;
            if (v & 0x80) {
                pv = (uint8_t)((B - 1) & 7);
                if ((B & 15) == 0) F |= HF;
            } else {
                pv = (uint8_t)((B + 1) & 7);
                if ((B & 15) == 15) F |= HF;
            }
        } else {
            pv = B & 7;
        }
        F ^= (SZP[pv] & PF) ^ PF;           // (MAME's: P is set when it and pv's parity agree)
    }
}

// the ED instructions that set the flags
static ALWAYS bool ed_sets_flags(int op) {
    if (op >= 0x40 && op < 0x80) {
        switch (op & 7) {
        case 0: case 2: case 4: return true;                // IN r,(C), SBC/ADC HL,rr, NEG
        case 7: return op == 0x57 || op == 0x5F || op == 0x67 || op == 0x6F;   // LD A,I  LD A,R  RRD  RLD
        default: return false;
        }
    }
    return op >= 0xA0 && op < 0xC0 && (op & 7) < 4;        // the block ones
}

static HOT void ed(specz80_t *z) {
    specz80_pair_t *const xy = &z->hl;      // (DD ED: ED's alone)
    const uint8_t op = fetch_op(z);
    z->q = ed_sets_flags(op) ? 0 : Q_NONE;
    const int y = op >> 3 & 7, p = y >> 1;
    if (op >= 0x40 && op < 0x80) {
        switch (op & 7) {
        case 0: {                                                   // IN r,(C) (ED 70: the flags only)
            const uint8_t v = in_port(z, BC);
            if (y != 6) set_real(z, y, v);
            WZ = (uint16_t)(BC + 1);
            F = (F & CF) | SZP[v];
            break;
        }
        case 1:                                                     // OUT (C),r (ED 71: 0)
            out_port(z, BC, y == 6 ? 0 : get_real(z, y));
            WZ = (uint16_t)(BC + 1);
            break;
        case 2: {
            const uint16_t v = *rp(p);
            idle(z, IR, 7);
            if (op & 8) adc16(z, v);
            else sbc16(z, v);
            break;
        }
        case 3: {
            const uint16_t a = fetch16(z);
            uint16_t *const r = rp(p);
            if (op & 8) *r = rd16(z, a);
            else wr16(z, a, *r);
            WZ = (uint16_t)(a + 1);
            break;
        }
        case 4: { const uint8_t v = A; A = 0; sub8(z, v); break; } // NEG
        case 5: z->iff1 = z->iff2; PC = pop(z); WZ = PC; break;   // RETN, RETI
        case 6: z->im = (y & 3) < 2 ? 0 : (uint8_t)((y & 3) - 1); break;    // IM 0, 0, 1, 2
        default:
            switch (op) {
            case 0x47: idle(z, IR, 1); z->i = A; break;
            case 0x4F: idle(z, IR, 1); z->r = A; z->r7 = A & 0x80; break;
            case 0x57: idle(z, IR, 1); A = z->i; F = (F & CF) | SZ[A] | (z->iff2 ? PF : 0); break;
            case 0x5F: idle(z, IR, 1); A = specz80_r(z); F = (F & CF) | SZ[A] | (z->iff2 ? PF : 0); break;
            case 0x67: {                                            // RRD
                const uint8_t m = rd(z, HL);
                idle(z, HL, 4);
                WZ = (uint16_t)(HL + 1);
                wr(z, HL, (uint8_t)(A << 4 | m >> 4));
                A = (uint8_t)((A & 0xF0) | (m & 15));
                F = (F & CF) | SZP[A];
                break;
            }
            case 0x6F: {                                            // RLD
                const uint8_t m = rd(z, HL);
                idle(z, HL, 4);
                WZ = (uint16_t)(HL + 1);
                wr(z, HL, (uint8_t)(m << 4 | (A & 15)));
                A = (uint8_t)((A & 0xF0) | m >> 4);
                F = (F & CF) | SZP[A];
                break;
            }
            default: break;                                         // ED 77, 7F: NOP
            }
        }
        return;
    }
    if (op >= 0xA0 && op < 0xC0 && (op & 7) < 4) {
        const bool dec = op & 8, rep = op & 0x10;
        switch (op & 3) {
        case 0: {                                                   // LDI LDD LDIR LDDR
            const uint8_t v = rd(z, HL);
            wr(z, DE, v);
            idle(z, DE, 2);
            HL = dec ? HL - 1 : HL + 1;
            DE = dec ? DE - 1 : DE + 1;
            BC--;
            const uint8_t n = (uint8_t)(v + A);
            F = (uint8_t)((F & (SF | ZF | CF)) | (n & XF) | ((n << 4) & YF) | (BC ? PF : 0));
            if (rep && BC) { PC -= 2; WZ = (uint16_t)(PC + 1); idle(z, dec ? (uint16_t)(DE + 1) : (uint16_t)(DE - 1), 5); F = (F & ~(YF | XF)) | ((PC >> 8) & (YF | XF)); }
            break;
        }
        case 1: {                                                   // CPI CPD CPIR CPDR
            const uint8_t v = rd(z, HL);
            idle(z, HL, 5);
            uint8_t r = (uint8_t)(A - v);
            WZ = dec ? WZ - 1 : WZ + 1;
            HL = dec ? HL - 1 : HL + 1;
            BC--;
            F = (uint8_t)((F & CF) | (SZ[r] & ~(YF | XF)) | ((A ^ v ^ r) & HF) | NF);
            if (F & HF) r--;
            F |= (r & XF) | ((r << 4) & YF);
            if (BC) F |= PF;
            if (rep && BC && !(F & ZF)) { PC -= 2; WZ = (uint16_t)(PC + 1); idle(z, dec ? (uint16_t)(HL + 1) : (uint16_t)(HL - 1), 5); F = (F & ~(YF | XF)) | ((PC >> 8) & (YF | XF)); }
            break;
        }
        case 2: {                                                   // INI IND INIR INDR
            idle(z, IR, 1);
            const uint8_t v = in_port(z, BC);
            WZ = dec ? BC - 1 : BC + 1;
            B--;
            wr(z, HL, v);
            HL = dec ? HL - 1 : HL + 1;
            block_io(z, v, (unsigned)((dec ? C - 1 : C + 1) & 0xFF) + v, rep, dec ? (uint16_t)(HL + 1) : (uint16_t)(HL - 1));
            break;
        }
        default: {                                                  // OUTI OUTD OTIR OTDR
            idle(z, IR, 1);
            const uint8_t v = rd(z, HL);
            B--;
            WZ = dec ? BC - 1 : BC + 1;
            out_port(z, BC, v);
            HL = dec ? HL - 1 : HL + 1;
            block_io(z, v, (unsigned)L + v, rep, BC);
            break;
        }
        }
        return;
    }
    // (the rest: NOP)
}

// exec(): a case for each opcode, exec_body() made with the opcode a
// constant, so that the registers and conditions in it are worked out
// as it's built, not each time it runs.
#define X(o) case o: exec_body(z, o, 0, &z->hl); break;
#define X8(o) X(o) X(o + 1) X(o + 2) X(o + 3) X(o + 4) X(o + 5) X(o + 6) X(o + 7)
#define X64(o) X8(o) X8(o + 8) X8(o + 16) X8(o + 24) X8(o + 32) X8(o + 40) X8(o + 48) X8(o + 56)
static ALWAYS void exec(specz80_t *z, uint8_t op) {
    switch (op) {
    X64(0x00) X64(0x40) X64(0x80) X64(0xC0)
    }
}
#undef X
#undef X8
#undef X64

// ---- interrupts and the loop ------------------------------------------------------------------
// (a prefixed one: exec_body() for them all)
static NOINLINE HOT void exec_any(specz80_t *z, uint8_t op, int px, specz80_pair_t *xy) { exec_body(z, op, px, xy); }

// a DD or FD prefix (and any after it: the last one counts), then the
// instruction
static NOINLINE HOT void prefixed(specz80_t *z, uint8_t op) {
    int px;
    specz80_pair_t *xy;
    do {
        px = op == 0xDD ? 1 : 2;
        xy = op == 0xDD ? &z->ix : &z->iy;
        op = fetch_op(z);
    } while (op == 0xDD || op == 0xFD);
    z->q = Q_NONE;                          // (the prefix left the flags alone, as MAME counts it)
    if (op == 0xED) ed(z);                  // DD ED: the ED one alone
    else exec_any(z, op, px, xy);
}

static NOINLINE HOT void take_int(specz80_t *z) {
    z->halt = 0;
    z->iff1 = z->iff2 = 0;
    z->r++;
    z->q = 0;
    z->t += 7;                              // the acknowledge (nothing drives the bus: FF)
    push(z, PC);
    PC = z->im == 2 ? rd16(z, (uint16_t)(z->i << 8 | 0xFF)) : 0x38;
    WZ = PC;
}

// halted: its NOPs until then, the opcode after the HALT read again and again
static NOINLINE HOT void halted(specz80_t *z, int until) {
    if (z->pf[PC >> 14] & SPECZ80_HELD) {
        hold(z);
        z->t += 4;
        z->r++;
        return;
    }
    const int n = (until - z->t + 3) >> 2;
    z->t += 4 * n;
    z->r = (uint8_t)(z->r + n);
    z->idle_t += (uint32_t)(4 * n);
}

HOT void specz80_run(specz80_t *z, int until) {
    while (z->t < until) {
        if (__builtin_expect(z->t < z->int_t, 0)) {     // the ULA holds INT now
            if (z->t == z->ei_t) z->ei_t--;  // (the instruction after EI runs first)
            else if (z->iff1 && z->t >= z->int_from) take_int(z);
        }
        if (__builtin_expect(z->halt, 0)) {
            halted(z, z->t < z->int_t && z->int_t < until ? z->t + 1 : until);
            continue;
        }
        if (__builtin_expect(PC == z->trap_pc, 0) && z->trap && z->trap(z)) continue;
#ifdef SPECZ80_TRACE
        SPECZ80_TRACE(z);                   // (a test's: before each instruction)
#endif
        exec(z, fetch_op(z));
    }
}

void specz80_reset(specz80_t *z) {
    PC = 0;
    WZ = 0;
    z->i = z->r = z->r7 = z->im = 0;
    z->iff1 = z->iff2 = z->halt = 0;
}

void specz80_init(specz80_t *z) {
    for (int i = 0; i < 256; i++) {
        const uint8_t s = (uint8_t)((i & SF) | (i & (YF | XF)) | (i ? 0 : ZF));
        int par = i;
        par ^= par >> 4;
        par ^= par >> 2;
        par ^= par >> 1;
        SZ[i] = s;
        SZP[i] = (uint8_t)(s | ((par & 1) ? 0 : PF));
        SZHV_INC[i] = (uint8_t)(s | (i == 0x80 ? VF : 0) | ((i & 15) == 0 ? HF : 0));
        SZHV_DEC[i] = (uint8_t)(s | NF | (i == 0x7F ? VF : 0) | ((i & 15) == 15 ? HF : 0));
    }
    memset(z, 0, sizeof *z);
    z->af.w = 0xFFFF;                       // (as the Z80 powers on)
    SP = 0xFFFF;
    z->ix.w = z->iy.w = 0xFFFF;             // (as MAME's)
    specz80_reset(z);
}
