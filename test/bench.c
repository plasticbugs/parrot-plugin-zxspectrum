// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// bench.c -- the plugin's work for a list, for tools/armcount: the Spectrum
// for a list's time, the picture, the sound and the list, from a saved state
// (test/host.sh's program makes one: -state FRAME -stateout FILE).
// test/bench.sh builds it.
//
//   armcount.py BENCH.elf --load 0x11000000=GAME.state --load script=TEXT
//       --load fast_rom=THE_LAST_ROM_THEN_THE_ONE_BEFORE
//       --load 0x11100000=ROM0 --load 0x11104000=ROM1
//
// The script is lines: "tones" (the console's chip) and "key K FROM TO" (a
// key's number, or 100 and the Kempston joystick's bits, in frames).
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "arcade/arcdac.h"
#include "arcade/arclist.h"
#include "benchclock.h"
#include "cvframes.h"
#include "cvpsram.h"
#include "snap.h"
#include "zx.h"
#include "zxsnd.h"
#include "zxvid.h"

uint8_t fast_rom[0x8000];
char script[1024];
static uint8_t ram[0x20000];
static arc_dac_t dac;
static uint8_t list[CVF_LIST_MAX];
uint32_t pictures, bytes;
static struct { int key; uint32_t from, to; } keys[24];
static int nkeys;
static bool tones;

static void on_picture(void) {
    zxvid_border(zx.border);
    zxvid_taken();
}

static void bench_list(void) {
    static uint32_t run_t, f0;
    static int32_t behind;              // (as main.c's)
    const uint32_t t0 = bench_us();
    if (!f0) f0 = zx.frames;
    zx.want = behind == 0 && zxvid_wants();
    for (int i = 0; i < nkeys; i++) {
        const bool on = zx.frames - f0 >= keys[i].from && zx.frames - f0 < keys[i].to;
        if (keys[i].key < 100) zx_key(keys[i].key, on);
        else zx.kempston = (uint8_t)(on ? zx.kempston | (keys[i].key - 100) : zx.kempston & ~(keys[i].key - 100));
    }
    run_t += (uint32_t)((((uint64_t)(tones ? ARC_FRAME_T : ARC_PCM_PERIOD_T) * zx.hz) << 8) / ARC_CONSOLE_HZ);
    zx_run((int)(run_t >> 8));
    run_t &= 0xFF;
    zxsnd_run();
    zxsnd_frame();
    if (tones) {
        uint8_t psg[24];
        const int n = zxsnd_tones(psg);
        zxsnd_drop();
        bytes += zxvid_plain_list(list, psg, n);
    } else {
        int16_t s[ARC_PCM_N];
        zxsnd_take(s, ARC_PCM_N);
        bytes += zxvid_pcm_list(list, &dac, s);
    }
    pictures = zxvid_stats.pictures;
    behind += (int32_t)(bench_us() - t0) - 15900;
    if (behind < 0) behind = 0;
    if (behind > 60000) behind = 60000;
}

void __attribute__((noinline)) bench_mark(void) { __asm volatile("" ::: "memory"); }

int main(void) {
    static const uint8_t *roms[4];
    const uint8_t *state = (const uint8_t *)CVPSRAM_CACHED;
    arc_dac_init(&dac);
    zxvid_init();
    zx_picture = on_picture;
    zxsnd_init(ARC_PCM_PERIOD_T, ARC_PCM_N);
    for (char *p = script; *p;) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        if (!strcmp(p, "tones")) tones = true;
        else if (!strncmp(p, "key ", 4) && nkeys < 24) {
            char *q;
            keys[nkeys].key = (int)strtol(p + 4, &q, 10);
            keys[nkeys].from = (uint32_t)strtol(q, &q, 10);
            keys[nkeys++].to = (uint32_t)strtol(q, &q, 10);
        }
        if (!e) break;
        p = e + 1;
    }
    const int m = snap_state_model(state), n = m == ZX_48 ? 1 : m == ZX_PLUS3 ? 4 : 2;
    for (int p = 0; p < n; p++) roms[p] = n - 1 - p < 2 ? fast_rom + (n - 1 - p) * 0x4000 : (const uint8_t *)CVPSRAM_CACHED + 0x100000 + p * 0x4000;
    zx_init(m, ram, roms);
    zxsnd_reset();
    if (!snap_restore(state, SNAP_STATE)) for (;;) {}
    zxsnd_reset();
    for (;;) {
        bench_list();
        bench_mark();
    }
}

extern uint32_t __stack_top;
void __attribute__((naked, noreturn)) _start(void) { __asm volatile("ldr sp, =__stack_top\n bl main\n b ."); }
void *_sbrk(int n) { (void)n; return (void *)-1; }
