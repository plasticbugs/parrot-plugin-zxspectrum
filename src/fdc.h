// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// fdc.h -- the disk controller, an NEC uPD765A as the +3 wires it (polled,
// no interrupts, no terminal count), with a disk's cells (disk.h) turning
// under the head at 300 turns a minute.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "disk.h"

extern disk_t fdc_disk;                 // drive A (no data: no disk)
void fdc_reset(void);
void fdc_motor(bool on);
bool fdc_motor_on(void);
uint8_t fdc_status(void);               // port 2FFD
uint8_t fdc_data_r(void);               // port 3FFD
void fdc_data_w(uint8_t v);
uint64_t fdc_last(void);                // when it was last asked to do something (cells)
uint64_t fdc_now(void);                 // from the machine: the time in cells, 2 us each
int fdc_track(void);
extern uint32_t fdc_reads;              // sectors read (for tests)
#ifdef ZX_HOST
extern void (*fdc_host_log)(const char *what, const uint8_t *b, int n);
#endif
extern struct fdc_state fdc_state;      // (a saved state keeps it)
enum { FDC_STATE_MAX = 256 };
extern const uint32_t fdc_state_size;
void fdc_state_from(const uint8_t *s, int64_t then);    // one kept when fdc_now() was then
