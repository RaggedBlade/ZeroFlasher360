/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <storage/storage.h>
#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))
void furi_string_cat_printf(FuriString*, const char*, ...);
#define RECORD_STORAGE "storage"
void* furi_record_open(const char*);
void furi_record_close(const char*);
uint32_t furi_get_tick(void);
