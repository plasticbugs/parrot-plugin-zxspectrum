// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// zxvid.c -- see zxvid.h.
#include "zxvid.h"

#include <string.h>

#include "cvframes.h"
#include "zx.h"

#define AT_PAT   0x0000                 // the console's tables
#define AT_COL   0x2000
#define AT_NAME  0x1800
#define AT_SPR   0x1B00
#define BRIDGE   3                      // bytes that needn't change but cost less than a new run

zxvid_stats_t zxvid_stats;

static uint8_t buf_a[2][ZXVID_CELLS], buf_b[2][ZXVID_CELLS];    // a picture's dots and colours, twice
static uint8_t (*cur)[ZXVID_CELLS] = buf_a, (*cap)[ZXVID_CELLS] = buf_b;    // being sent, being taken
static uint8_t vp[ZXVID_CELLS], vc[ZXVID_CELLS];                // what the video RAM holds
static bool pending;                    // cap is whole, and waits for cur to be sent
static bool sending;                    // cur isn't all there yet
static bool changed;                    // something of it was sent
static uint8_t border = 1;

// The Spectrum's eight colours as the console's, normal and BRIGHT: the
// nearest by eye (OKLab), but never the same for two of one brightness, so
// ink and paper that differ always do
static const uint8_t COLOUR[16] = {1, 4, 6, 13, 2, 7, 10, 14, 1, 5, 8, 13, 3, 7, 11, 15};
static uint8_t lut[512];

// ---- the runs that are left of a row -------------------------------------------------------------
static int row;                         // the next row of cells to look at (24: none)
static struct { uint16_t at; uint16_t n; } q[2 * 66];
static int qn, qi;
static uint8_t want_p[256], want_c[256];    // the row's bytes as they will be
static int fresh;                       // rows never sent: all of each, whatever the console has
static int heal_at;                     // where the writing again has got to

static uint8_t *mirror(uint16_t at) { return at < AT_COL ? &vp[at] : &vc[at - AT_COL]; }
static const uint8_t *wanted(uint16_t at) { return at < AT_COL ? &want_p[at & 255] : &want_c[at & 255]; }

static ZX_HOT void queue_runs(const uint8_t *mask, uint16_t base) {
    int from = -1, last = -8;
    for (int c = 0; c < 32; c++) {
        const uint8_t m = mask[c];
        if (!m) continue;
        for (int l = 0; l < 8; l++) {
            if (!(m >> l & 1)) continue;
            const int i = c * 8 + l;
            if (from >= 0 && i - last - 1 > BRIDGE) {
                q[qn].at = (uint16_t)(base + from);
                q[qn++].n = (uint16_t)(last - from + 1);
                from = -1;
            }
            if (from < 0) from = i;
            last = i;
        }
    }
    if (from >= 0) {
        q[qn].at = (uint16_t)(base + from);
        q[qn++].n = (uint16_t)(last - from + 1);
    }
}

// The bytes of a row that must change. A line of a cell is what it shows: dots
// all off show only the paper, all on only the ink, and a pair of colours the
// other way round shows the same with its dots turned over.
static ZX_HOT void look(int r) {
    uint8_t mp[32], mc[32];
    bool any = false;
    const int base = r * 256;
    qn = qi = 0;
    if (fresh) {
        fresh--;
        memcpy(want_p, cur[0] + base, 256);
        memcpy(want_c, cur[1] + base, 256);
        memset(mp, 0xFF, sizeof mp);
        queue_runs(mp, (uint16_t)(AT_PAT + base));
        queue_runs(mp, (uint16_t)(AT_COL + base));
        changed = true;
        return;
    }
    for (int c = 0; c < 32; c++) {
        const int o = base + c * 8;
        const uint32_t *p = (const uint32_t *)(const void *)(cur[0] + o), *k = (const uint32_t *)(const void *)(cur[1] + o);
        const uint32_t *hp = (const uint32_t *)(const void *)(vp + o), *hk = (const uint32_t *)(const void *)(vc + o);
        mp[c] = mc[c] = 0;
        if (p[0] == hp[0] && p[1] == hp[1] && k[0] == hk[0] && k[1] == hk[1]) continue;
        uint32_t *wp = (uint32_t *)(void *)(want_p + c * 8), *wk = (uint32_t *)(void *)(want_c + c * 8);
        wp[0] = hp[0];
        wp[1] = hp[1];
        wk[0] = hk[0];
        wk[1] = hk[1];
        for (int l = 0; l < 8; l++) {
            uint8_t np = cur[0][o + l], nk = cur[1][o + l];
            const uint8_t op = vp[o + l], ok = vc[o + l];
            if (nk >> 4 == (nk & 15)) np = 0;                       // (one colour: no dots)
            else if (np == 0xFF) {
                np = 0;
                nk = nk >> 4;
            }
            if (!np) {                                              // one colour: what does it with one byte at most?
                const uint8_t x = nk & 15;
                if (op == 0) {
                    if ((ok & 15) == x) continue;
                    nk = (uint8_t)((cur[1][o + l] & 0xF0) | x);
                } else if (op == 0xFF) {
                    if (ok >> 4 == x) continue;
                    nk = (uint8_t)(x << 4 | x);
                    np = op;
                } else if (ok >> 4 == x && (ok & 15) == x) {
                    continue;
                } else if ((ok & 15) == x) {
                    nk = ok;
                } else if (ok >> 4 == x) {
                    nk = ok;
                    np = 0xFF;
                } else {
                    nk = (uint8_t)(x << 4 | x);
                    np = op;
                }
            } else if (nk != ok && ok == (uint8_t)(nk << 4 | nk >> 4)) {
                nk = ok;
                np = (uint8_t)~np;
            }
            if (np != op) {
                want_p[c * 8 + l] = np;
                mp[c] |= (uint8_t)(1 << l);
                any = true;
            }
            if (nk != ok) {
                want_c[c * 8 + l] = nk;
                mc[c] |= (uint8_t)(1 << l);
                any = true;
            }
        }
    }
    if (!any) return;
    // (bridged bytes are written again as they are)
    for (int c = 0; c < 32; c++) {
        const int o = base + c * 8;
        if (!mp[c] && !mc[c]) {
            memcpy(want_p + c * 8, vp + o, 8);
            memcpy(want_c + c * 8, vc + o, 8);
        }
    }
    queue_runs(mp, (uint16_t)(AT_PAT + base));
    queue_runs(mc, (uint16_t)(AT_COL + base));
    changed = true;
}

static void start(void) {               // the picture that waits is the one to send now
    uint8_t (*const t)[ZXVID_CELLS] = cur;
    cur = cap;
    cap = t;
    zx.pix = cap[0];
    zx.att = cap[1];
    pending = false;
    zx.want = true;
    sending = true;
    changed = false;
    row = 0;
    qn = qi = 0;
}

// The next run to send: false when the console has all there is
static ZX_HOT bool next_run(void) {
    for (;;) {
        if (qi < qn) return true;
        if (sending) {
            while (row < 24) {
                look(row++);
                if (qn) return true;
            }
            sending = false;
            zxvid_stats.pictures++;
            if (!changed) zxvid_stats.same++;
        }
        if (!pending) return false;
        start();
    }
}

// ---- filling a list ----------------------------------------------------------------------------
#define LEAST (ARC_RUN_T + ARC_BYTE_T)

// video RAM that needn't change, written again: a byte the console once
// misread lasts a second or so, not for ever
static ZX_HOT void heal(arc_list_t *l, int room) {
    int n = room > 64 ? 64 : room;
    uint16_t at;
    const uint8_t *from;
    static uint8_t names[64];
    if (heal_at < ZXVID_CELLS) {
        at = (uint16_t)(AT_PAT + heal_at);
        from = vp + heal_at;
        if (n > ZXVID_CELLS - heal_at) n = ZXVID_CELLS - heal_at;
    } else if (heal_at < 2 * ZXVID_CELLS) {
        at = (uint16_t)(AT_COL + heal_at - ZXVID_CELLS);
        from = vc + (heal_at - ZXVID_CELLS);
        if (n > 2 * ZXVID_CELLS - heal_at) n = 2 * ZXVID_CELLS - heal_at;
    } else if (heal_at < 2 * ZXVID_CELLS + 768) {
        const int o = heal_at - 2 * ZXVID_CELLS;
        at = (uint16_t)(AT_NAME + o);
        if (n > 768 - o) n = 768 - o;
        for (int i = 0; i < n; i++) names[i] = (uint8_t)(o + i);
        from = names;
    } else {
        at = AT_SPR;                    // no sprites
        names[0] = 0xD0;
        from = names;
        n = 1;
    }
    arc_list_run_bytes(l, at, from, n);
    heal_at += n;
    if (heal_at > 2 * ZXVID_CELLS + 768) heal_at = 0;
    zxvid_stats.heals += (uint32_t)n;
}

static ZX_HOT void fill(arc_list_t *l, uint32_t until) {
    const int byte_t = l->vblank ? ARC_BYTE_VB_T : ARC_BYTE_T;
    for (;;) {
        const int avail = (int)until - (int)l->t;
        int room = (avail - ARC_RUN_T) / byte_t;
        if (avail < LEAST || room < 1 || l->n > CVF_LIST_MAX - 300) return;
        if (room > 255) room = 255;
        if (!next_run()) {
            if (l->n > CVF_LIST_MAX - 900) return;
            heal(l, room);
            continue;
        }
        const uint16_t at = q[qi].at;
        int n = q[qi].n;
        if (n > room) n = room;
        const uint8_t *w = wanted(at);
        memcpy(mirror(at), w, (size_t)n);
        arc_list_run_bytes(l, at, w, n);
        zxvid_stats.bytes += (uint32_t)n;
        zxvid_stats.runs++;
        if (n == q[qi].n) {
            qi++;
        } else {
            q[qi].at = (uint16_t)(at + n);
            q[qi].n = (uint16_t)(q[qi].n - n);
        }
    }
}

// ---- the lists ------------------------------------------------------------------------------------
// one of the VDP's registers each list, all of them in 8, and the border's always
static int regs(uint8_t *r) {
    static const uint8_t R[8] = {0x02, 0xE2, AT_NAME >> 10, 0xFF, 0x03, AT_SPR >> 7, 0x00, 0x00};
    static uint8_t k;
    r[0] = 7;
    r[1] = border;
    if (++k == 7) k = 0;
    r[2] = k;
    r[3] = R[k];
    return 2;
}

// The samples, each sound byte only when it says something new: the time
// between two that do is one run's, not two's.
size_t zxvid_pcm_list(uint8_t *buf, arc_dac_t *dac, const int16_t *s) {
    static uint8_t was[3] = {0xFF, 0xFF, 0xFF};
    uint8_t rg[4];
    const arc_pcm_t *p = arc_dac_samples(dac, s, ARC_PCM_N);
    const int nr = regs(rg);
    arc_list_t l = {buf, 0, 0, 0, true};
    for (int i = 0; i < nr; i++) arc_list_reg(&l, rg[2 * i], rg[2 * i + 1]);
    arc_list_end_blank(&l);
    int taken = 0;
    for (int k = 0; k < ARC_PCM_N; k++) {
        uint8_t b[12], o[12];
        const int n = arc_pcm_bytes(p, k, b, &taken);
        int m = 0;
        for (int i = 0; i < n; i++) {
            const uint8_t v = b[i];
            if (i < 3) {                                        // a volume: only if it changes (all of them every 32nd sample)
                uint8_t *w = &was[v >> 5 & 3];
                if (*w == v && (k & 31)) continue;
                *w = v;
            }
            o[m++] = v;
        }
        if (k + 1 == ARC_PCM_N) {
            if (m) arc_list_psg(&l, o, m);
            // (the rest of the list's time, so that each is as long as the last)
            fill(&l, ARC_PCM_LIST_T - ARC_END_T);
            break;
        }
        if (m) {
            const uint32_t until = arc_pcm_at(k + 1);
            const int avail = (int)until - (int)l.t - (ARC_PSG_T + ARC_PSG_BYTE_T * m);
            for (int r = arc_pcm_align(avail, 1, 1); r > 0; r--) {
                o[m] = o[m - 1];
                m++;
            }
            arc_list_psg(&l, o, m);
        }
        // up to the next sample that has something to say
        int next = k + 1;
        while (next < ARC_PCM_N - 1 && taken >= p->nmore && (next & 31)) {
            const uint8_t *x = p->s[next];
            if (was[x[0] >> 5 & 3] != x[0] || was[x[1] >> 5 & 3] != x[1] || was[x[2] >> 5 & 3] != x[2]) break;
            next++;
        }
        fill(&l, arc_pcm_at(next));
        k = next - 1;
    }
    zxvid_stats.lists++;
    if (sending) zxvid_stats.busy++;
    return arc_list_end(&l);
}

size_t zxvid_plain_list(uint8_t *buf, const uint8_t *psg, int n) {
    arc_list_t l;
    uint8_t rg[4];
    const int nr = regs(rg);
    arc_list_plain(&l, buf);
    for (int i = 0; i < nr; i++) arc_list_reg(&l, rg[2 * i], rg[2 * i + 1]);
    fill(&l, ARC_VB_LIMIT - ARC_END_VB_T);
    arc_list_end_blank(&l);
    if (n > 0) arc_list_psg(&l, psg, n);
    fill(&l, ARC_LIST_LIMIT - ARC_END_T);
    zxvid_stats.lists++;
    if (sending) zxvid_stats.busy++;
    return arc_list_end(&l);
}

// ---- pictures -----------------------------------------------------------------------------------
void zxvid_init(void) {
    for (int a = 0; a < 256; a++) {
        const int b = a >> 3 & 8;
        const uint8_t ink = COLOUR[b | (a & 7)], paper = COLOUR[b | (a >> 3 & 7)];
        lut[a] = (uint8_t)(ink << 4 | paper);
        lut[256 + a] = a & 0x80 ? (uint8_t)(paper << 4 | ink) : lut[a];
    }
    memset(vp, 0, sizeof vp);
    memset(vc, 0x11, sizeof vc);
    heal_at = 0;
    fresh = 24;
    zx.pix = cap[0];
    zx.att = cap[1];
    zx.lut = lut;
}
bool zxvid_wants(void) { return !pending; }
void zxvid_taken(void) {
    pending = true;
    zx.want = false;
    if (!sending) start();
}
void zxvid_border(uint8_t c) { border = COLOUR[c & 7]; }
uint8_t *zxvid_pat(void) { return cap[0]; }
uint8_t *zxvid_col(void) { return cap[1]; }
