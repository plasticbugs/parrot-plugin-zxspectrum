// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// fdc.c -- see fdc.h. The Amstrad CPC plugin's controller (MIT, the Parrot
// Cart contributors, written from NEC's data sheet), changed to read a
// track's cells rather than a list of its sectors.
#include "fdc.h"

#include <string.h>

#define BYTE  16u                       // cells in a byte
#define SLACK 12u                       // the CPU this late still gets a byte

disk_t fdc_disk;
uint32_t fdc_reads;
#ifdef ZX_HOST
void (*fdc_host_log)(const char *what, const uint8_t *b, int n);
#define LOG(w, b, n) do { if (fdc_host_log) fdc_host_log(w, b, n); } while (0)
#else
#define LOG(w, b, n) (void)0
#endif

enum { IDLE, COMMAND, WAIT, READ, WRITE, FORMAT, RESULT };
struct fdc_state {
    uint8_t state;
    uint8_t cmd[9], ncmd, want;
    uint8_t res[7], nres, res_at;
    uint8_t pcn[4], seek_st0[4];        // each drive's track, and its seek's result
    uint8_t seek_done;                  // a bit for each: Sense Interrupt has something to say
    uint8_t srt, motor;
    uint8_t st0, st1, st2, r, turn;     // (turn: Read Track's sectors so far)
    uint8_t id[4], mark;                // the sector under the head: C H R N, its data's mark
    uint8_t fmt[4], nfmt, fmt_n;
    uint16_t crc;
    uint32_t data, at, len;             // its first byte's cell, the bytes to move, how many have been
    uint32_t rnd;                       // for weak bits
    uint32_t fpos;                      // Format: where on the track
    uint64_t seek_t[4];                 // when it gets there
    uint64_t motor_t, ready_t, last_t;  // (ready: when the next byte, or the result, comes)
} fdc_state;
#define f fdc_state
const uint32_t fdc_state_size = sizeof f;
_Static_assert(sizeof f <= FDC_STATE_MAX, "a saved state's room");

static disk_track_t *track(void) {
    const int side = fdc_disk.two_heads ? f.cmd[1] >> 2 & 1 : fdc_disk.flip;
    const int t = f.pcn[0];
    return t < DISK_TRACKS ? disk_track(&fdc_disk, t, side) : NULL;
}
static uint32_t turn_cells(void) {
    const disk_track_t *t = fdc_disk.data ? track() : NULL;
    return t && t->ncells ? t->ncells : 100000;
}
static bool ready(int us) { return us == 0 && f.motor && fdc_disk.data; }
int fdc_track(void) { return f.pcn[0]; }

void fdc_reset(void) {
    memset(&f, 0, sizeof f);
    f.srt = 12;
    f.rnd = 0x1234567;
}
void fdc_motor(bool on) {
    if (on && !f.motor) f.motor_t = fdc_now();
    f.motor = on;
}
bool fdc_motor_on(void) { return f.motor; }
uint64_t fdc_last(void) { return f.last_t; }

// ---- the disk turning ----------------------------------------------------------------------
static uint32_t head(uint64_t t) { return (uint32_t)((t - f.motor_t) % turn_cells()); }
static uint64_t until(uint64_t t, uint32_t at) {        // when the head is next at cell `at`
    const uint32_t n = turn_cells(), h = head(t);
    return t + (at >= h ? at - h : at + n - h);
}
static uint64_t gave_up(uint64_t t) { return until(t, 0) + turn_cells(); }  // the second index hole

// ---- results -----------------------------------------------------------------------------
static void result(int n, uint64_t t) {
    f.state = RESULT;
    f.nres = (uint8_t)n;
    f.res_at = 0;
    f.ready_t = t;
}
static void result7(uint64_t t) {
    f.res[0] = f.st0;
    f.res[1] = f.st1;
    f.res[2] = f.st2;
    memcpy(f.res + 3, f.id, 4);
    result(7, t);
    LOG("result", f.res, 7);
}
static void fail(uint8_t st1, uint8_t st2, uint64_t t) {
    f.st0 |= 0x40;
    f.st1 |= st1;
    f.st2 |= st2;
    result7(t);
}

// ---- finding sectors -------------------------------------------------------------------------
static bool read_id(const disk_track_t *t, uint32_t c, uint8_t id[4]) {     // true: its checksum is right
    uint16_t crc = disk_crc(0xCDB4, 0xFE);
    for (int i = 0; i < 4; i++) {
        id[i] = disk_byte(t, c + (uint32_t)i * BYTE);
        crc = disk_crc(crc, id[i]);
    }
    crc = disk_crc(crc, disk_byte(t, c + 4 * BYTE));
    return !disk_crc(crc, disk_byte(t, c + 5 * BYTE));
}
// The data mark that belongs to the ID ending at cell c: the controller looks
// for its sync from 28 bytes after the ID until 62. -1: none.
static int data_mark(const disk_track_t *t, uint32_t c) {
    int best = -1;
    uint32_t best_d = 0;
    for (int i = 0; i < t->nmarks; i++) {
        const uint32_t d = ((t->mark[i] >> 8) + 2 * t->ncells - 4 * BYTE - c) % t->ncells;
        if (d < 28 * BYTE || d > 62 * BYTE || (best >= 0 && d >= best_d)) continue;
        best = i;
        best_d = d;
    }
    return best;
}
// the marks in the order the head meets them from cell h: the k'th
static uint32_t nth(const disk_track_t *t, uint32_t h, int k) {
    int i = 0;
    while (i < t->nmarks && (t->mark[i] >> 8) < h) i++;
    return t->mark[(i + k) % t->nmarks];
}

// Find the sector f.r (cmd: C H R N) from time t on, and set up its bytes.
static void find(uint64_t t) {
    const uint8_t op = f.cmd[0] & 31;
    const bool writes = op == 0x05 || op == 0x09;
    disk_track_t *k = track();
again:
    f.id[0] = f.cmd[2];
    f.id[1] = f.cmd[3];
    f.id[2] = f.r;
    f.id[3] = f.cmd[5];
    if (!k || !k->nmarks) {
        fail(0x01, 0, gave_up(t));
        return;
    }
    const uint32_t h = head(t);
    uint32_t c = 0;
    uint8_t id[4], wrong = 0;
    bool got = false, any = false;
    int seen = 0;
    for (int i = 0; i < k->nmarks && !got; i++) {
        const uint32_t m = op == 0x02 ? k->mark[i] : nth(k, h, i);      // (Read Track: from the index)
        if ((m & 0xFF) != 0xFE) continue;
        const bool good = read_id(k, m >> 8, id);
        any |= good;
        c = m >> 8;
        if (op == 0x02) {
            got = seen++ == f.turn;
            continue;
        }
        if (id[2] != f.r || id[3] != f.cmd[5] || id[1] != f.cmd[3]) continue;
        if (id[0] != f.cmd[2]) {
            wrong |= id[0] == 0xFF ? 0x12 : 0x10;
            continue;
        }
        if (!good) {                                            // the ID itself reads wrong
            memcpy(f.id, id, 4);
            fail(0x20, 0, until(t, (c + 6 * BYTE) % k->ncells));
            return;
        }
        got = true;
    }
    if (!got) {
        fail(any || seen ? 0x04 : 0x01, wrong, gave_up(t));
        return;
    }
    memcpy(f.id, id, 4);
    c = (c + 6 * BYTE) % k->ncells;
    const uint64_t t_id = until(t, c);
    int m = data_mark(k, c);
    if (m >= 0 && (k->mark[m] & 0xFC) != 0xF8) m = -1;
    if (writes) {
        f.data = m >= 0 ? k->mark[m] >> 8 : (c + 38 * BYTE) % k->ncells;
    } else {
        if (m < 0) {
            fail(0x01, 0x01, t_id + 62 * BYTE);
            return;
        }
        f.data = k->mark[m] >> 8;
        f.mark = k->mark[m] & 0xFF;
        const bool deleted = f.mark < 0xFA;
        if (op != 0x02 && deleted != (op == 0x0C)) {
            f.st2 |= 0x40;
            if (f.cmd[0] & 0x20) {                              // skip it
                if (f.r == f.cmd[6]) {
                    fail(0x80, 0, t_id + 62 * BYTE);
                    return;
                }
                f.st2 &= (uint8_t)~0x40;
                f.r++;
                t = t_id + 62 * BYTE;
                goto again;
            }
        }
    }
    f.len = f.cmd[5] ? 128u << (f.cmd[5] > 7 ? 7 : f.cmd[5]) : f.cmd[8] < 128 && f.cmd[8] ? f.cmd[8] : 128;
    f.at = 0;
    f.crc = disk_crc(0xCDB4, f.mark);
    f.ready_t = until(t_id, f.data) + (writes ? 0 : BYTE);
    f.state = writes ? WRITE : READ;
    fdc_reads++;
    LOG("sector", f.id, 4);
}

static uint8_t data_byte(uint32_t i) {
    const disk_track_t *t = track();
    const uint32_t c = (f.data + i * BYTE) % t->ncells;
    for (int k = 0; k < t->weak_n; k++)
        if ((c + t->ncells - t->weak[k].from) % t->ncells < (t->weak[k].to + t->ncells - t->weak[k].from) % t->ncells) {
            f.rnd ^= f.rnd << 13;
            f.rnd ^= f.rnd >> 17;
            f.rnd ^= f.rnd << 5;
            return (uint8_t)f.rnd;
        }
    return disk_byte(t, c);
}

static void touched(void) {
    const int k = f.pcn[0] * 2 + (fdc_disk.two_heads ? f.cmd[1] >> 2 & 1 : fdc_disk.flip);
    fdc_disk.dirty[k >> 3] |= (uint8_t)(1 << (k & 7));
    fdc_disk.writes++;
}

// a sector was written: its marks are the ones outside it, and its own
static void remark(disk_track_t *t, uint32_t data, uint32_t cells, uint8_t mark) {
    int n = 0;
    for (int i = 0; i < t->nmarks; i++)
        if (((t->mark[i] >> 8) + t->ncells - data) % t->ncells > cells) t->mark[n++] = t->mark[i];
    if (n < DISK_MARKS) {
        const uint32_t m = data << 8 | mark;
        int i = n++;
        for (; i > 0 && t->mark[i - 1] > m; i--) t->mark[i] = t->mark[i - 1];
        t->mark[i] = m;
    }
    t->nmarks = (uint16_t)n;
}

// a sector's last byte is over at t: the next one, or the end
static void sector_done(uint64_t t) {
    const uint8_t op = f.cmd[0] & 31;
    disk_track_t *k = track();
    if (op == 0x05 || op == 0x09) {
        const uint8_t mark = op == 0x09 ? 0xF8 : 0xFB;
        int prev = disk_byte(k, (f.data + (f.at - 1) * BYTE) % k->ncells) & 1;
        prev = disk_put(k, f.data + f.at * BYTE, (uint8_t)(f.crc >> 8), prev);
        prev = disk_put(k, f.data + (f.at + 1) * BYTE, (uint8_t)f.crc, prev);
        disk_put(k, f.data + (f.at + 2) * BYTE, 0x4E, prev);
        remark(k, f.data, (f.at + 2) * BYTE, mark);
        touched();
    } else {
        uint16_t crc = f.crc;
        if (f.cmd[5] || f.len == 128) {
            crc = disk_crc(crc, data_byte(f.len));
            crc = disk_crc(crc, data_byte(f.len + 1));
        } else {
            crc = 0;
        }
        t += 2 * BYTE;
        if (crc) {                                              // it reads wrong
            if (op != 0x02) {
                fail(0x20, 0x20, t);
                return;
            }
            f.st1 |= 0x20;
            f.st2 |= 0x20;
        }
    }
    if (op == 0x02) {                                           // (a bad one doesn't stop it, the count does)
        if (++f.turn == f.cmd[6]) fail(0x80, 0, t);
        else find(t);
        return;
    }
    if (f.st2 & 0x40) {                                         // a deleted one met without a skip ends it
        if (f.r == f.cmd[6]) f.st1 |= 0x80, f.st0 |= 0x40;
        result7(t);
        return;
    }
    if (f.r == f.cmd[6]) {                                      // the last one: no terminal count on a +3
        fail(0x80, 0, t);
        return;
    }
    f.r++;
    find(t);
}

// the bytes nobody took in time: the command ends with an overrun
static bool overrun(uint64_t t) {
    if (t <= f.ready_t + BYTE + SLACK) return false;
    // (the chip finds it at the byte after, and says so once the sector has gone by)
    if (f.state == WRITE && f.at) {
        while (f.at < f.len) {
            const int prev = disk_byte(track(), f.data + (f.at - 1) * BYTE) & 1;
            disk_put(track(), f.data + f.at * BYTE, 0, prev);
            f.at++;
        }
        remark(track(), f.data, f.len * BYTE, 0xFB);
        touched();
    }
    fail(0x10, 0, f.ready_t + (uint64_t)(f.len - f.at) * BYTE);
    return true;
}

// ---- commands ----------------------------------------------------------------------------
static int length(uint8_t op) {
    switch (op & 31) {
    case 0x02: case 0x05: case 0x06: case 0x09: case 0x0C: case 0x11: case 0x19: case 0x1D: return 9;
    case 0x03: case 0x0F: return 3;
    case 0x04: case 0x07: case 0x0A: return 2;
    case 0x0D: return 6;
    default: return 1;
    }
}

static void seek(int us, int to, uint64_t t) {
    const int from = f.pcn[us];
    int steps = to > from ? to - from : from - to;
    const bool rdy = ready(us);
    if (!rdy) steps = 0;
    // some loaders ask again and again until it's there: the head goes on, it doesn't start over
    if ((f.seek_done & 1 << us) && t < f.seek_t[us] && !steps && rdy) return;
    f.seek_t[us] = t + 5 + (uint64_t)steps * (16u - f.srt) * 1000u;
    f.seek_done |= (uint8_t)(1 << us);
    f.seek_st0[us] = (uint8_t)((rdy ? 0x20 : 0x48) | (f.cmd[1] & 7));
    f.pcn[us] = (uint8_t)to;
}

static void run(void) {
    const uint64_t t = fdc_now();
    const uint8_t op = f.cmd[0] & 31;
    const int us = f.cmd[1] & 3;
    f.last_t = t;
    f.state = IDLE;
    f.st0 = f.cmd[1] & 7;
    f.st1 = f.st2 = 0;
    if (op != 0x08 && op != 0x04) LOG("command", f.cmd, f.want);
    switch (op) {
    case 0x03: f.srt = f.cmd[1] >> 4; break;
    case 0x04:                                                  // sense the drive
        f.res[0] = (uint8_t)((f.cmd[1] & 7) | (us == 0 && !f.pcn[0] ? 0x10 : 0) | (ready(us) ? 0x20 : 0) |
                             (us == 0 && fdc_disk.data && fdc_disk.wp ? 0x40 : 0));
        result(1, t);
        break;
    case 0x07: seek(us, 0, t); break;
    case 0x0F: seek(us, f.cmd[2], t); break;
    case 0x08: {                                                // the seeks that are over
        for (int i = 0; i < 4; i++)
            if ((f.seek_done & 1 << i) && t >= f.seek_t[i]) {
                f.seek_done &= (uint8_t)~(1 << i);
                f.res[0] = f.seek_st0[i];
                f.res[1] = f.pcn[i];
                result(2, t);
                return;
            }
        f.res[0] = 0x80;
        result(1, t);
        break;
    }
    case 0x02: case 0x05: case 0x06: case 0x09: case 0x0C: case 0x11: case 0x19: case 0x1D:
        f.r = f.cmd[4];
        f.turn = 0;
        memcpy(f.id, f.cmd + 2, 4);
        if (!ready(us)) {
            f.st0 |= 0x08;
            fail(0, 0, t + 50);
        } else if ((op == 0x05 || op == 0x09) && fdc_disk.wp) {
            fail(0x02, 0, t + 50);
        } else {
            find(t + 50);
        }
        break;
    case 0x0A: {                                                // the next ID to come by
        memset(f.id, 0, 4);
        if (!ready(us)) {
            f.st0 |= 0x08;
            fail(0, 0, t + 50);
            break;
        }
        const disk_track_t *k = track();
        for (int i = 0; k && i < k->nmarks; i++) {
            const uint32_t m = nth(k, head(t + 50), i);
            uint8_t id[4];
            if ((m & 0xFF) != 0xFE || !read_id(k, m >> 8, id)) continue;
            memcpy(f.id, id, 4);
            result7(until(t + 50, ((m >> 8) + 6 * BYTE) % k->ncells));
            return;
        }
        fail(0x01, 0, gave_up(t));
        break;
    }
    case 0x0D:                                                  // format a track: 4 bytes for each sector
        memset(f.id, 0, 4);
        f.id[3] = f.cmd[2];
        if (!ready(us)) {
            f.st0 |= 0x08;
            fail(0, 0, t + 50);
        } else if (fdc_disk.wp || !track()) {
            fail(0x02, 0, t + 50);
        } else {
            disk_track_t *k = track();
            if (!k->ncells) k->ncells = 100000;
            f.state = FORMAT;
            f.nfmt = f.fmt_n = 0;
            k->nmarks = k->weak_n = 0;
            if (fdc_disk.tracks < f.pcn[0] + 1) fdc_disk.tracks = (uint8_t)(f.pcn[0] + 1);
            f.ready_t = until(t, 0) + 100 * BYTE;
            for (uint32_t i = 0; i < k->ncells / BYTE + 1; i++) disk_put(k, i * BYTE, 0x4E, 0);
            f.fpos = 146;
        }
        break;
    default:
        f.res[0] = 0x80;
        result(1, t);
        break;
    }
}

// one sector of a track being formatted, at byte f.fpos
static int prev_bit;
static void fput(disk_track_t *k, uint8_t v) {
    prev_bit = disk_put(k, f.fpos++ * BYTE, v, prev_bit);
    f.crc = disk_crc(f.crc, v);
}
static void fmark(disk_track_t *k, uint8_t v) {
    for (int i = 0; i < 12; i++) fput(k, 0);
    for (int i = 0; i < 3; i++) disk_put_sync(k, f.fpos++ * BYTE, 0x4489);
    prev_bit = 1;
    f.crc = 0xCDB4;
    fput(k, v);
    if (k->nmarks < DISK_MARKS) k->mark[k->nmarks++] = f.fpos * BYTE << 8 | v;
}
static void fcrc(disk_track_t *k) {
    const uint16_t c = f.crc;
    fput(k, (uint8_t)(c >> 8));
    fput(k, (uint8_t)c);
}
static void format_one(void) {
    disk_track_t *k = track();
    const uint32_t len = 128u << (f.cmd[2] & 7);
    if (f.fpos + 62 + len + f.cmd[4] + 1 > k->ncells / BYTE) return;
    fmark(k, 0xFE);
    for (int i = 0; i < 4; i++) fput(k, f.fmt[i]);
    fcrc(k);
    for (int i = 0; i < 22; i++) fput(k, 0x4E);
    fmark(k, 0xFB);
    for (uint32_t i = 0; i < len; i++) fput(k, f.cmd[5]);
    fcrc(k);
    fput(k, 0x4E);
    f.fpos += f.cmd[4] - 1u;
}

uint8_t fdc_status(void) {
    const uint64_t t = fdc_now();
    uint8_t v = 0;
    for (int i = 0; i < 4; i++)
        if ((f.seek_done & 1 << i) && t < f.seek_t[i]) v |= (uint8_t)(1 << i);
    if (v) f.last_t = t;
    switch (f.state) {
    case IDLE: return v | 0x80;
    case COMMAND: return v | 0x90;
    case READ: f.last_t = t; if (!overrun(t)) return (uint8_t)(v | 0x70 | (t >= f.ready_t ? 0x80 : 0)); break;
    case WRITE: f.last_t = t; if (!overrun(t)) return (uint8_t)(v | 0x30 | (t >= f.ready_t ? 0x80 : 0)); break;
    case FORMAT: f.last_t = t; return (uint8_t)(v | 0x30 | (t >= f.ready_t ? 0x80 : 0));
    default: break;
    }
    // the result, when it's there (until then the chip is still at it)
    f.last_t = t;
    return t >= f.ready_t ? v | 0xD0 : v | (f.nres > 1 ? 0x30 : 0x10);
}

uint8_t fdc_data_r(void) {
    const uint64_t t = fdc_now();
    if (f.state == READ && !overrun(t)) {
        const uint8_t v = data_byte(f.at);
        if (t < f.ready_t) return v;                            // (too early: the byte is still to come)
        f.crc = disk_crc(f.crc, v);
        f.ready_t += BYTE;
        if (++f.at >= f.len) sector_done(f.ready_t);
        return v;
    }
    if (f.state == RESULT && t >= f.ready_t) {
        const uint8_t v = f.res[f.res_at++];
        if (f.res_at >= f.nres) f.state = IDLE;
        return v;
    }
    return 0xFF;
}

void fdc_data_w(uint8_t v) {
    const uint64_t t = fdc_now();
    switch (f.state) {
    case IDLE:
        f.cmd[0] = v;
        f.ncmd = 1;
        f.want = (uint8_t)length(v);
        f.state = COMMAND;
        if (f.want == 1) run();
        break;
    case COMMAND:
        f.cmd[f.ncmd++] = v;
        if (f.ncmd == f.want) run();
        break;
    case WRITE: {
        if (overrun(t) || t < f.ready_t) break;
        disk_track_t *k = track();
        int prev;
        if (!f.at) {                                            // the sync and the mark before the first byte
            const uint8_t mark = (f.cmd[0] & 31) == 0x09 ? 0xF8 : 0xFB;
            const uint32_t c = f.data + 2 * k->ncells - 16 * BYTE;
            prev = 0;
            for (uint32_t i = 0; i < 12; i++) prev = disk_put(k, c + i * BYTE, 0, prev);
            for (uint32_t i = 12; i < 15; i++) disk_put_sync(k, c + i * BYTE, 0x4489);
            prev = disk_put(k, c + 15 * BYTE, mark, 1);
            f.crc = disk_crc(0xCDB4, mark);
        } else {
            prev = disk_byte(k, f.data + (f.at - 1) * BYTE) & 1;
        }
        disk_put(k, f.data + f.at * BYTE, v, prev);
        f.crc = disk_crc(f.crc, v);
        f.ready_t += BYTE;
        if (++f.at >= f.len) sector_done(f.ready_t);
        break;
    }
    case FORMAT:
        if (t < f.ready_t) break;
        f.fmt[f.nfmt++] = v;
        f.ready_t += BYTE;
        if (f.nfmt < 4) break;
        f.nfmt = 0;
        format_one();
        f.ready_t += (uint64_t)(58 + (128u << (f.cmd[2] & 7)) + f.cmd[4]) * BYTE;
        if (++f.fmt_n >= f.cmd[3]) {
            memcpy(f.id, f.fmt, 4);
            touched();
            result7(f.ready_t);
        }
        break;
    default: break;
    }
}

// a state kept at another time: its times moved to now
void fdc_state_from(const uint8_t *s, int64_t then) {
    memcpy(&f, s, sizeof f);
    const uint64_t d = fdc_now() - (uint64_t)then;
    for (int i = 0; i < 4; i++) f.seek_t[i] += d;
    f.motor_t += d;
    f.ready_t += d;
    f.last_t += d;
}
