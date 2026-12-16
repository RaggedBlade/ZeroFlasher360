/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {
  int unused;
} Storage;
typedef struct {
  bool source, open, sidecar, converted;
  uint32_t position;
  void* handle;
} File;
typedef struct {
  char text[256];
} FuriString;
typedef enum { FSE_OK, FSE_EXIST, FSE_NOT_EXIST, FSE_ERROR } FS_Error;
enum { FSAM_READ, FSAM_WRITE, FSAM_READ_WRITE, FSOM_OPEN_EXISTING, FSOM_CREATE_NEW, FSOM_CREATE_ALWAYS };
File *storage_file_alloc(Storage *);
void storage_file_free(File *);
bool storage_file_open(File *, const char *, int, int);
bool storage_file_close(File *);
bool storage_file_is_open(File *);
bool storage_file_seek(File *, uint32_t, bool);
size_t storage_file_read(File *, void *, size_t);
size_t storage_file_write(File *, const void *, size_t);
uint64_t storage_file_size(File *);
bool storage_file_sync(File *);
bool storage_file_exists(Storage *, const char *);
bool storage_dir_exists(Storage *, const char *);
FS_Error storage_common_mkdir(Storage *, const char *);
FS_Error storage_common_remove(Storage *, const char *);
FS_Error storage_common_rename(Storage *, const char *, const char *);
FS_Error storage_common_rename_safe(Storage *, const char *, const char *);
bool storage_simply_remove_recursive(Storage *, const char *);
FuriString *furi_string_alloc(void);
FuriString *furi_string_alloc_set(const char *);
FuriString *furi_string_alloc_printf(const char *, ...);
void furi_string_printf(FuriString *, const char *, ...);
void furi_string_free(FuriString *);
const char *furi_string_get_cstr(const FuriString *);

FS_Error storage_common_stat(Storage*, const char*, void*);
FS_Error storage_common_fs_info(Storage*, const char*, uint64_t*, uint64_t*);
FuriString* furi_string_alloc_set_str(const char*);
bool furi_string_end_withi(const FuriString*, const char*);
void furi_string_cat_str(FuriString*, const char*);

void furi_string_set(FuriString*,const FuriString*);
void storage_simply_mkdir(Storage*,const char*);

/* Directory iteration API used by bounded local key lookup. */
typedef struct {uint8_t flags;uint64_t size;} FileInfo;
enum {FSF_DIRECTORY=1};
bool storage_dir_open(File*,const char*);
bool storage_dir_close(File*);
bool storage_dir_read(File*,FileInfo*,char*,uint16_t);
FS_Error storage_file_get_error(File*);
