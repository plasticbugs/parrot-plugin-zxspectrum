// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// host.c -- the machine alone on a computer, as fast as it goes: for tests,
// comparing with MAME and looking at many games. See usage() below.
//
//   sh test/host.sh OUT          builds it
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fdc.h"
#include "snap.h"
#include "tape.h"
#include "zx.h"
#include "zxsnd.h"

static uint8_t ram[0x20000], rom[0x10000], disk_mem[2][DISK_BYTES];
static uint32_t pictures, changes, last_hash;
static uint8_t shot_pix[6144], shot_att[6144], shot_border;

static uint32_t hash(const void *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 16777619u;
    return h;
}
static FILE *pixf;                      // -pixlog: every picture, for the encoder's bench
static void on_picture(void) {
    memcpy(shot_pix, zx.pix, sizeof shot_pix);
    memcpy(shot_att, zx.att, sizeof shot_att);
    shot_border = zx.border;
    pictures++;
    const uint32_t h = hash(zx.pix, sizeof zx.pix) ^ hash(zx.att, sizeof zx.att);
    if (h != last_hash) changes++;
    last_hash = h;
    if (pixf) {
        fwrite(zx.pix, 1, sizeof zx.pix, pixf);
        fwrite(zx.att, 1, sizeof zx.att, pixf);
    }
}

// every file read, freed at the end (Linux's sanitizer looks for leaks)
static uint8_t *loaded[16];
static int nloaded;
static void free_all(void) {
    while (nloaded) free(loaded[--nloaded]);
}
static uint8_t *load(const char *path, long *size) {
    if (nloaded == 16) { fprintf(stderr, "too many files\n"); exit(2); }
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "can't open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    rewind(f);
    uint8_t *p = malloc((size_t)*size + 1);
    if (!p) exit(2);
    loaded[nloaded++] = p;
    if (fread(p, 1, (size_t)*size, f) != (size_t)*size) exit(2);
    fclose(f);
    return p;
}

static void shot(const char *path) {    // the Spectrum's own colours (as MAME's), no border
    FILE *f = fopen(path, "wb");
    fprintf(f, "P6\n256 192\n255\n");
    const bool flash = zx.frames >> 4 & 1;
    for (int y = 0; y < 192; y++)
        for (int x = 0; x < 256; x++) {
            const uint8_t a = shot_att[y * 32 + x / 8];
            int on = shot_pix[y * 32 + x / 8] >> (7 - x % 8) & 1;
            if ((a & 0x80) && flash) on = !on;
            const int c = on ? a & 7 : a >> 3 & 7, v = a & 0x40 ? 255 : 0xBF;
            const uint8_t o[3] = {(uint8_t)(c & 2 ? v : 0), (uint8_t)(c & 4 ? v : 0), (uint8_t)(c & 1 ? v : 0)};
            fwrite(o, 1, 3, f);
        }
    fclose(f);
}
static void text_out(void) {            // the screen's text in the ROM's letters
    const uint8_t *font = rom + (zx.model == ZX_PLUS3 ? 0xC000 : zx.model ? 0x4000 : 0) + 0x3D00;
    const uint8_t *s = ram + (zx.p7ffd & 8 ? 7 : 5) * 0x4000;
    printf("text ");
    for (int r = 0; r < 24; r++) {
        int spaces = 0, any = 0;
        for (int c = 0; c < 32; c++) {
            uint8_t g[8];
            int hit = 0;
            for (int y = 0; y < 8; y++) g[y] = s[(r & 0x18) << 8 | y << 8 | (r & 7) << 5 | c];
            for (int inv = 0; inv < 2 && !hit; inv++) {
                for (int ch = 33; ch < 128 && !hit; ch++)
                    if (!memcmp(font + (ch - 32) * 8, g, 8)) hit = ch;
                for (int y = 0; y < 8; y++) g[y] ^= 0xFF;
            }
            if (!hit) { spaces++; continue; }
            if (spaces && any) putchar(' ');
            putchar(hit);
            spaces = 0;
            any = 1;
        }
        if (any) putchar('/');
    }
    putchar('\n');
}

static FILE *iof, *ztf;
static double t_off;
static void on_out(uint16_t port, uint8_t v) { if (iof) fprintf(iof, "%.0f O %04X %02X\n", (double)zx_now() + t_off, port, v); }
static void on_in(uint16_t port, uint8_t v) { if (iof) fprintf(iof, "%.0f I %04X %02X\n", (double)zx_now() + t_off, port, v); }
static void on_fdc(const char *what, const uint8_t *b, int n) {
    printf("fdc %.3f t%d %s", (double)zx_now() / zx.hz, fdc_track(), what);
    for (int i = 0; i < n; i++) printf(" %02X", b[i]);
    printf("\n");
}
void host_trace(specz80_t *z);
void host_trace(specz80_t *z) { if (ztf) fprintf(ztf, "%.0f %04X\n", (double)zx_now() + t_off, z->pc.w); }

static void usage(void) {
    fprintf(stderr, "host -roms DIR [-model 48|128|plus2|plus3] [-disk FILE] [-flip] [-tape FILE] [-snap FILE]\n"
                    "     [-key NAME:FROM:TO]... [-type TEXT:FRAME] [-frames N] [-shot N]... [-every N] [-out PREFIX] [-wav FILE]\n"
                    "     [-log] [-text] [-fdc] [-iolog FILE] [-ztrace FILE] [-swap FILE:FRAME] [-ramdump N] [-asmame] [-pixlog FILE]\n");
    exit(2);
}

static int key_named(const char *n) {
    static const struct { const char *n; int k; } T[] = {
        {"enter", K_ENTER}, {"space", K_SPACE}, {"caps", K_CAPS}, {"sym", K_SYM}, {"jup", 100 + JOY_UP}, {"jdown", 100 + JOY_DOWN},
        {"jleft", 100 + JOY_LEFT}, {"jright", 100 + JOY_RIGHT}, {"fire", 100 + JOY_FIRE}};
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++)
        if (!strcmp(T[i].n, n)) return T[i].k;
    static const char C[] = ".zxcvasdfgqwert1234509876poiuy.lkjh..mnb";
    const char *p = strlen(n) == 1 ? strchr(C, n[0]) : NULL;
    if (!p) { fprintf(stderr, "no key %s\n", n); exit(2); }
    return (int)(p - C);
}
static void key(int k, bool down) {
    if (k < 100) zx_key(k, down);
    else zx.kempston = (uint8_t)(down ? zx.kempston | (k - 100) : zx.kempston & ~(k - 100));
}

int main(int argc, char **argv) {
    atexit(free_all);
    const char *roms = NULL, *disk = NULL, *tape = NULL, *snapf = NULL, *out = "shot", *wav = NULL, *swap = NULL;
    int model = -1, frames = 500, every = 0, ramdump = -1, nkey = 0, nshot = 0, swap_at = -1;
    bool log = false, text = false, flip = false, asmame = false, fdclog = false;
    static struct { int k, from, to; } keys[1024];
    static int shots[256];
    char path[1024], sname[1024];
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *b = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "-log")) log = true;
        else if (!strcmp(a, "-text")) text = true;
        else if (!strcmp(a, "-flip")) flip = true;
        else if (!strcmp(a, "-asmame")) asmame = true;
        else if (!strcmp(a, "-fdc")) fdclog = true;
        else if (!b) usage();
        else {
            i++;
            if (!strcmp(a, "-roms")) roms = b;
            else if (!strcmp(a, "-model")) model = !strcmp(b, "48") ? 0 : !strcmp(b, "128") ? 1 : !strcmp(b, "plus2") ? 2 : 3;
            else if (!strcmp(a, "-disk")) disk = b;
            else if (!strcmp(a, "-tape")) tape = b;
            else if (!strcmp(a, "-snap")) snapf = b;
            else if (!strcmp(a, "-out")) out = b;
            else if (!strcmp(a, "-wav")) wav = b;
            else if (!strcmp(a, "-pixlog")) pixf = fopen(b, "wb");
            else if (!strcmp(a, "-iolog")) iof = fopen(b, "w");
            else if (!strcmp(a, "-ztrace")) ztf = fopen(b, "w");
            else if (!strcmp(a, "-frames")) frames = atoi(b);
            else if (!strcmp(a, "-every")) every = atoi(b);
            else if (!strcmp(a, "-ramdump")) ramdump = atoi(b);
            else if (!strcmp(a, "-shot") && nshot < 256) shots[nshot++] = atoi(b);
            else if (!strcmp(a, "-swap")) {
                snprintf(sname, sizeof sname, "%s", b);
                char *c = strrchr(sname, ':');
                if (!c) usage();
                *c = 0;
                swap_at = atoi(c + 1);
                swap = sname;
            } else if (!strcmp(a, "-key") && nkey < 1024) {
                char n[16];
                if (sscanf(b, "%15[^:]:%d:%d", n, &keys[nkey].from, &keys[nkey].to) != 3) usage();
                keys[nkey++].k = key_named(n);
            } else if (!strcmp(a, "-type")) {       // TEXT:FRAME, a key every 8 frames (\n: ENTER, ^x: with SYMBOL SHIFT)
                const char *c = strrchr(b, ':');
                int f = c ? atoi(c + 1) : 100;
                for (const char *q = b; q < c && nkey < 1022; q++, f += 10) {
                    char n[2] = {*q, 0};
                    if (*q == '^') { n[0] = *++q; keys[nkey].k = K_SYM; keys[nkey].from = f - 1; keys[nkey++].to = f + 6; }
                    int k;
                    if (*q == '\\') k = K_ENTER, q++;
                    else if (*q == ' ') k = K_SPACE;
                    else k = key_named(n);
                    keys[nkey].k = k; keys[nkey].from = f; keys[nkey++].to = f + 5;
                }
            } else usage();
        }
    }
    if (!roms) usage();
    long n;
    uint8_t *sn = NULL;
    long sn_n = 0;
    if (snapf) {
        sn = load(snapf, &sn_n);
        const int m = snap_model(sn, (uint32_t)sn_n);
        if (m < 0) { printf("not a snapshot\n"); return 3; }
        if (model < 0) model = m;
    }
    if (model < 0) model = disk ? ZX_PLUS3 : ZX_48;
    static const char *const RN[] = {"48.rom", "128.rom", "plus2.rom", "plus3.rom"};
    snprintf(path, sizeof path, "%s/%s", roms, RN[model]);
    memcpy(rom, load(path, &n), (size_t)n);
    zx_picture = on_picture;
    zx_init(model, ram, rom);
    zx.as_mame = asmame;
    if (getenv("ZXSHIFT")) zx.z.ct0 += atoi(getenv("ZXSHIFT"));  // (the ULA's place in the frame, tried)
    if (getenv("ZXINT")) zx.z.int_from = atoi(getenv("ZXINT"));
    if (getenv("ZXIDLE")) zx.z.idle_held = atoi(getenv("ZXIDLE"));
    if (getenv("ZXFLOAT")) zx.disp_t += atoi(getenv("ZXFLOAT"));
    zxsnd_init(59900, 100);
    zxsnd_reset();
    if (iof) zx_host_out = on_out, zx_host_in = on_in;
    if (fdclog) fdc_host_log = on_fdc;
    if (disk) {
        uint8_t *im = load(disk, &n);
        if (!disk_open(&fdc_disk, disk_mem[0], im, (uint32_t)n, NULL)) { printf("not a disk image\n"); return 3; }
        fdc_disk.flip = flip;
    }
    if (tape) {
        uint8_t *im = load(tape, &n);
        if (!tape_open(im, (uint32_t)n)) { printf("not a tape\n"); return 3; }
    }
    if (sn && !snap_load(sn, (uint32_t)sn_n)) { printf("the snapshot didn't load\n"); return 3; }
    FILE *wf = wav ? fopen(wav, "wb") : NULL;
    uint32_t wn = 0;
    if (wf) fseek(wf, 44, SEEK_SET);
    for (int fr = 0; fr < frames; fr++) {
        for (int k = 0; k < nkey; k++) {
            if (fr == keys[k].from) key(keys[k].k, true);
            if (fr == keys[k].to) key(keys[k].k, false);
        }
        if (fr == swap_at) {
            uint8_t *im = load(swap, &n);
            disk_open(&fdc_disk, disk_mem[1], im, (uint32_t)n, NULL);
        }
        zx_run(zx.frame_t);
        zxsnd_run();
        zxsnd_frame();
        int16_t s[256];
        const int have = zxsnd_waiting();
        zxsnd_take(s, have > 256 ? 256 : have);
        if (wf) fwrite(s, 2, (size_t)have, wf), wn += (uint32_t)have;
        bool take = every && fr % every == every - 1;
        for (int k = 0; k < nshot; k++) take |= shots[k] == fr;
        if (take) {
            snprintf(path, sizeof path, "%s-%05d.ppm", out, fr);
            shot(path);
        }
        if (fr == ramdump) {
            snprintf(path, sizeof path, "%s-%05d.ram", out, fr);
            FILE *f = fopen(path, "wb");
            fwrite(ram, 1, sizeof ram, f);
            fclose(f);
        }
        if (log && fr % 50 == 49)
            printf("fr %d pc %04X sp %04X 7ffd %02X 1ffd %02X border %d changes %u reads %u trk %d tape %d/%d%s\n", fr, zx.z.pc.w, zx.z.sp.w, zx.p7ffd, zx.p1ffd,
                   zx.border, changes, fdc_reads, fdc_track(), tape_at(), tape_blocks(), tape_playing() ? " playing" : "");
    }
    if (wf) {
        const uint32_t rate = 5976, d = wn * 2, h[11] = {0x46464952, d + 36, 0x45564157, 0x20746D66, 16, 0x00010001, rate, rate * 2, 0x00100002, 0x61746164, d};
        rewind(wf);
        fwrite(h, 4, 11, wf);
        fclose(wf);
    }
    if (pixf) fclose(pixf);
    if (iof) fclose(iof);
    if (ztf) fclose(ztf);
    if (text) text_out();
    printf("end pc %04X sp %04X iff %d halt %d changes %u reads %u writes %u pictures %u ram %08X border %d\n", zx.z.pc.w, zx.z.sp.w, zx.z.iff1, zx.z.halt,
           changes, fdc_reads, fdc_disk.writes, pictures, hash(ram, sizeof ram), shot_border);
    return 0;
}
