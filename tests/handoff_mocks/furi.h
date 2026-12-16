/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <storage/storage.h>
#define RECORD_LOADER "loader"
void* furi_record_open(const char*);
void furi_record_close(const char*);
void furi_string_cat_printf(FuriString*,const char*,...);

bool furi_string_empty(const FuriString*);
