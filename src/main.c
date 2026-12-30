// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// ZX Spectrum: plays games for the 48K, 128K, +2 and +3 from disks, tapes
// and snapshots.
//
// Core 1 is the cartridge (the SDK's frame kernel). Core 0 is this file:
// for every list the console takes it runs the Spectrum for as long as a
// list lasts, makes the next list from the picture and the sound that came
// out, and between lists sees to the card and the USB port.
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"

#include "arcade/arcdac.h"
#include "arcade/arclist.h"
#include "catalog.h"
#include "cvdiag.h"
#include "cvframes.h"
#include "cvinput.h"
#include "cvplayers.h"
#include "cvpsram.h"
#include "cvusb.h"
#include "fdc.h"
#include "gbkernel.h"
#include "handoff.h"
#include "pages.h"
#include "snap.h"
#include "start.h"
#include "store.h"
#include "tape.h"
#include "typist.h"
#include "zx.h"
#include "zxsnd.h"
#include "zxvid.h"

// ---- the big things ------------------------------------------------------------------------
static uint8_t ram[0x20000], fast_rom[0x8000];    // the Spectrum's, and two of its ROMs
static const uint8_t *const *roms;
static catalog_t cat;                   // the disk's programs
static arc_dac_t dac;
static uint8_t list[CVF_LIST_MAX];

// ---- where we are ----------------------------------------------------------------------------
enum { AT_ERROR, AT_RUN, AT_MENU, AT_KEYS };
static uint8_t at = AT_ERROR;
static bool keyboard, kb_top = true;    // the keyboard is on the screen, at its top
static int model = ZX_PLUS3;
static int asking = -1;                 // AT_KEYS: which of the stick's own keys (5: the right fire's)
static int row;                         // the page's line
static uint32_t page_shown;             // the page version the console has

static const char *const MODEL[ZX_MODELS] = {"48K", "128K", "+2", "+3"};

static void note(const char *s) { cvf_note(s); }

// ---- the controls ------------------------------------------------------------------------------
enum { STICK_KEMPSTON, STICK_SINCLAIR1, STICK_SINCLAIR2, STICK_CURSOR, STICK_QAOPS, STICK_QAOPM, STICK_OWN, STICK_N };
static const char *const STICK_NAME[STICK_N] = {"KEMPSTON", "SINCLAIR 1 (6-0)", "SINCLAIR 2 (1-5)", "CURSOR (5-8 0)", "Q A O P SPACE", "Q A O P M", "OWN KEYS"};
#define KEMP 0x80                       // a Kempston line, not a key
static const uint8_t STICK_KEYS[STICK_OWN][6] = {   // up right down left, the left fire, the right
    {KEMP | JOY_UP, KEMP | JOY_RIGHT, KEMP | JOY_DOWN, KEMP | JOY_LEFT, KEMP | JOY_FIRE, K_SPACE},
    {K_9, K_7, K_8, K_6, K_0, K_SPACE},
    {K_4, K_2, K_3, K_1, K_5, K_SPACE},
    {K_7, K_8, K_6, K_5, K_0, K_SPACE},
    {K_Q, K_P, K_A, K_O, K_SPACE, K_M},
    {K_Q, K_P, K_A, K_O, K_M, K_SPACE},
};
static const uint8_t DIGIT[10] = {K_0, K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9};

static cvin_t in;
static cvplayers_t players;
static uint8_t pressed;                 // what went down this frame
static int keyed;
static uint8_t second;                  // player 2's CVIN_*
static uint32_t pad_was, pad_new;
static bool caps_on, sym_on;            // the screen keyboard's
static uint32_t repeat;
static uint8_t held_keys[8];            // (the Spectrum's, for the keyboard's picture)

// the USB keyboard: each key held, as the Spectrum's key and the shift it needs
static struct { uint8_t usage, key; int8_t shift; } usb[8];
static bool usb_shift, usb_ctrl;

static int usb_key(const cvkey_t *k, int8_t *shift) {
    static const struct { uint8_t usage, key, shift; } T[] = {
        {0x28, K_ENTER, 0xFF}, {0x58, K_ENTER, 0xFF}, {0x2C, K_SPACE, 0xFF}, {0x29, K_SPACE, K_CAPS}, {0x2A, K_0, K_CAPS},     // Esc: BREAK
        {0x2B, K_SYM, K_CAPS}, {0x39, K_2, K_CAPS}, {0x4F, K_8, K_CAPS}, {0x50, K_5, K_CAPS}, {0x51, K_6, K_CAPS}, {0x52, K_7, K_CAPS},
        {0x49, K_1, K_CAPS}, {0x4A, K_9, K_CAPS}, {0xE0, K_SYM, 0xFF}};
    *shift = -1;
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++)
        if (T[i].usage == k->usage) {
            if (T[i].shift != 0xFF) *shift = (int8_t)T[i].shift;
            return T[i].key;
        }
    int sh;
    if (k->usage >= 0x04 && k->usage <= 0x1D) return zx_char_key('a' + k->usage - 0x04, &sh);
    if (k->usage >= 0x1E && k->usage <= 0x27 && !(k->mods & CVKEY_SHIFT)) return zx_char_key(k->usage == 0x27 ? '0' : '1' + k->usage - 0x1E, &sh);
    if (k->ascii > 32 && k->ascii < 127) {
        const int key = zx_char_key(k->ascii, &sh);
        *shift = (int8_t)sh;
        return key;
    }
    return -1;
}

static bool menu_asked;
static void usb_in(const cvkey_t *k) {
    usb_shift = k->mods & CVKEY_SHIFT;
    usb_ctrl = k->mods & CVKEY_CTRL;
    if (k->usage == 0x45) {             // F12: the menu
        if (k->down) menu_asked = true;
        return;
    }
    for (int i = 0; i < 8; i++)
        if (usb[i].usage == k->usage) usb[i].usage = 0;
    if (!k->down) return;
    int8_t sh;
    const int key = usb_key(k, &sh);
    if (key < 0) return;
    for (int i = 0; i < 8; i++)
        if (!usb[i].usage) {
            usb[i].usage = k->usage;
            usb[i].key = (uint8_t)key;
            usb[i].shift = sh;
            return;
        }
}

static void controls(void) {
    uint8_t joy, fire, key;
    cvf_input(&joy, &fire, &key);
    cvin_frame(&in, joy, fire, key);
    in.pad = players.swap;
    cvin_update(&in);
    pressed = cvin_pressed(&in);
    keyed = cvin_key(&in);
    cvf_input2(&joy, &fire, &key);
    second = (uint8_t)((~joy & 15) | (fire & 1 ? 0 : CVIN_FIRE_L) | (fire & 2 ? 0 : CVIN_FIRE_R));
    uint32_t down = 0;
    for (int n = 0; n < 2; n++) {
        gamepad_t g;
        if (!cvusb_pad(n, &g)) continue;
        if (cvplayers_pad(&players, n, &g) == 1) {
            const uint32_t d = cvusb_pad_dirs(&g);
            second |= (uint8_t)((d & GP_UP ? CVIN_UP : 0) | (d & GP_RIGHT ? CVIN_RIGHT : 0) | (d & GP_DOWN ? CVIN_DOWN : 0) | (d & GP_LEFT ? CVIN_LEFT : 0) |
                                (g.buttons & GP_SOUTH ? CVIN_FIRE_L : 0) | (g.buttons & GP_EAST ? CVIN_FIRE_R : 0));
        } else {
            down = g.buttons;
        }
    }
    pad_new = down & ~pad_was;
    pad_was = down;
}

// everything held, as the Spectrum's keys and its Kempston joystick
static void press(uint8_t k) {
    if (k & KEMP) zx.kempston |= k & 31;
    else zx_key(k, true);
}
static void stick(int kind, uint8_t held, bool own2) {
    for (int i = 0; i < 6; i++) {
        if (!(held >> i & 1)) continue;
        if (i == 5 && own2 && opts.fire2) press((uint8_t)(opts.fire2 - 1));
        else if (kind != STICK_OWN) press(STICK_KEYS[kind][i]);
        else if (i < 5) {
            if (opts.own[i]) press((uint8_t)(opts.own[i] - 1));
        } else {
            press(K_SPACE);
        }
    }
}
static int stick_1(void) { return opts.stick % STICK_N; }
static int stick_2(void) {              // player 2's: 0, one that isn't player 1's
    if (opts.stick2) return (opts.stick2 - 1) % STICK_OWN;
    return stick_1() == STICK_SINCLAIR2 ? STICK_SINCLAIR1 : STICK_SINCLAIR2;
}

static void zx_controls(void) {
    if (typist_busy()) return;
    memset(zx.keys, 0xFF, sizeof zx.keys);
    zx.kempston = 0;
    if (!keyboard) {
        stick(stick_1(), in.held, true);
        if (in.key >= 0 && in.key < 10) zx_key(opts.key[in.key] ? opts.key[in.key] - 1 : DIGIT[in.key], true);
        else if (in.key == CVIN_STAR) zx_key(K_ENTER, true);
    } else {
        if (in.held & CVIN_FIRE_L) zx_key(kb_key(), true);
        if (caps_on) zx_key(K_CAPS, true);
        if (sym_on) zx_key(K_SYM, true);
    }
    stick(stick_2(), second & 31, false);
    if (pad_was & GP_L) zx_key(K_ENTER, true);
    int sh = usb_shift ? K_CAPS : -1;
    for (int i = 0; i < 8; i++)
        if (usb[i].usage) {
            zx_key(usb[i].key, true);
            if (usb[i].shift >= 0) sh = usb[i].shift;
        }
    if (sh >= 0) zx_key(sh, true);
    if (usb_ctrl) zx_key(K_SYM, true);
    memcpy(held_keys, zx.keys, sizeof held_keys);
}

// the stick's steps on a page, repeated while it's held
static uint8_t steps(void) {
    const uint8_t d = in.held & 15;
    if (!d) {
        repeat = 0;
        return pressed & 15;
    }
    repeat++;
    return (pressed & 15) | (repeat > 24 && repeat % 5 == 0 ? d : 0);
}
static void keyboard_mark(void) {
    const uint8_t s = steps();
    kb_move(s & CVIN_RIGHT ? 1 : s & CVIN_LEFT ? -1 : 0, s & CVIN_DOWN ? 1 : s & CVIN_UP ? -1 : 0);
}
static void keyboard_step(void) {
    keyboard_mark();
    if (pressed & CVIN_FIRE_L) {        // the shifts stay down until another key was pressed with them
        if (kb_key() == K_CAPS) caps_on = !caps_on;
        else if (kb_key() == K_SYM) sym_on = !sym_on;
    }
    static bool with;
    if (in.held & CVIN_FIRE_L && kb_key() != K_CAPS && kb_key() != K_SYM) {
        with = true;
    } else if (with) {
        with = caps_on = sym_on = false;
    }
    if (pressed & CVIN_FIRE_R) kb_top = !kb_top;
    if (keyed >= 0 && keyed < 10) opts.key[keyed] = (uint8_t)(kb_key() + 1);
    if (keyed == CVIN_HASH || keyed == CVIN_STAR) {
        keyboard = caps_on = sym_on = false;
        keyed = -1;
    }
}

// ---- the picture -----------------------------------------------------------------------------
static void on_picture(void) {
    zxvid_border(zx.border);
    if (keyboard) kb_draw(kb_top ? 0 : 24 - KB_ROWS, zxvid_pat(), zxvid_col(), "FIRE PRESSES  # DONE  0-9 KEEPS", held_keys);
    zxvid_taken();
}
static void page_draw(void) {
    if (page_shown == pg_version() || !zxvid_wants()) return;
    page_shown = pg_version();
    zxvid_border(0);
    pg_draw(zxvid_pat(), zxvid_col());
    if (at == AT_KEYS) {
        static const uint8_t none[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        kb_draw(10, zxvid_pat(), zxvid_col(), "FIRE KEEPS IT   # LEAVES", none);
    }
    zxvid_taken();
}

// ---- the machine -------------------------------------------------------------------------------
static int wants(void) {
    if (opts.model) return (opts.model - 1) % ZX_MODELS;
    return file_model(store_kind, store_data, store_size, store_name);
}
// the machine it wants, or the nearest there are ROMs for: -1, none will do
static int model_there(void) {
    const int w = wants();
    if (store_has_rom(w)) return w;
    if (store_kind == FILE_DISK || opts.model) return -1;
    if (w == ZX_48) return -1;
    for (int m = w == ZX_128 ? ZX_PLUS2 : ZX_128; m < ZX_MODELS; m++)
        if (store_has_rom(m)) return m;
    return store_kind != FILE_SNAP && store_has_rom(ZX_48) ? ZX_48 : -1;
}

static uint64_t run_t;                  // how much longer the Spectrum should have run, in clocks << 16

static bool machine_start(void) {
    const int m = model_there();
    model = m < 0 ? wants() : m;
    if (m < 0 || !(roms = store_rom(m, fast_rom))) return false;
    zx_init(m, ram, roms);
    zxsnd_reset();
    run_t = 0;
    keyboard = false;
    if (store_kind == FILE_TAPE) tape_rewind();
    if (store_kind == FILE_SNAP) {
        typist_stop();
        return snap_load(store_data, store_size);
    }
    start_type(store_kind, m, &cat, opts.start ? opts.start - 1 : -1);
    return true;
}

// ---- the pages ---------------------------------------------------------------------------------
static const char *file_name(int i) {   // the part of its name that says which it is
    static char s[20];
    const char *n = store_set[i].name;
    static const char *const W[] = {"(Dis", "(Side", "(Tape", "(Part"};
    const char *p = NULL;
    for (int k = 0; k < 4 && !p; k++) p = strstr(n, W[k]);
    snprintf(s, sizeof s, "%.17s", p && store_nset > 1 ? p : n);
    char *const e = strrchr(s, '.');
    if (e && strlen(e) == 4) *e = 0;
    return s;
}

enum { M_GO, M_KEYS, M_SAVE, M_LOAD, M_FILE, M_SIDE, M_TAPE, M_START, M_STICK, M_OWN, M_FIRE2, M_STICK2, M_SOUND, M_MODEL, M_RESTART, M_N };
static int pick;                        // the disk or tape shown
static const char *said = "";           // what the last thing did

static bool off(int i) {
    switch (i) {
    case M_FILE: return store_nset < 1 || store_kind == FILE_SNAP;
    case M_SIDE: return !fdc_disk.data || fdc_disk.sides < 2 || fdc_disk.two_heads;
    case M_TAPE: return !tape_in();
    case M_START: return store_kind != FILE_DISK || !cat.n || model != ZX_PLUS3;
    case M_OWN: return stick_1() != STICK_OWN;
    default: return false;
    }
}

static void menu_draw(void) {
    char s[40];
    pg_clear();
    pg_text(1, 2, C_YELLOW, C_BLACK, "ZX SPECTRUM");
    pg_text(1, 26, C_GREY, C_BLACK, MODEL[model]);
    for (int i = 0; i < M_N; i++) {
        static const char *const NAME[M_N] = {"BACK TO THE GAME", "KEYBOARD", "SAVE STATE", "LOAD STATE", "DISK", "SIDE", "TAPE", "START WITH",
                                              "STICK", "OWN KEYS", "RIGHT FIRE", "PLAYER 2", "SOUND", "MACHINE", "START AGAIN"};
        const int r = 3 + i + (i > 1) + (i > 7);
        const uint8_t p = i == row ? C_BLUE : C_BLACK;
        pg_bar(r, p);
        pg_text(r, 2, off(i) ? C_GREY : C_WHITE, p, i == M_FILE && store_kind == FILE_TAPE ? "CASSETTE" : NAME[i]);
        s[0] = 0;
        if (!off(i)) switch (i) {
        case M_FILE: snprintf(s, sizeof s, "%c%s", pick == store_in ? ' ' : '?', pick < 0 ? "NONE" : file_name(pick)); break;
        case M_SIDE: snprintf(s, sizeof s, " %s", fdc_disk.flip ? "B" : "A"); break;
        case M_TAPE: snprintf(s, sizeof s, " %s %d OF %d", tape_playing() ? "PLAYING" : "STOPPED AT", tape_at() + (tape_at() < tape_blocks()), tape_blocks()); break;
        case M_START: snprintf(s, sizeof s, " %s", opts.start && opts.start <= cat.n ? cat.f[opts.start - 1].name : cat.boots ? "THE DISK'S OWN" : cat.f[0].name); break;
        case M_STICK: snprintf(s, sizeof s, " %s", STICK_NAME[stick_1()]); break;
        case M_FIRE2: snprintf(s, sizeof s, " %s", opts.fire2 ? kb_name(opts.fire2 - 1) : stick_1() == STICK_QAOPS ? "M" : "SPACE"); break;
        case M_STICK2: snprintf(s, sizeof s, " %s", STICK_NAME[stick_2()]); break;
        case M_SOUND: snprintf(s, sizeof s, " %s", opts.sound ? "CONSOLE'S TONES" : "SAMPLES"); break;
        case M_MODEL: snprintf(s, sizeof s, " %s%s", opts.model ? "" : "AUTO: ", MODEL[wants()]); break;
        default: break;
        }
        pg_text(r, 12, i == row ? C_YELLOW : C_CYAN, p, s);
    }
    pg_text(21, 2, C_GREY, C_BLACK, "LEFT AND RIGHT CHANGE A LINE");
    pg_text(22, 2, C_GREY, C_BLACK, "FIRE DOES IT   # GOES BACK");
    pg_text(23, 2, *store_error() ? C_RED : C_GREEN, C_BLACK, *store_error() ? store_error() : said);
}

static void menu_open(void) {
    at = AT_MENU;
    row = 0;
    pick = store_in;
    keyboard = false;
    said = "";
    menu_draw();
}

static void game_go(void) {
    at = AT_RUN;
    zx.taking = false;                  // (the picture it was taking became the page)
    zxsnd_drop();
    store_opts_save();
}

static void error_draw(void) {
    pg_clear();
    pg_text(2, 2, C_YELLOW, C_BLACK, "ZX SPECTRUM");
    if (model_there() < 0) {
        static const char *const FILES[ZX_MODELS][3] = {
            {"48.ROM        (16K)", "", ""},
            {"128.ROM       (32K)", "OR ITS TWO HALVES, 16K EACH:", "128-0.ROM AND 128-1.ROM"},
            {"PLUS2.ROM     (32K)", "OR ITS TWO HALVES, 16K EACH:", "PLUS2-0.ROM AND PLUS2-1.ROM"},
            {"PLUS3.ROM     (64K)", "OR ITS FOUR PARTS, 16K EACH:", "PLUS3-0.ROM TO PLUS3-3.ROM"}};
        const int m = wants();
        char s[40];
        snprintf(s, sizeof s, "%s NEEDS THE %s'S ROM", store_kind == FILE_NONE ? "BASIC" : store_kind == FILE_DISK ? "A DISK" : store_kind == FILE_TAPE ? "THIS TAPE" : "THIS GAME", MODEL[m]);
        pg_text(5, 2, C_WHITE, C_BLACK, s);
        pg_text(6, 2, C_WHITE, C_BLACK, "IN THE CARD'S /BIOS FOLDER:");
        pg_text(8, 2, C_RED, C_BLACK, FILES[m][0]);
        pg_text(9, 2, C_GREY, C_BLACK, FILES[m][1]);
        pg_text(10, 2, C_GREY, C_BLACK, FILES[m][2]);
        pg_text(12, 2, C_WHITE, C_BLACK, "ANY NAME WILL DO IF IT IS THE");
        pg_text(13, 2, C_WHITE, C_BLACK, "SPECTRUM'S.");
        if (*store_bad_rom()) {
            pg_text(15, 2, C_WHITE, C_BLACK, "A FILE THAT ISN'T RIGHT:");
            pg_text(16, 2, C_RED, C_BLACK, store_bad_rom());
        }
        if (*store_error()) pg_text(18, 2, C_RED, C_BLACK, store_error());
        note("ZX Spectrum: ROMs missing");
    } else {
        pg_text(6, 2, C_RED, C_BLACK, *store_error() ? store_error() : "THE SNAPSHOT CAN'T BE LOADED");
        pg_text(8, 2, C_WHITE, C_BLACK, "PRESS FIRE FOR BASIC");
    }
    pg_text(21, 2, C_GREY, C_BLACK, "RESET: BACK TO THE MENU");
}

static void game_start(void) {
    if (fdc_disk.data) catalog_read(&fdc_disk, store_name, &cat);
    if (machine_start()) {
        game_go();
    } else {
        at = AT_ERROR;
        error_draw();
    }
}

static void keys_ask(int first) {       // which key is it to be?
    static const char *const FOR[6] = {"UP", "RIGHT", "DOWN", "LEFT", "THE LEFT FIRE", "THE RIGHT FIRE"};
    char s[40];
    at = AT_KEYS;
    asking = first;
    pg_clear();
    pg_text(3, 2, C_YELLOW, C_BLACK, "THE STICK'S KEYS");
    snprintf(s, sizeof s, "PICK THE KEY FOR %s", FOR[first]);
    pg_text(6, 2, C_WHITE, C_BLACK, s);
}
static void keys_step(void) {
    const uint8_t was = pressed;
    keyboard_mark();
    if (in.held & 15) pg_bar(0, C_BLACK);       // (the page is new)
    int k = -1;
    if (was & (CVIN_FIRE_L | CVIN_FIRE_R)) k = kb_key();
    if (keyed >= 0 && keyed < 10) k = DIGIT[keyed];
    if (k >= 0) {
        if (asking == 5) opts.fire2 = (uint8_t)(k + 1);
        else opts.own[asking] = (uint8_t)(k + 1);
        if (asking < 4) {
            keys_ask(asking + 1);
            return;
        }
    }
    if (k >= 0 || keyed == CVIN_HASH) {
        at = AT_MENU;
        menu_draw();
    }
}

static void state_save(void) {
    said = store_state_save() ? "SAVED" : "";
}
static void state_load(void) {
    const uint8_t *s = store_state_load();
    said = "";
    if (!s) return;
    const int m = snap_state_model(s);
    if (m != model) {
        const uint8_t *const *const r = store_rom(m, fast_rom);
        if (!r) {
            said = "ITS MACHINE HAS NO ROM HERE";
            return;
        }
        roms = r;
        model = m;
    }
    zx_init(model, ram, roms);
    zxsnd_reset();
    typist_stop();
    run_t = 0;
    if (snap_restore(s, SNAP_STATE)) game_go();
}

static void menu_step(void) {
    static int saving;                  // lists until it's done: SAVING is on the screen first
    if (saving) {
        if (!--saving) {
            state_save();
            menu_draw();
        }
        return;
    }
    const uint8_t s = steps();
    const bool go = pressed & (CVIN_FIRE_L | CVIN_FIRE_R);
    if (keyed == CVIN_HASH || menu_asked) {
        menu_asked = false;
        game_go();
        return;
    }
    if (!s && !go) return;
    const int by = s & CVIN_UP ? M_N - 1 : 1;
    if (s & (CVIN_UP | CVIN_DOWN)) {
        do row = (row + by) % M_N;
        while (off(row));
        said = "";
    }
    const int d = s & CVIN_RIGHT ? 1 : s & CVIN_LEFT ? -1 : 0;
    const int turn = d ? d : go ? 1 : 0;
    switch (row) {
    case M_GO:
        if (go) game_go();
        break;
    case M_KEYS:
        if (go) {
            game_go();
            keyboard = true;
        }
        break;
    case M_SAVE:
        if (go) {
            said = "SAVING";
            saving = 10;
        }
        break;
    case M_LOAD:
        if (go) state_load();
        break;
    case M_FILE:
        if (d) pick = (pick + d + store_nset) % store_nset;
        if (go && pick >= 0 && pick != store_in && store_insert(pick)) {
            if (fdc_disk.data) catalog_read(&fdc_disk, store_name, &cat);
            game_go();
        }
        break;
    case M_SIDE:
        if (turn) fdc_disk.flip ^= 1;
        break;
    case M_TAPE:
        if (d) tape_go(tape_at() + d);
        if (go) tape_play(!tape_playing());
        break;
    case M_START:
        if (d) opts.start = (uint8_t)((opts.start + d + cat.n + 1) % (cat.n + 1));
        if (go) game_start();
        break;
    case M_STICK:
        if (turn) opts.stick = (uint8_t)((opts.stick + turn + STICK_N) % STICK_N);
        break;
    case M_OWN:
        if (go) keys_ask(0);
        break;
    case M_FIRE2:
        if (go) keys_ask(5);
        else if (d) opts.fire2 = 0;
        break;
    case M_STICK2:
        if (turn) opts.stick2 = (uint8_t)((stick_2() + turn + STICK_OWN) % STICK_OWN + 1);
        break;
    case M_SOUND:
        if (turn) opts.sound = !opts.sound;
        break;
    case M_MODEL:
        if (d) opts.model = (uint8_t)((opts.model + d + ZX_MODELS + 1) % (ZX_MODELS + 1));
        if (go) game_start();
        break;
    default:
        if (go) game_start();
        break;
    }
    if (at == AT_MENU) menu_draw();
}

// ---- running the Spectrum ---------------------------------------------------------------------------
#define TURBO_BUDGET_US 13500
static uint32_t late_lists, run_lists;  // lists the console took twice, and all of them
static uint8_t loading;                 // lists in a row the disk has been read in, or the tape played

static void on_vblank(void) {           // once a frame of the Spectrum's
    typist_frame();
}

// A list that took longer than it lasts to make is followed by lists without
// a new picture until the time is won back: the game doesn't slow down.
#define LIST_US 15900
static int32_t behind;

static ZX_HOT void run(uint32_t list_t) {
    const uint32_t t0 = time_us_32();
    zx.want = behind == 0 && zxvid_wants();
    run_t += (((uint64_t)list_t * zx.hz) << 16) / ARC_CONSOLE_HZ;
    zx_run((int)(run_t >> 16));
    run_t &= 0xFFFF;
    // while a disk or a tape loads, or the first keys are typed, it runs as fast as it can
    const bool reading = (fdc_motor_on() && fdc_now() - fdc_last() < 30000) || tape_playing();
    if (!reading) loading = 0;
    else if (loading < 255) loading++;
    if (typist_busy() || loading > 20) {
        while (time_us_32() - t0 < TURBO_BUDGET_US) {
            zx.want = zxvid_wants();
            zx_run(7000);
        }
        zxsnd_run();
        zxsnd_drop();
    }
    zxsnd_run();
    zxsnd_frame();
}

// ---- the lists ------------------------------------------------------------------------------------
static uint8_t after;                   // plain sound-only lists to go after the samples

static size_t make_list(void) {
    static bool samples = true;
    const bool running = at == AT_RUN;
    if (running && (!opts.sound || zxsnd_busy())) {
        int16_t s[ARC_PCM_N];
        samples = true;
        after = 2;
        zxsnd_take(s, ARC_PCM_N);
        return zxvid_pcm_list(list, &dac, s);
    }
    uint8_t psg[24];
    int n;
    if (samples || !running) n = arc_dac_silence(&dac, psg);
    else n = zxsnd_tones(psg);
    if (after) {
        after--;
        return arc_list_after(list, psg, n);
    }
    samples = false;
    zxsnd_drop();
    return zxvid_plain_list(list, psg, n);
}

static void on_exit_save(void) {
    static char s[48];                  // for the menu's last line: pictures a second, late lists
    if (run_lists > 300) {
        snprintf(s, sizeof s, "ZX Spectrum %u/s %uL", (unsigned)(zxvid_stats.pictures * 59ull / run_lists), (unsigned)late_lists);
        note(s);
    }
    store_flush();
}

int main(void) {
    static const cvf_config_t cfg = {gbkernel_bin, GBKERNEL_BIN_LEN, handoff_bin, HANDOFF_BIN_LEN};
    cvf_start(&cfg);                    // first: the console is parked, waiting
    cvd_start();
    arc_dac_init(&dac);
    cvin_init(&in);
    zxvid_init();
    zx_picture = on_picture;
    zx_vblank = on_vblank;
    zxsnd_init(ARC_PCM_PERIOD_T, ARC_PCM_N);
    note("ZX Spectrum");
    pg_clear();
    pg_text(11, 11, C_YELLOW, C_BLACK, "ZX SPECTRUM");
    page_draw();

    bool started = false, pending = false;
    size_t len = 0;
    uint32_t seen = 0, lists = 0;
    for (;;) {
        const uint32_t now = time_us_32();
        cvf_task(now);
        cvusb_task();
        cvkey_t k;
        while (started && cvusb_key(&k)) usb_in(&k);
        if (pending && cvf_publish(list, len)) pending = false;
        if (pending || cvf_frames() == seen) {
            if (!started) continue;
            if (store_scan() && at == AT_RUN) store_step(now);
            continue;
        }
        const uint32_t f = cvf_frames();
        static bool ran;                    // (a list made on a page may take its time: a disk is read there)
        const bool was = ran;
        ran = at == AT_RUN;
        if (ran && was) {
            if (seen && f != seen + 1) late_lists += f - seen - 1;
            run_lists += f - seen;
        }
        seen = f;
        if (!started && ++lists > 20) {     // (the first page is on the screen: the card now)
            started = true;
            const bool ps = cvpsram_init();
            const bool card = store_start();
            cvf_on_exit(on_exit_save);
            cvusb_start();
            if (ps && card) {
                store_scan_roms();
                const bool ok = store_open();
                store_opts_load();
                if (ok) game_start();
                else error_draw();
            } else {
                error_draw();
            }
            seen = cvf_frames();
        }
        if (started) {
            controls();
            switch (at) {
            case AT_RUN:
                if (keyboard) keyboard_step();
                else if (pad_new & GP_R) keyboard = true;
                if (keyed == CVIN_HASH || menu_asked) {
                    menu_asked = false;
                    menu_open();
                    break;
                }
                zx_controls();
                break;
            case AT_MENU: menu_step(); break;
            case AT_KEYS: keys_step(); break;
            default:
                if ((pressed & (CVIN_FIRE_L | CVIN_FIRE_R)) && !store_nset) break;
                if ((pressed & (CVIN_FIRE_L | CVIN_FIRE_R)) && store_kind != FILE_DISK && model_there() >= 0) {
                    store_kind = FILE_NONE;
                    game_start();
                }
                break;
            }
        }
        if (at == AT_RUN) run(!opts.sound || zxsnd_busy() ? ARC_PCM_PERIOD_T : ARC_FRAME_T);
        else page_draw();
        len = make_list();
        pending = true;
        behind += (int32_t)(time_us_32() - now) - LIST_US;
        if (behind < 0) behind = 0;
        if (behind > 60000) behind = 60000;
    }
}
