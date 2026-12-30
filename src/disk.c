// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// disk.c -- see disk.h. The .ipf reader is written from the public
// description of the format ("IPF documentation", J. Louis-Guerin), the
// .dsk reader from the CPC emulators' description of theirs.
#include "disk.h"

#include <string.h>

_Static_assert(sizeof(disk_track_t) == DISK_BLOCK, "a track's block");

uint16_t disk_crc(uint16_t crc, uint8_t v) {
    crc = (uint16_t)(crc >> 8 | crc << 8);
    crc ^= v;
    crc ^= (crc & 0xFF) >> 4;
    crc ^= (uint16_t)(crc << 12);
    crc ^= (uint16_t)((crc & 0xFF) << 5);
    return crc;
}

// ---- cells -----------------------------------------------------------------------------------
static uint32_t get16(const disk_track_t *t, uint32_t c) {
    uint32_t v = 0;
    if (c >= t->ncells) c %= t->ncells;
    if (c + 24 <= t->ncells) {
        const uint8_t *p = t->cells + (c >> 3);
        v = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
        return v >> (8 - (c & 7)) & 0xFFFF;
    }
    for (int i = 0; i < 16; i++) {
        v = v << 1 | (t->cells[c >> 3] >> (7 - (c & 7)) & 1);
        if (++c == t->ncells) c = 0;
    }
    return v;
}
static void put16(disk_track_t *t, uint32_t c, uint32_t v) {
    if (c >= t->ncells) c %= t->ncells;
    if (c + 16 <= t->ncells) {
        uint8_t *p = t->cells + (c >> 3);
        const int s = c & 7;
        if (!s) {
            p[0] = (uint8_t)(v >> 8);
            p[1] = (uint8_t)v;
            return;
        }
        p[0] = (uint8_t)((p[0] & ~(0xFF >> s)) | v >> (8 + s));
        p[1] = (uint8_t)(v >> s);
        p[2] = (uint8_t)((p[2] & (0xFF >> s)) | v << (8 - s));
        return;
    }
    for (int i = 15; i >= 0; i--) {
        const uint8_t b = (uint8_t)(0x80 >> (c & 7));
        t->cells[c >> 3] = (uint8_t)(v >> i & 1 ? t->cells[c >> 3] | b : t->cells[c >> 3] & ~b);
        if (++c == t->ncells) c = 0;
    }
}
uint8_t disk_byte(const disk_track_t *t, uint32_t c) {
    uint32_t v = get16(t, c) & 0x5555;
    v = (v | v >> 1) & 0x3333;
    v = (v | v >> 2) & 0x0F0F;
    return (uint8_t)(v | v >> 4);
}
static uint32_t mfm(uint32_t v, int prev) {
    v = (v | v << 4) & 0x0F0F;
    v = (v | v << 2) & 0x3333;
    v = (v | v << 1) & 0x5555;
    return v | (~(v << 1 | v >> 1 | (uint32_t)prev << 15) & 0xAAAA);
}
int disk_put(disk_track_t *t, uint32_t c, uint8_t v, int prev) {
    put16(t, c, mfm(v, prev));
    return v & 1;
}
void disk_put_sync(disk_track_t *t, uint32_t c, uint16_t cells) { put16(t, c, cells); }

// the marks: three or more 4489s, and the byte after them
void disk_marks(disk_track_t *t) {
    t->nmarks = 0;
    const uint32_t n = t->ncells, bytes = n >> 3;
    if (!n) return;
    for (uint32_t i = 0; i < bytes; i++) {
        // 0100 0100 1000 1001, wherever it begins in a byte: its second byte is one of 8
        const uint32_t w = get16(t, i * 8) << 16 | get16(t, i * 8 + 16);
        for (int s = 0; s < 8; s++) {
            if ((w >> (16 - s) & 0xFFFF) != 0x4489) continue;
            uint32_t c = i * 8 + (uint32_t)s;
            if (get16(t, c + n - 16) == 0x4489) continue;       // (not the first)
            int k = 1;
            while (k < 16 && get16(t, c + (uint32_t)k * 16) == 0x4489) k++;
            if (k < 3) continue;
            c += (uint32_t)k * 16;
            const uint8_t v = disk_byte(t, c);
            if (t->nmarks < DISK_MARKS) t->mark[t->nmarks++] = ((c + 16) % n) << 8 | v;
        }
    }
    // in the order they turn by (a sync over the index hole ends up first)
    for (int i = 1; i < t->nmarks; i++)
        for (int j = i; j > 0 && t->mark[j] < t->mark[j - 1]; j--) {
            const uint32_t m = t->mark[j];
            t->mark[j] = t->mark[j - 1];
            t->mark[j - 1] = m;
        }
}

// ---- writing a track from the start -------------------------------------------------------------
typedef struct {
    disk_track_t *t;
    uint32_t at;                        // the next cell
    int prev;                           // the last one
} pen_t;
static void pen_cells(pen_t *p, uint32_t v, int n) {    // n cells, at most 16
    if (n == 16) {
        put16(p->t, p->at, v);
    } else {
        for (int i = n - 1; i >= 0; i--) {
            const uint32_t c = (p->at + (uint32_t)(n - 1 - i)) % p->t->ncells;
            const uint8_t b = (uint8_t)(0x80 >> (c & 7));
            p->t->cells[c >> 3] = (uint8_t)(v >> i & 1 ? p->t->cells[c >> 3] | b : p->t->cells[c >> 3] & ~b);
        }
    }
    p->prev = v & 1;
    p->at += (uint32_t)n;
    if (p->at >= p->t->ncells) p->at -= p->t->ncells;
}
static void pen_byte(pen_t *p, uint8_t v) { pen_cells(p, mfm(v, p->prev), 16); }
static void pen_bit(pen_t *p, int b) { pen_cells(p, (uint32_t)((!p->prev && !b) << 1 | b), 2); }
static void pen_fill(pen_t *p, uint8_t v, int n) {
    while (n-- > 0) pen_byte(p, v);
}
static void pen_mark(pen_t *p, uint8_t v) {
    pen_fill(p, 0, 12);
    for (int i = 0; i < 3; i++) pen_cells(p, 0x4489, 16);
    pen_byte(p, v);
}

// ---- .ipf ----------------------------------------------------------------------------------
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// the gap after a block: two lists of samples, one laid from the gap's start,
// the other back from its end, each sample over and over for its length, and
// one without a length for what is left between them
typedef struct { const uint8_t *s; uint32_t bits, len; } gap_el_t;      // len: data bits, 0: what is left
static const uint8_t *gap_list(const uint8_t *p, const uint8_t *end, gap_el_t *e, int *n) {
    uint32_t len = 0;
    *n = 0;
    while (p < end && *p) {
        const int w = *p >> 5, type = *p & 31;
        uint32_t v = 0;
        p++;
        if (p + w > end) return NULL;
        for (int i = 0; i < w; i++) v = v << 8 | *p++;
        if (type == 1) {
            len = v;
        } else if (type == 2) {
            if (p + (v + 7) / 8 > end) return NULL;
            if (*n < 8 && v) e[(*n)++] = (gap_el_t){p, v, len};
            len = 0;
            p += (v + 7) / 8;
        } else {
            return NULL;
        }
    }
    return p < end ? p + 1 : NULL;
}
static void gap_run(pen_t *p, const gap_el_t *e, uint32_t n, uint32_t phase) {     // n data bits of a sample, from its bit phase
    phase %= e->bits;
    while (n) {
        if (e->bits == 8 && !phase && n >= 8) {
            pen_byte(p, *e->s);
            n -= 8;
            continue;
        }
        pen_bit(p, e->s[phase >> 3] >> (7 - (phase & 7)) & 1);
        if (++phase == e->bits) phase = 0;
        n--;
    }
}
static bool ipf_gap(pen_t *p, uint32_t cells, const uint8_t *g, const uint8_t *end, uint32_t flags, uint8_t value) {
    gap_el_t e[2][8];
    int n[2] = {0, 0};
    const gap_el_t plain = {&value, 8, 0};
    uint32_t left = cells / 2, fixed[2] = {0, 0};
    if (flags & 1 && !(g = gap_list(g, end, e[0], &n[0]))) return false;
    if (flags & 2 && !gap_list(g, end, e[1], &n[1])) return false;
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < n[k]; i++) fixed[k] += e[k][i].len;
    if (fixed[1] > left) fixed[1] = 0, n[1] = 0;
    if (fixed[0] + fixed[1] > left) fixed[0] = left - fixed[1];
    const uint32_t open = left - fixed[0] - fixed[1];
    uint32_t used = 0;
    const gap_el_t *f = NULL, *b = NULL;
    for (int i = 0; i < n[0]; i++) {
        if (!e[0][i].len) {
            f = &e[0][i];
            continue;
        }
        const uint32_t k = e[0][i].len < fixed[0] - used ? e[0][i].len : fixed[0] - used;
        gap_run(p, &e[0][i], k, 0);
        used += k;
    }
    for (int i = 0; i < n[1]; i++)
        if (!e[1][i].len) b = &e[1][i];
    if (!f && !b) f = n[0] ? &e[0][n[0] - 1] : &plain;
    const uint32_t fwd = f ? b ? open / 2 : open : 0, bwd = open - fwd;
    if (fwd) gap_run(p, f, fwd, 0);
    if (bwd) gap_run(p, b, bwd, b->bits - bwd % b->bits);       // (so that its last sample ends with the run)
    for (int i = 0; i < n[1]; i++)
        if (e[1][i].len) gap_run(p, &e[1][i], e[1][i].len, e[1][i].bits - e[1][i].len % e[1][i].bits);
    if (cells & 1) pen_cells(p, (uint32_t)!p->prev, 1);
    return true;
}

static bool ipf_track(disk_track_t *t, const uint8_t *im, const uint8_t *x, uint32_t xn) {
    const uint32_t blocks = be32(im + 40), cells = be32(im + 36);
    if (!blocks) return true;
    if (!cells || cells > DISK_CELLS || blocks > 64 || blocks * 32 > xn) return false;
    t->ncells = cells;
    pen_t p = {t, be32(im + 24) % cells, 0};
    for (uint32_t i = 0; i < blocks; i++) {
        const uint8_t *b = x + 32 * i, *end = x + xn;
        const uint32_t data = be32(b), gap = be32(b + 4), goff = be32(b + 8), flags = be32(b + 20), doff = be32(b + 28);
        if (doff >= xn || goff >= xn || be32(b + 16) != 1) return false;    // (1: MFM, all there is on these disks)
        const uint32_t from = p.at;
        for (const uint8_t *q = x + doff; q < end && *q;) {
            const int w = *q >> 5, type = *q & 31;
            uint32_t n = 0;
            q++;
            if (q + w > end) return false;
            for (int k = 0; k < w; k++) n = n << 8 | *q++;
            const uint32_t bits = flags & 4 ? n : n * 8;
            if (type != 5 && q + (bits + 7) / 8 > end) return false;
            const uint32_t at = p.at;
            switch (type) {
            case 1: case 4:                                     // cells as they are
                for (uint32_t k = 0; k < bits;) {
                    const int m = bits - k >= 16 && !(k & 7) ? 16 : 1;
                    pen_cells(&p, m == 16 ? (uint32_t)(q[k >> 3] << 8 | q[(k >> 3) + 1]) : (uint32_t)(q[k >> 3] >> (7 - (k & 7)) & 1), m);
                    k += (uint32_t)m;
                }
                break;
            case 2: case 3:                                     // data, and a gap in a block
                for (uint32_t k = 0; k < bits / 8; k++) pen_byte(&p, q[k]);
                for (uint32_t k = bits & ~7u; k < bits; k++) pen_bit(&p, q[k >> 3] >> (7 - (k & 7)) & 1);
                break;
            case 5:                                             // nothing sure: weak bits
                for (uint32_t k = 0; k < bits; k++) pen_bit(&p, (int)(k * 7 >> 2 & 1));
                if (t->weak_n < 2) {
                    t->weak[t->weak_n].from = at;
                    t->weak[t->weak_n++].to = p.at;
                }
                break;
            default: return false;
            }
            if (type != 5) q += (bits + 7) / 8;
        }
        const uint32_t is = (p.at + cells - from) % cells;
        if (is != data % cells) return false;
        if (!ipf_gap(&p, gap, x + goff, end, flags & 3, (uint8_t)be32(b + 24))) return false;
    }
    return true;
}

static bool ipf_open(disk_t *d, const uint8_t *im, uint32_t size, void (*task)(void)) {
    static uint32_t at[2 * DISK_TRACKS];                        // each track's IMGE, by its key
    uint32_t n = 0;
    for (uint32_t o = 0; o + 12 <= size;) {
        const uint32_t len = be32(im + o + 4);
        if (len < 12 || len > size - o) break;
        if (!memcmp(im + o, "IMGE", 4) && len >= 80) {
            if (n < 2 * DISK_TRACKS) at[n++] = o + 12;
        } else if (!memcmp(im + o, "DATA", 4) && len >= 28) {
            const uint32_t extra = be32(im + o + 12), key = be32(im + o + 24);
            if (extra > size - o - len) break;
            for (uint32_t i = 0; i < n; i++) {
                const uint8_t *g = im + at[i];
                const uint32_t t = be32(g), s = be32(g + 4);
                if (be32(g + 52) != key || t >= DISK_TRACKS || s > 1) continue;
                if (task) task();
                disk_track_t *k = disk_track(d, (int)t, (int)s);
                if (!ipf_track(k, g, im + o + len, extra)) k->ncells = 0;
                disk_marks(k);
                if (k->ncells && t >= d->tracks) d->tracks = (uint8_t)(t + 1);
                if (k->ncells && s) d->sides = 2;
                break;
            }
            o += extra;
        }
        o += len;
    }
    return d->tracks > 0;
}

// ---- .dsk ----------------------------------------------------------------------------------
static void dsk_track(disk_track_t *t, const uint8_t *k, uint32_t size, bool ext) {
    const int n = k[0x15];
    if (!n || n > 29) return;
    const uint8_t *end = k + size;
    uint32_t sum = 146;
    for (int i = 0; i < n; i++) {
        const uint8_t *s = k + 0x18 + 8 * i;
        const uint32_t one = 128u << (s[3] & 7), len = ext ? (uint32_t)(s[6] | s[7] << 8) : 128u << (k[0x14] & 7);
        sum += 62 + (len >= one && len < 2 * one ? len : len < one ? len : one);
    }
    uint32_t gap = k[0x16];
    const uint32_t turn = 6250;
    if (sum + gap * (uint32_t)n > turn) gap = sum + (uint32_t)n < turn ? (turn - sum) / (uint32_t)n : 1;
    uint32_t bytes = sum + gap * (uint32_t)n;
    if (bytes < turn) bytes = turn;
    if (bytes * 16 > DISK_CELLS) bytes = DISK_CELLS / 16;
    t->ncells = bytes * 16;
    pen_t p = {t, 0, 0};
    uint32_t left = bytes;
#define ROOM(b) (left > (b) + 2 ? (left -= (b), true) : false)
    if (ROOM(146)) {
        pen_fill(&p, 0x4E, 80);
        pen_fill(&p, 0, 12);
        for (int i = 0; i < 3; i++) pen_cells(&p, 0x5224, 16);
        pen_byte(&p, 0xFC);
        pen_fill(&p, 0x4E, 50);
    }
    const uint8_t *q = k + 0x100;
    for (int i = 0; i < n; i++) {
        const uint8_t *s = k + 0x18 + 8 * i;
        const uint8_t st1 = s[4], st2 = s[5];
        const uint32_t one = 128u << (s[3] & 7), len = ext ? (uint32_t)(s[6] | s[7] << 8) : 128u << (k[0x14] & 7);
        uint16_t c = 0xCDB4;                                    // (the CRC after three A1s)
        if (!ROOM(44u)) break;
        pen_mark(&p, 0xFE);
        c = disk_crc(c, 0xFE);
        for (int j = 0; j < 4; j++) {
            pen_byte(&p, s[j]);
            c = disk_crc(c, s[j]);
        }
        if ((st1 & 0x20) && !(st2 & 0x20)) c ^= 0xFFFF;
        pen_byte(&p, (uint8_t)(c >> 8));
        pen_byte(&p, (uint8_t)c);
        pen_fill(&p, 0x4E, 22);
        if ((st2 & 1) || !len) {                                // no data mark
            if (ROOM(gap)) pen_fill(&p, 0x4E, (int)gap);
            q += len;
            continue;
        }
        const uint32_t put = len < one ? len : len < 2 * one ? len : one;       // (more than one: copies of a weak sector)
        if (!ROOM(18 + put)) break;
        const uint8_t mark = st2 & 0x40 ? 0xF8 : 0xFB;
        pen_mark(&p, mark);
        c = disk_crc(0xCDB4, mark);
        const uint32_t from = p.at;
        for (uint32_t j = 0; j < put; j++) {
            const uint8_t v = q + j < end ? q[j] : 0;
            pen_byte(&p, v);
            if (j < one) c = disk_crc(c, v);
        }
        if (put <= one) {                                       // (its CRC, and what follows it, are in the image if there is more)
            if (st2 & 0x20) c ^= 0x55AA;
            pen_byte(&p, (uint8_t)(c >> 8));
            pen_byte(&p, (uint8_t)c);
        }
        if (len >= 2 * one && q + 2 * one <= end && t->weak_n < 2) {
            uint32_t a = 0, b = one;
            while (a < one && q[a] == q[one + a]) a++;
            while (b > a && q[b - 1] == q[one + b - 1]) b--;
            if (b > a) {
                t->weak[t->weak_n].from = from + a * 16;
                t->weak[t->weak_n++].to = from + b * 16;
            }
        }
        if (ROOM(gap)) pen_fill(&p, 0x4E, (int)gap);
        q += len;
    }
#undef ROOM
    pen_fill(&p, 0x4E, (int)((t->ncells - p.at) / 16));
}

static bool dsk_open(disk_t *d, const uint8_t *im, uint32_t size, void (*task)(void)) {
    const bool ext = !memcmp(im, "EXTENDED", 8);
    if (size < 0x200) return false;
    const int tracks = im[0x30], sides = im[0x31] == 2 ? 2 : 1;
    uint32_t at = 0x100;
    for (int i = 0; i < tracks * sides; i++) {
        const uint32_t len = ext ? (uint32_t)im[0x34 + i] << 8 : (uint32_t)(im[0x32] | im[0x33] << 8);
        if (!len) continue;
        if (at + 0x100 > size) break;
        if (task) task();
        const uint8_t *k = im + at;
        const int t = k[0x10], s = k[0x11];
        at += len;
        if (memcmp(k, "Track-Info", 10) || t >= DISK_TRACKS || s > 1) continue;
        disk_track_t *o = disk_track(d, t, s);
        dsk_track(o, k, size - (uint32_t)(k - im), ext);
        disk_marks(o);
        if (o->ncells && t >= d->tracks) d->tracks = (uint8_t)(t + 1);
        if (o->ncells && s) d->sides = 2;
    }
    return d->tracks > 0;
}

// ---- opening ---------------------------------------------------------------------------------
bool disk_is_image(const uint8_t *im, uint32_t size) {
    return size > 0x200 && (!memcmp(im, "CAPS", 4) || !memcmp(im, "MV - CPC", 8) || !memcmp(im, "EXTENDED", 8));
}

static void clear(disk_t *d, uint8_t *to) {
    memset(d, 0, sizeof *d);
    d->data = to;
    d->sides = 1;
    for (int i = 0; i < 2 * DISK_TRACKS; i++) memset(to + (uint32_t)i * DISK_BLOCK, 0, 24);
}

bool disk_open(disk_t *d, uint8_t *to, const uint8_t *im, uint32_t size, void (*task)(void)) {
    if (!disk_is_image(im, size)) return false;
    clear(d, to);
    const bool ok = im[0] == 'C' ? ipf_open(d, im, size, task) : dsk_open(d, im, size, task);
    d->two_heads = d->sides == 2 && d->tracks > 43;
    if (!ok) d->data = NULL;
    return ok;
}

void disk_blank(disk_t *d, uint8_t *to) {
    clear(d, to);
    d->tracks = 40;
    for (int t = 0; t < 40; t++) {
        disk_track_t *k = disk_track(d, t, 0);
        k->ncells = 6250 * 16;
        pen_t p = {k, 0, 0};
        pen_fill(&p, 0x4E, 146);
        for (int s = 1; s < 10; s++) {
            const uint8_t id[5] = {0xFE, (uint8_t)t, 0, (uint8_t)s, 2};
            uint16_t c = 0xCDB4;
            pen_mark(&p, 0xFE);
            c = disk_crc(c, 0xFE);
            for (int j = 1; j < 5; j++) {
                pen_byte(&p, id[j]);
                c = disk_crc(c, id[j]);
            }
            pen_byte(&p, (uint8_t)(c >> 8));
            pen_byte(&p, (uint8_t)c);
            pen_fill(&p, 0x4E, 22);
            pen_mark(&p, 0xFB);
            c = disk_crc(0xCDB4, 0xFB);
            for (int j = 0; j < 512; j++) {
                pen_byte(&p, 0xE5);
                c = disk_crc(c, 0xE5);
            }
            pen_byte(&p, (uint8_t)(c >> 8));
            pen_byte(&p, (uint8_t)c);
            pen_fill(&p, 0x4E, 82);
        }
        pen_fill(&p, 0x4E, (int)((k->ncells - p.at) / 16));
        disk_marks(k);
    }
}
