// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// zxsnd.c -- see zxsnd.h. The tones are the Amstrad CPC plugin's (MIT, the
// Parrot Cart contributors).
#include "zxsnd.h"

#include <math.h>
#include <string.h>

#include "ay2sn/ay2sn.h"
#include "zx.h"

#define CONSOLE_HZ 3579545u
#define LEVELS     1700.0f              // the DAC's levels for 1.0 (tools/loudness.sh: as loud as a cartridge)
#define BEEP       0.39f                // the beeper at full: 1.48 times one voice of the AY at full, as in MAME
#define DIGI_WRITES 24                  // volume writes in a list that mean samples

static int16_t ring[ZXSND_RING];
static uint32_t head, tail;             // made and taken, wrapping
static uint32_t period_t, per_list;
static uint32_t len, len_rem;           // the sample being made: its clocks
static uint64_t next_t, last_t;         // when it ends, and how far the beeper has been added up
static uint32_t acc;                    // the beeper's level by its clocks
static uint32_t rem;
static uint8_t level;                   // 0-3
static float hp_a, hp_x, hp_y;
static int16_t last;
static uint32_t vol_was, beep_was, busy;    // (zxsnd_frame's)

// The beeper's four levels: the EAR bit is most of it, the MIC bit a little (as MAME has them, of 100)
static const uint8_t BEEPS[4] = {0, 33, 66, 100};

static void length(void) {              // the next sample's clocks: exact over a whole game
    const uint64_t num = (uint64_t)zx.hz * period_t, den = (uint64_t)per_list * CONSOLE_HZ;
    len = (uint32_t)(num / den);
    len_rem = (uint32_t)((num % den) >> 8);
    rem += len_rem;
    if (rem >= (uint32_t)(den >> 8)) {
        rem -= (uint32_t)(den >> 8);
        len++;
    }
    next_t += len;
}

void zxsnd_init(uint32_t list_t, uint32_t n) {
    period_t = list_t;
    per_list = n;
    hp_a = expf(-2.0f * 3.14159265f * 15.0f / ((float)n * (float)CONSOLE_HZ / (float)list_t));
}

void zxsnd_reset(void) {
    head = tail = rem = 0;
    acc = 0;
    level = 0;
    last = 0;
    busy = 0;
    hp_x = hp_y = 0;
    last_t = next_t = zx_now();
    zx.ay.tick = next_t >> 4;
    length();
}

static ZX_HOT void upto(uint64_t now) {
    while (now >= next_t) {
        acc += (uint32_t)(next_t - last_t) * BEEPS[level];
        last_t = next_t;
        float x = (float)acc * (BEEP / 100.0f) / (float)len;
        acc = 0;
        if (zx.model != ZX_48) {
            const uint64_t to = next_t >> 4;
            if (to > zx.ay.tick) {
                const int n = (int)(to - zx.ay.tick);
                float s[3] = {0, 0, 0};
                ay8910_run(&zx.ay, n, s);
                x += (s[0] + s[1] + s[2]) / (float)(3 * n);
            }
        }
        hp_y = hp_a * (hp_y + x - hp_x);
        hp_x = x;
        float v = hp_y * LEVELS * 64.0f;
        if (v > 32767.0f) v = 32767.0f;
        if (v < -32767.0f) v = -32767.0f;
        if (head - tail < ZXSND_RING) ring[head++ & (ZXSND_RING - 1)] = (int16_t)v;
        length();
    }
}

ZX_HOT void zxsnd_beeper(uint8_t fe) {
    const uint64_t now = zx_now();
    upto(now);
    acc += (uint32_t)(now - last_t) * BEEPS[level];
    last_t = now;
    level = fe >> 3 & 3;
}
ZX_HOT void zxsnd_run(void) { upto(zx_now()); }

int zxsnd_waiting(void) { return (int)(head - tail); }
void zxsnd_drop(void) { tail = head; }

int zxsnd_take(int16_t *s, int n) {
    int got = 0;
    for (int i = 0; i < n; i++) {
        if (tail != head) {
            last = ring[tail++ & (ZXSND_RING - 1)];
            got++;
        } else {
            last = (int16_t)(last - last / 32);     // (nothing: down to rest, no click)
        }
        s[i] = last;
    }
    return got;
}

void zxsnd_frame(void) {
    const uint32_t w = zx.vol_writes - vol_was, b = zx.beeps - beep_was;
    vol_was = zx.vol_writes;
    beep_was = zx.beeps;
    if (w >= DIGI_WRITES || b >= 2) busy = 30;
    else if (busy) busy--;
}
bool zxsnd_busy(void) { return busy > 0; }

// ---- as the console's own tones --------------------------------------------------------------
// The AY's volumes (about 3 dB a step) on the console's 2 dB ones, 2 dB under the top: as loud as a cartridge
static const uint8_t ATT[16] = {15, 15, 15, 15, 15, 14, 13, 11, 10, 9, 8, 6, 5, 4, 2, 1};

#define TO_SN 1.0092f                   // the AY's periods, at 1.77 MHz, as the console's
int zxsnd_tones(uint8_t *psg) {
    static uint32_t env_seen;
    static uint64_t env_at;
    static uint8_t noise_was = 0xFF;
    const uint8_t *r = zx.ay.regs;
    const uint64_t now = zx_now() >> 1;           // (the AY's clocks)
    if (zx.env_writes != env_seen) {
        env_seen = zx.env_writes;
        env_at = now;
    }
    const uint16_t ep = (uint16_t)(r[11] | r[12] << 8);
    // each channel's level, and its period as the console's
    int att[3], n[3];
    bool tone[3], noise[3];
    for (int k = 0; k < 3; k++) {
        int lv = r[8 + k] & 15;
        n[k] = (int)lroundf((float)(r[2 * k] | (r[2 * k + 1] & 15) << 8) * TO_SN);
        tone[k] = !(r[7] >> k & 1);
        noise[k] = !(r[7] >> (3 + k) & 1);
        if (r[8 + k] & 16) {
            const uint8_t sh = r[13] & 15;
            const bool loops = (sh & 9) == 8;
            if (loops && ep && ep < 140) {               // a fast one: a wave of its own, or a rough average
                lv = 11;
                if (!tone[k] || n[k] < 8) {
                    tone[k] = true;
                    n[k] = (int)((float)ep * ((sh & 2) ? 32.0f : 16.0f) * TO_SN);
                }
            } else {
                const uint64_t dt = now - env_at;
                lv = ay2sn_env_level(sh, ep, dt > 0x7FFFFFFF ? 0x7FFFFFFF : (uint32_t)dt);
            }
        }
        att[k] = ATT[lv];
        if (tone[k] && n[k] < 5) tone[k] = false;       // (too high to hear: a level, for samples)
        if (!tone[k] && !noise[k]) att[k] = 15;
    }
    // The console's lowest note is 109 Hz. One lower voice can be played by
    // its noise as a pulse, clocked by tone 3: 15 times lower.
    int bass = -1, natt = 15, on[3] = {0, 1, 2};
    for (int k = 0; k < 3; k++)
        if (noise[k] && att[k] < natt) natt = att[k];
    for (int k = 0; k < 3; k++)
        if (tone[k] && att[k] < 15 && n[k] > 1023 && (bass < 0 || att[k] < att[bass])) bass = k;
    if (bass >= 0 && natt <= att[bass]) bass = -1;      // a drum over it: the noise is that
    if (bass >= 0 && bass != 2) on[bass] = 2, on[2] = bass;     // which tone each voice has
    int m = 0;
    for (int k = 0; k < 3; k++) {
        const int t = on[k];
        int p = n[k], a = tone[k] ? att[k] : 15;
        if (k == bass) {
            p = (n[k] + 7) / 15;
            a = 15;
        } else if (p > 1023) {
            a = 15;                                     // (a second low voice: silent, not an octave up)
        }
        if (a < 15 || k == bass) {
            psg[m++] = (uint8_t)(0x80 | t << 5 | (p & 15));
            psg[m++] = (uint8_t)(p >> 4 & 63);
        }
        psg[m++] = (uint8_t)(0x90 | t << 5 | a);
    }
    uint8_t reg = noise_was;
    int na = 15;
    if (bass >= 0) {
        reg = 3;
        na = att[bass] > 3 ? att[bass] - 4 : 0;         // (a thin pulse: a little louder)
    } else if (natt < 15) {
        const int np = r[6] & 31;
        reg = np < 22 ? 4 : 5;            // (the console's rates: 7 and 3.5 kHz)
        na = natt;
    }
    if (reg != noise_was && reg != 0xFF) psg[m++] = (uint8_t)(0xE0 | reg);
    noise_was = reg;
    psg[m++] = (uint8_t)(0xF0 | na);
    return m;
}
