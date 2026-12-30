// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// store.c -- see store.h.
#include "store.h"

#include <stdio.h>
#include <string.h>
#ifdef _MSC_VER                            // (the simulator on Windows)
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <strings.h>
#endif

#include "pico/stdlib.h"

#include "cvframes.h"
#include "cvpsram.h"
#include "cvsd.h"
#include "fdc.h"
#include "snap.h"
#include "start.h"
#include "swzip.h"
#include "tape.h"
#include "zx.h"

// ---- the PSRAM -----------------------------------------------------------------------------
#define FILE_MAX   0x280000u
#define AT_DISK    CVPSRAM_CACHED                   // the disk in the drive, as cells
#define AT_FILE    (CVPSRAM_CACHED + 0x250000u)     // a file as it's read
#define AT_DATA    (AT_FILE + FILE_MAX)             // and out of its zip: a tape stays here
#define AT_STATE   (AT_DATA + FILE_MAX)
#define AT_ROMS    (AT_STATE + SNAP_STATE)         // a +3's first two ROMs: its menus and its BASIC
#define AT_WORK    (AT_ROMS + 0x8000)              // a ROM out of its zip
_Static_assert(DISK_BYTES <= 0x250000u && 0x250000u + 2 * FILE_MAX + SNAP_STATE + 0x18000 <= CVPSRAM_SIZE, "the PSRAM");

static fs_t fs;                         // (one, 14K: the card has one file open at a time)
static uint8_t sec[512];
static bool ready;
static const char *why = "";

const char *store_error(void) { return why; }

bool store_start(void) {
    why = "NO CARD";
    if (!cvsd_card_in()) return false;
    if (!cvsd_resume() && !cvsd_init()) {
        why = "THE CARD DIDN'T START";
        return false;
    }
    if (fs_mount(&fs, cvsd_read) != FS_OK) {
        why = "THE CARD ISN'T FAT OR EXFAT";
        return false;
    }
    fs_set_writer(&fs, cvsd_write);
    ready = true;
    why = "";
    return true;
}

// The card has one file open at a time, so opening any other closes the .sav:
// a track written after that would land in the other file.
static bool sav_open;
static int open_file(const fs_file_t *f) {
    sav_open = false;
    return fs_open(&fs, f);
}

// a whole file into AT_FILE: its size, or 0
static uint32_t read_file(const fs_file_t *f) {
    if (f->is_dir || !f->size || f->size > FILE_MAX) return 0;
    if (open_file(f) != FS_OK) return 0;
    const uint32_t n = (uint32_t)f->size;
    for (uint32_t k = 0; k * 512 < n; k++) {
        if (k % 32 == 0) cvf_task(time_us_32());
        const uint32_t lba = fs_lba(&fs, k);
        if (!lba || !cvsd_read(lba, AT_FILE + k * 512)) return 0;
    }
    return n;
}

// ---- the ROMs ------------------------------------------------------------------------------
// Every file of 16K, 32K or 64K (or a zip of MAME's) in these folders is
// looked at 16K at a time and known by its checksum, whatever its name.
static const char *const DIRS[] = {"/BIOS", "/BIOS/ZX Spectrum", "/BIOS/Sinclair", "/BIOS/Sinclair/ZX Spectrum", "/BIOS/ZXSpectrum",
                                   "/BIOS/Spectrum", HOME};

// the sets of 16K parts that go together, the likeliest of each machine first
static const struct { uint8_t model, parts; uint32_t crc[4]; } SETS[] = {
    {ZX_48, 1, {0xDDEE531F}},
    {ZX_48, 1, {0xF051746E}},                                           // Spanish
    {ZX_48, 1, {0xA8A41DA5}},                                           // Nordic
    {ZX_128, 2, {0xE76799D2, 0xB96A36BE}},
    {ZX_128, 2, {0x453D86B2, 0x6010E796}},                              // Spanish
    {ZX_PLUS2, 2, {0x5D2E8C66, 0x98B1320B}},
    {ZX_PLUS2, 2, {0xC684C535, 0xF5E509C5}},                            // French
    {ZX_PLUS2, 2, {0xE807D06E, 0x41981D4B}},                            // Spanish
    {ZX_PLUS3, 4, {0x17373DA2, 0xF1D1D99E, 0x3DBF351D, 0x04448EAA}},    // 4.0
    {ZX_PLUS3, 4, {0x30C9F490, 0xA7916B3F, 0xC9A0B748, 0xB88FD6E3}},    // 4.1
    {ZX_PLUS3, 4, {0x5B283177, 0xD1E6C2D1, 0xF1D5C1D3, 0x67C11FB9}},    // Spanish 4.0
    {ZX_PLUS3, 4, {0x1F86147A, 0xA8AC4966, 0xF6BB0296, 0xF6D25389}},    // Spanish 4.1
};
#define NSETS (int)(sizeof SETS / sizeof *SETS)
static const uint8_t PARTS[ZX_MODELS] = {1, 2, 2, 4};
typedef struct {
    uint32_t clus, size;                // the file: 0, none
    uint8_t part, entry;                // the 16K in it, and in a zip which entry + 1
    bool contig;
} place_t;
static place_t part_at[NSETS][4];       // by checksum
static place_t named[ZX_MODELS][4];     // by name only
static char bad[48];

const char *store_bad_rom(void) { return bad; }

// a name without what doesn't matter, to one of ours: the model << 4 | (the part + 1, or 0 for the whole), -1 none
static int rom_name(const char *s) {
    char t[24];
    int n = 0;
    for (; *s && *s != '.' && n < 22; s++) {
        const char c = *s | 0x20;
        if (*s == '+') n += snprintf(t + n, sizeof t - (size_t)n, "plus");
        else if ((c >= 'a' && c <= 'z') || (*s >= '0' && *s <= '9')) t[n++] = *s >= '0' && *s <= '9' ? *s : c;
        if (n > 22) n = 22;
    }
    t[n] = 0;
    const char *p = t;
    static const char *const PRE[] = {"sinclair", "zx", "spectrum", "spec"};
    for (unsigned i = 0; i < sizeof PRE / sizeof *PRE; i++)
        if (!strncmp(p, PRE[i], strlen(PRE[i]))) p += strlen(PRE[i]);
    static const struct { const char *n; uint8_t model; } N[] = {{"128k", ZX_128}, {"128", ZX_128}, {"48k", ZX_48}, {"48", ZX_48}, {"plus2", ZX_PLUS2}, {"plus3", ZX_PLUS3}};
    if (p != t && !*p) return ZX_48 << 4;
    for (unsigned i = 0; i < sizeof N / sizeof *N; i++) {
        const size_t k = strlen(N[i].n);
        if (strncmp(p, N[i].n, k)) continue;
        if (!p[k]) return N[i].model << 4;
        if (p[k] >= '0' && p[k] < '0' + PARTS[N[i].model] && !p[k + 1]) return N[i].model << 4 | (p[k] - '0' + 1);
    }
    return -1;
}

static void rom_part(const uint8_t *d, const place_t *w) {
    const uint32_t c = cvl_crc(d, 0x4000);
    for (int s = 0; s < NSETS; s++)
        for (int p = 0; p < SETS[s].parts; p++)
            if (SETS[s].crc[p] == c && !part_at[s][p].size) part_at[s][p] = *w;
}

static bool has_set(int s) {
    for (int p = 0; p < SETS[s].parts; p++)
        if (!part_at[s][p].size) return false;
    return true;
}
static bool has_named(int m) {
    for (int p = 0; p < PARTS[m]; p++)
        if (!named[m][p].size) return false;
    return true;
}

static void rom_file(const fs_file_t *f, const char *name) {
    const char *dot = strrchr(name, '.');
    const bool zip = dot && !strcasecmp(dot, ".zip");
    const int is = rom_name(name);
    const bool whole = f->size == 0x4000 || f->size == 0x8000 || f->size == 0x10000;
    place_t w = {f->first_clus, (uint32_t)f->size, 0, 0, f->contig};
    if (zip) {
        if (f->size > 0x40000 || (strncasecmp(name, "spec", 4) && is < 0)) return;
        const uint32_t n = read_file(f);
        swzip_entry_t e;
        for (int i = 0; n && i < 200 && swzip_entry(AT_FILE, n, i, &e); i++) {
            if (!e.data || (e.usize != 0x4000 && e.usize != 0x8000 && e.usize != 0x10000)) continue;
            cvf_task(time_us_32());
            if (!swzip_read(&e, AT_WORK)) continue;
            w.entry = (uint8_t)(i + 1);
            for (w.part = 0; w.part * 0x4000u < e.usize; w.part++) rom_part(AT_WORK + w.part * 0x4000u, &w);
        }
        return;
    }
    if (is >= 0) {
        const int m = is >> 4, p = is & 15;
        const uint32_t want = p ? 0x4000 : PARTS[m] * 0x4000u;
        if (f->size == want) {
            for (int k = 0; k < (p ? 1 : PARTS[m]); k++) {
                w.part = (uint8_t)k;
                named[m][p ? p - 1 : k] = w;
            }
        } else if (dot && (!strcasecmp(dot, ".rom") || !strcasecmp(dot, ".bin"))) {
            char s[17];
            snprintf(s, sizeof s, "%.16s", name);
            snprintf(bad, sizeof bad, "%s IS %uK, NOT %uK", s, (unsigned)((f->size + 1023) >> 10), (unsigned)(want >> 10));
        }
    }
    if (!whole || !read_file(f)) return;
    for (w.part = 0; w.part * 0x4000u < f->size; w.part++) rom_part(AT_FILE + w.part * 0x4000u, &w);
}

void store_scan_roms(void) {
    static fs_dir_t dir;
    if (!ready) return;
    for (unsigned d = 0; d < sizeof DIRS / sizeof *DIRS; d++) {
        if (has_set(0) && has_set(3) && has_set(8)) return;     // (the usual ones: enough)
        if (fs_dir_open_path(&fs, &dir, DIRS[d]) != FS_OK) continue;
        fs_file_t f;
        for (int k = 0; k < 4000 && fs_dir_next(&fs, &dir, &f) == 1; k++) {
            if (k % 8 == 0) cvf_task(time_us_32());
            if (!f.is_dir && f.size >= 0x100 && dir.lname[0] != '.') rom_file(&f, dir.lname);
        }
    }
}

// where a machine's part is: a set we know, or files with the right names
static const place_t *rom_place(int m, int p) {
    for (int s = 0; s < NSETS; s++)
        if (SETS[s].model == m && has_set(s)) return &part_at[s][p];
    return has_named(m) ? &named[m][p] : NULL;
}
static const place_t *rom_of(int m, int p) {
    const place_t *w = rom_place(m, p);
    if (w || m != ZX_48) return w;                              // the others' last 16K is the 48K's BASIC, all but
    for (int k = ZX_128; k < ZX_MODELS; k++)
        if ((w = rom_place(k, PARTS[k] - 1))) return w;
    return NULL;
}
bool store_has_rom(int m) { return rom_of(m, 0) != NULL; }

const uint8_t *const *store_rom(int m, uint8_t *fast) {
    static const uint8_t *at[4];
    for (int p = 0; p < PARTS[m]; p++) {
        const place_t *w = rom_of(m, p);
        if (!w) return NULL;
        fs_file_t f = {0};
        f.first_clus = w->clus;
        f.size = w->size;
        f.contig = w->contig;
        const uint32_t n = read_file(&f);
        const uint8_t *from = AT_FILE;
        if (!n) return NULL;
        if (w->entry) {
            swzip_entry_t e;
            if (!swzip_entry(AT_FILE, n, w->entry - 1, &e) || !swzip_read(&e, AT_WORK)) return NULL;
            from = AT_WORK;
        }
        const int k = PARTS[m] - 1 - p;
        uint8_t *const to = k < 2 ? fast + k * 0x4000 : AT_ROMS + (k - 2) * 0x4000;
        memcpy(to, from + w->part * 0x4000u, 0x4000);
        at[p] = to;
    }
    return at;
}

// ---- what a game writes: NAME.sav -------------------------------------------------------------
// The first sector: who it is, and the image's size and check. The second:
// for each track (track * 2 + side) its place in the file + 1, 0 for one
// that didn't change. Then the places, a track in each as disk.h keeps it:
// 72 at most, for a file that a card in clusters of 4K can have (fsro.c).
#define SAV_MAGIC "ZXDSK_1"
#define TRACK_SECS (DISK_BLOCK / 512)
#define SLOTS_MAX  72
typedef struct {
    char magic[8];
    uint32_t size, sum;
} sav_head_t;
static struct {
    uint32_t size, sum;                 // of the image as it came
    uint8_t slot[2 * DISK_TRACKS];      // each track's place in the file + 1
    int slots, used;                    // places: all, and those taken
    uint32_t writes_seen, rest_us;      // when it last changed
    bool changed, failed;
    int block;                          // being written, and which sector of it is next
    uint32_t sect;
} dr;

static uint32_t check(const uint8_t *p, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i += 61) h = (h ^ p[i]) * 16777619u;
    return h;
}

char store_folder[256], store_name[256];
store_file_t store_set[STORE_SET + 1];
int store_nset, store_in = -1;
int store_kind = FILE_NONE;
const uint8_t *store_data;
uint32_t store_size;

// the name of a file of ours for one of the set's
static int our_name(const store_file_t *d, const char *ext, uint16_t *name) {
    int n = d->clus ? fs_name16(&fs, store_folder[0] ? store_folder : "/", d->clus, name, FS_LNAME - 20) : -1;
    if (n <= 0)
        for (n = 0; d->name[n]; n++) name[n] = (uint8_t)d->name[n];
    int stem = n;
    for (int i = n - 1; i > 0 && i > n - 6; i--)
        if (name[i] == '.') {
            stem = i;
            break;
        }
    for (int i = 0; ext[i]; i++) name[stem++] = (uint8_t)ext[i];
    return stem;
}

// a file of ours beside the game's, of so many bytes: opened (made, if make)
static bool our_file(const store_file_t *d, const char *ext, uint32_t size, bool make, bool *made) {
    static uint16_t name[FS_LNAME];
    const int n = our_name(d, ext, name);
    fs_file_t f;
    *made = false;
    sav_open = false;
    if (fs_create(&fs, store_folder[0] ? store_folder : "/", name, n, make ? size : 0, &f, made) != FS_OK) return false;
    return f.size == size && open_file(&f) == FS_OK;
}

static uint32_t block_sec(int k) { return 2 + (dr.slot[k] - 1u) * TRACK_SECS; }     // where a track is in the file
static uint32_t sav_size(void) { return 512 * (2 + (uint32_t)dr.slots * TRACK_SECS); }

static bool sav_find(bool make) {
    if (sav_open) return true;
    if (store_in < 0) return false;
    bool made;
    const store_file_t *s = &store_set[store_in];
    if (!our_file(s->blank ? &store_set[0] : s, s->blank ? " save disk.sav" : ".sav", sav_size(), make, &made)) return false;
    if (made) {                         // its first sectors before anything counts on them
        memset(sec, 0, sizeof sec);
        if (fs_write_sec(&fs, 0, sec) != FS_OK || fs_write_sec(&fs, 1, sec) != FS_OK) return false;
    }
    sav_open = true;
    return true;
}

static void sav_load(void) {
    const uint32_t size = dr.size, sum = dr.sum;
    memset(&dr, 0, sizeof dr);
    dr.size = size;
    dr.sum = sum;
    dr.block = -1;
    dr.slots = (fdc_disk.tracks > 43 ? DISK_TRACKS : 43) * fdc_disk.sides;
    if (dr.slots > SLOTS_MAX) dr.slots = SLOTS_MAX;
    sav_open = false;
    if (!sav_find(false)) return;
    sav_head_t h;
    if (!cvsd_read(fs_lba(&fs, 0), sec)) return;
    memcpy(&h, sec, sizeof h);
    if (memcmp(h.magic, SAV_MAGIC, 8) || h.size != dr.size || h.sum != dr.sum) return;
    if (!cvsd_read(fs_lba(&fs, 1), sec)) return;
    memcpy(dr.slot, sec, sizeof dr.slot);
    for (int k = 0; k < 2 * DISK_TRACKS; k++) {
        if (dr.slot[k] > dr.slots) dr.slot[k] = 0;
        if (!dr.slot[k]) continue;
        if (dr.slot[k] > dr.used) dr.used = dr.slot[k];
        cvf_task(time_us_32());
        for (uint32_t i = 0; i < TRACK_SECS; i++) cvsd_read(fs_lba(&fs, block_sec(k) + i), AT_DISK + (uint32_t)k * DISK_BLOCK + i * 512);
        disk_track_t *t = disk_track(&fdc_disk, k >> 1, k & 1);
        if (t->ncells > DISK_CELLS || t->nmarks > DISK_MARKS || t->weak_n > 2) t->ncells = 0;   // (a file that isn't what we wrote)
        else disk_marks(t);
        if (t->ncells && (k >> 1) >= fdc_disk.tracks) fdc_disk.tracks = (uint8_t)((k >> 1) + 1);
    }
}

static void notice(uint32_t now) {      // the disk was written
    if (fdc_disk.writes == dr.writes_seen) return;
    dr.writes_seen = fdc_disk.writes;
    dr.changed = true;
    dr.rest_us = now;
}
bool store_unsaved(void) { return dr.changed; }

// one sector of what changed, then the map: false when there's nothing left
static bool sav_write(void) {
    if (!dr.changed || dr.failed) return false;
    if (!sav_find(true)) {
        dr.failed = true;
        why = "THE DISK'S CHANGES DIDN'T SAVE";
        return false;
    }
    if (dr.block < 0) {
        for (int k = 0; k < 2 * DISK_TRACKS; k++) {
            if (!(fdc_disk.dirty[k >> 3] >> (k & 7) & 1)) continue;
            fdc_disk.dirty[k >> 3] &= (uint8_t)~(1 << (k & 7));     // (written again meanwhile, it's set again)
            if (!dr.slot[k]) {
                if (dr.used == dr.slots) {
                    why = "THE DISK CHANGED TOO MUCH TO SAVE";
                    continue;
                }
                dr.slot[k] = (uint8_t)++dr.used;
            }
            dr.block = k;
            dr.sect = 0;
            break;
        }
    }
    if (dr.block >= 0) {
        const int k = dr.block;
        memcpy(sec, AT_DISK + (uint32_t)k * DISK_BLOCK + dr.sect * 512, 512);
        if (fs_write_sec(&fs, block_sec(k) + dr.sect, sec) != FS_OK) dr.failed = true;
        if (++dr.sect == TRACK_SECS) dr.block = -1;
        return true;
    }
    memset(sec, 0, sizeof sec);
    memcpy(sec, dr.slot, sizeof dr.slot);
    bool ok = fs_write_sec(&fs, 1, sec) == FS_OK;
    sav_head_t h = {.size = dr.size, .sum = dr.sum};
    memcpy(h.magic, SAV_MAGIC, 8);
    memset(sec, 0, sizeof sec);
    memcpy(sec, &h, sizeof h);
    ok = ok && fs_write_sec(&fs, 0, sec) == FS_OK;
    dr.changed = false;
    if (!ok) dr.failed = true;
    return false;
}

void store_step(uint32_t now) {
    if (!ready || !fdc_disk.data) return;
    notice(now);
    if (dr.changed && now - dr.rest_us > 1500000u && !dr.failed) sav_write();
}

static void disk_flush(void) {
    if (!ready || !fdc_disk.data) return;
    notice(0);
    while (sav_write()) {}
}
void store_flush(void) {
    disk_flush();
    store_opts_save();
}

// ---- the game's files ------------------------------------------------------------------------
static void poll(void) { cvf_task(time_us_32()); }

// AT_FILE's n bytes into AT_DATA, taken out of a zip if they are one
static uint32_t unpack(uint32_t n) {
    if (n > 4 && AT_FILE[0] == 'P' && AT_FILE[1] == 'K') {
        swzip_entry_t e;
        for (int i = 0; i < 500 && swzip_entry(AT_FILE, n, i, &e); i++) {
            if (!e.data || e.usize < 21 || e.usize > FILE_MAX) continue;
            poll();
            if (swzip_read(&e, AT_DATA) && file_kind(AT_DATA, e.usize) != FILE_NONE) return e.usize;
        }
        why = "NOTHING FOR A SPECTRUM IN THE ZIP";
        return 0;
    }
    memcpy(AT_DATA, AT_FILE, n);
    return n;
}

static bool load(const store_file_t *s, int set) {
    disk_flush();
    fdc_disk.data = NULL;
    store_in = -1;
    if (s->blank) {
        disk_blank(&fdc_disk, AT_DISK);
        dr.size = dr.sum = 0;
        store_in = set;
        sav_load();
        return true;
    }
    fs_file_t f = {0};
    f.first_clus = s->clus;
    f.size = s->size;
    f.contig = s->contig;
    uint32_t n = read_file(&f);
    if (!n) {
        why = f.size > FILE_MAX ? "THE FILE IS TOO BIG" : "THE FILE DIDN'T READ";
        return false;
    }
    if (store_kind == FILE_TAPE) tape_close();
    if (!(n = unpack(n))) return false;
    const int kind = file_kind(AT_DATA, n);
    if (kind == FILE_NONE) {
        why = "NOT A SPECTRUM DISK, TAPE OR SNAPSHOT";
        return false;
    }
    why = "";
    store_kind = kind;
    store_data = AT_DATA;
    store_size = n;
    if (kind == FILE_DISK) {
        if (!disk_open(&fdc_disk, AT_DISK, AT_DATA, n, poll)) {
            why = "THE DISK IMAGE IS DAMAGED";
            return false;
        }
        fdc_disk.wp = false;            // (what's written goes to the .sav)
        dr.size = n;
        dr.sum = check(AT_DATA, n);
        store_in = set;
        sav_load();
    } else {
        store_in = set;
        if (kind == FILE_TAPE) tape_open(AT_DATA, n);
    }
    return true;
}

static void add_blank(void) {           // the last of the set: a disk to save on
    store_file_t *s = &store_set[store_nset++];
    memset(s, 0, sizeof *s);
    strcpy(s->name, "SAVE DISK");
    s->blank = true;
}

bool store_open(void) {
    const cvl_t *b = cvf_launch();
    if (!b || !b->path[0]) {            // none: BASIC, with a disk to save on
        snprintf(store_folder, sizeof store_folder, "%s", HOME);
        store_file_t *s = &store_set[0];
        memset(s, 0, sizeof *s);
        strcpy(s->name, "SAVE DISK");
        s->blank = true;
        store_nset = 1;
        return true;
    }
    const char *slash = strrchr(b->path, '/');
    snprintf(store_folder, sizeof store_folder, "%.*s", slash ? (int)(slash - b->path) : 0, b->path);
    snprintf(store_name, sizeof store_name, "%s", slash ? slash + 1 : b->path);
    fs_file_t f;
    cvsd_launched_file(b, &f);
    store_file_t *s = &store_set[0];
    snprintf(s->name, sizeof s->name, "%.63s", store_name);
    s->clus = f.first_clus;
    s->size = (uint32_t)f.size;
    s->contig = f.contig;
    store_nset = 1;
    return load(s, 0);
}

bool store_insert(int i) {
    if (i < 0 || i >= store_nset) return false;
    return load(&store_set[i], i);
}

// the length of a name up to its "(Disk" or "(Side" (0: it has none)
static int stem_len(const char *s) {
    for (int i = 0; s[i]; i++)
        if (s[i] == '(' && (!strncasecmp(s + i, "(Dis", 4) || !strncasecmp(s + i, "(Side", 5) || !strncasecmp(s + i, "(Tape", 5) || !strncasecmp(s + i, "(Part", 5))) return i;
    return 0;
}

bool store_scan(void) {
    static fs_dir_t dir;
    static int state;                   // 0 not begun, 1 going, 2 done
    static int stem;
    if (state == 2) return true;
    if (!ready || !store_nset || store_set[0].blank || store_kind == FILE_SNAP) {
        state = 2;
        return true;
    }
    if (!state) {
        stem = stem_len(store_name);
        state = stem && fs_dir_open_path(&fs, &dir, store_folder[0] ? store_folder : "/") == FS_OK ? 1 : 2;
        if (state == 2) add_blank();
        return state == 2;
    }
    for (int k = 0; k < 4; k++) {
        fs_file_t f;
        if (fs_dir_next(&fs, &dir, &f) != 1) {
            state = 2;
            // in the order of their names
            for (int i = 2; i < store_nset; i++)
                for (int j = i; j > 1 && strcasecmp(store_set[j].name, store_set[j - 1].name) < 0; j--) {
                    const store_file_t t = store_set[j];
                    store_set[j] = store_set[j - 1];
                    store_set[j - 1] = t;
                }
            add_blank();
            return true;
        }
        if (f.is_dir || f.first_clus == store_set[0].clus || store_nset == STORE_SET) continue;
        if (strncasecmp(dir.lname, store_name, (size_t)stem) || !stem_len(dir.lname) || stem_len(dir.lname) != stem) continue;
        const char *dot = strrchr(dir.lname, '.');
        if (!dot || (strcasecmp(dot, ".zip") && strcasecmp(dot, strrchr(store_name, '.') ? strrchr(store_name, '.') : ""))) continue;
        store_file_t *s = &store_set[store_nset++];
        // (the end of a long name says which disk it is)
        const size_t n = strlen(dir.lname);
        snprintf(s->name, sizeof s->name, "%.63s", n > 63 ? dir.lname + n - 63 : dir.lname);
        s->clus = f.first_clus;
        s->size = (uint32_t)f.size;
        s->contig = f.contig;
    }
    return false;
}

// ---- saved states ----------------------------------------------------------------------------
static bool state_file(bool make) {
    bool made;
    return ready && store_nset && our_file(&store_set[0], ".state", SNAP_STATE, make, &made);
}
bool store_state_save(void) {
    const uint32_t n = snap_save(AT_STATE);
    disk_flush();                       // (the disk as it is now goes with it)
    if (!state_file(true)) {
        why = "THE STATE DIDN'T SAVE";
        return false;
    }
    for (uint32_t k = 0; k * 512 < n; k++) {
        const uint32_t s = (k + 1) * 512 < n ? k + 1 : 0;       // its first sector last: a state is whole or isn't one
        if (k == 0) {
            memset(sec, 0, sizeof sec);
            if (fs_write_sec(&fs, 0, sec) != FS_OK) return false;
        }
        if (k % 8 == 0) poll();
        memcpy(sec, AT_STATE + s * 512, 512);
        if (fs_write_sec(&fs, s, sec) != FS_OK) {
            why = "THE STATE DIDN'T SAVE";
            return false;
        }
    }
    why = "";
    return true;
}
const uint8_t *store_state_load(void) {
    why = "NO SAVED STATE YET";
    if (!state_file(false)) return NULL;
    for (uint32_t k = 0; k * 512 < SNAP_STATE; k++) {
        if (k % 32 == 0) poll();
        if (!cvsd_read(fs_lba(&fs, k), AT_STATE + k * 512)) return NULL;
    }
    if (snap_state_model(AT_STATE) < 0) return NULL;
    why = "";
    return AT_STATE;
}

// ---- settings --------------------------------------------------------------------------------
// One file for all games: 64 sectors of 16 entries, a game's sector by its
// name's hash. A full sector loses its oldest entry (they're kept newest first).
#define OPTS_SECTORS 64
_Static_assert(sizeof(store_opts_t) == 32, "a sector holds 16");
store_opts_t opts;
static store_opts_t opts_was;

static uint32_t name_hash(void) {
    uint32_t h = 2166136261u;
    const int n = stem_len(store_name);
    for (int i = 0; store_name[i] && (!n || i < n); i++) h = (h ^ (uint8_t)(store_name[i] | 0x20)) * 16777619u;
    return h ? h : 1;
}

static bool opts_open(bool make) {
    static const char NAME[] = "ZX settings.cfg";
    uint16_t name[24];
    int n = 0;
    for (; NAME[n]; n++) name[n] = (uint8_t)NAME[n];
    fs_file_t f;
    bool made = false;
    sav_open = false;
    if (!ready) return false;
    int r = fs_create(&fs, HOME, name, n, make ? OPTS_SECTORS * 512 : 0, &f, &made);
    if (r != FS_OK && make) {           // no home folder yet
        static const char DIR[] = "ZX Spectrum";
        uint16_t d[16];
        int m = 0;
        for (; DIR[m]; m++) d[m] = (uint8_t)DIR[m];
        fs_file_t df;
        bool dm;
        if (fs_mkdir(&fs, "/", d, m, &df, &dm) != FS_OK) return false;
        r = fs_create(&fs, HOME, name, n, OPTS_SECTORS * 512, &f, &made);
    }
    if (r != FS_OK || f.size != OPTS_SECTORS * 512 || open_file(&f) != FS_OK) return false;
    if (made) {
        memset(sec, 0, sizeof sec);
        for (uint32_t k = 0; k < OPTS_SECTORS; k++)
            if (fs_write_sec(&fs, k, sec) != FS_OK) return false;
    }
    return true;
}

void store_opts_load(void) {
    memset(&opts, 0, sizeof opts);
    opts.hash = name_hash();
    opts_was = opts;
    if (!opts_open(false) || !cvsd_read(fs_lba(&fs, opts.hash % OPTS_SECTORS), sec)) return;
    for (int i = 0; i < 16; i++) {
        store_opts_t o;
        memcpy(&o, sec + 32 * i, sizeof o);
        if (o.hash != opts.hash) continue;
        opts = opts_was = o;
        return;
    }
}

void store_opts_save(void) {
    if (!memcmp(&opts, &opts_was, sizeof opts) || !opts.hash) return;
    opts_was = opts;
    const uint32_t k = opts.hash % OPTS_SECTORS;
    if (!opts_open(true) || !cvsd_read(fs_lba(&fs, k), sec)) return;
    int at = 15;                        // where it was, or the oldest: the ones before it move down
    for (int i = 0; i < 16; i++) {
        uint32_t h;
        memcpy(&h, sec + 32 * i, 4);
        if (h == opts.hash || !h) {
            at = i;
            break;
        }
    }
    memmove(sec + 32, sec, (size_t)(32 * at));
    memcpy(sec, &opts, sizeof opts);
    fs_write_sec(&fs, k, sec);
}
