/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
typedef struct Storage { int unused; } Storage;
typedef struct File File;
enum { FSAM_READ, FSAM_WRITE, FSAM_READ_WRITE, FSOM_CREATE_NEW, FSOM_OPEN_EXISTING, FSE_EXIST, FSE_IO, FSE_NOT_EXIST };
File* storage_file_alloc(Storage*);
void storage_file_free(File*);
bool storage_file_open(File*, const char*, int, int);
bool storage_file_is_open(File*);
bool storage_file_close(File*);
int storage_file_get_error(File*);
uint64_t storage_file_size(File*);
bool storage_file_seek(File*, uint32_t, bool);
uint16_t storage_file_read(File*, void*, uint16_t);
uint16_t storage_file_write(File*, const void*, uint16_t);
bool storage_file_sync(File*);
