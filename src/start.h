// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Parrot Cart contributors
//
// start.h -- what kind of file one is, which machine it wants, and what to
// type to start it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "catalog.h"

enum { FILE_NONE, FILE_DISK, FILE_TAPE, FILE_SNAP };
int file_kind(const uint8_t *d, uint32_t n);
int file_model(int kind, const uint8_t *d, uint32_t n, const char *name);  // ZX_*
// after zx_init(): types what starts it (c: the disk's, file: which of its programs, -1 as the disk does)
void start_type(int kind, int model, const catalog_t *c, int file);
