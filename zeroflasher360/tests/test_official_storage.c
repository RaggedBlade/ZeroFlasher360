/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_capture.h"
#include "../zf_files.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Model four independent directory entries. No rename API is linked here. */
enum { Pages = 3, MaxBytes = Pages * 528 };
typedef struct {
    const char* path;
    bool exists;
    uint32_t size, read;
    uint8_t data[MaxBytes];
} Entry;
static Entry source, target, receipt, copy, marker;
static Storage storage;
static enum { Good, LowSpace, Collision, LateCollision, ShortWrite, CorruptCopy,
              Cancel, RemoveFailed, WrongDigest, BadReceipt } fault;
static uint32_t bytes;

static Entry* lookup(const char* path) {
    Entry* all[] = {&source, &target, &receipt, &copy, &marker};
    for(unsigned i = 0; i < 5; ++i)
        if(all[i]->path && !strcmp(path, all[i]->path)) return all[i];
    return NULL;
}
FS_Error storage_common_stat(Storage* s, const char* path, void* info) {
    assert(s == &storage);
    Entry* e = lookup(path);
    if(!e || !e->exists) return FSE_NOT_EXIST;
    if(info) *(FileInfo*)info = (FileInfo){.size = e->size};
    return FSE_OK;
}
FS_Error storage_common_fs_info(Storage* s, const char* path, uint64_t* total, uint64_t* free_bytes) {
    assert(s == &storage && !strcmp(path, "/ext"));
    *total = 1u << 30;
    *free_bytes = bytes + (1u << 20) - (fault == LowSpace);
    return FSE_OK;
}
FS_Error storage_common_remove(Storage* s, const char* path) {
    assert(s == &storage);
    Entry* e = lookup(path);
    if(e==&marker) {assert(marker.exists && !source.exists);marker.exists=false;return FSE_OK;}
    assert(e == &source || (e == &receipt && !source.exists));
    assert(target.exists && target.size == bytes && target.read >= bytes);
    assert(!memcmp(source.data, target.data, bytes));
    if(receipt.exists) {
        assert(copy.exists && copy.size == sizeof(ZfReceipt));
        assert(!memcmp(copy.data, receipt.data, copy.size));
    }
    if(fault == RemoveFailed) return FSE_ERROR;
    e->exists = false;
    return FSE_OK;
}
File* storage_file_alloc(Storage* s) { assert(s == &storage); return calloc(1, sizeof(File)); }
void storage_file_free(File* f) { assert(!f->open); free(f); }
bool storage_file_open(File* f, const char* path, int access, int mode) {
    Entry* e = lookup(path);
    assert(e && !f->open);
    if(access == FSAM_WRITE) {
        assert(mode == FSOM_CREATE_NEW);
        if(e == &target && fault == LateCollision) {
            target.exists = true;
            target.data[0] = 0xaa;
            target.size = 1;
        }
        if(e->exists) return false;
        e->exists = true;
    } else {
        assert(access == FSAM_READ && mode == FSOM_OPEN_EXISTING);
        if(!e->exists) return false;
    }
    *f = (File){.open = true, .handle = e, .converted = access == FSAM_WRITE};
    return true;
}
bool storage_file_is_open(File* f) {return f->open;}
bool storage_file_close(File* f) { f->open = false; return true; }
FS_Error storage_file_get_error(File* f) { (void)f; return FSE_OK; }
uint64_t storage_file_size(File* f) { return ((Entry*)f->handle)->size; }
bool storage_file_seek(File* f, uint32_t pos, bool absolute) {
    (void)f; (void)pos; (void)absolute; abort();
}
size_t storage_file_read(File* f, void* out, size_t n) {
    Entry* e = f->handle;
    assert(f->open && !f->converted && f->position + n <= e->size);
    memcpy(out, e->data + f->position, n);
    f->position += n;
    e->read += n;
    return n;
}
size_t storage_file_write(File* f, const void* in, size_t n) {
    Entry* e = f->handle;
    assert(f->open && f->converted && e->size + n <= sizeof(e->data));
    if(e == &target && fault == ShortWrite) --n;
    memcpy(e->data + e->size, in, n);
    e->size += n;
    return n;
}
bool storage_file_sync(File* f) {
    if(f->handle == &target && fault == CorruptCopy) target.data[bytes - 1] ^= 1;
    if(f->handle == &copy && fault == BadReceipt) copy.data[0] ^= 1;
    return true;
}
FuriString* furi_string_alloc_printf(const char* fmt, ...) {
    FuriString* p = malloc(sizeof(*p));
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(p->text, sizeof(p->text), fmt, ap);
    va_end(ap);
    assert(n > 0 && (size_t)n < sizeof(p->text));
    return p;
}
const char* furi_string_get_cstr(const FuriString* p) { return p->text; }
void furi_string_free(FuriString* p) { free(p); }

static bool progress(void* ctx, uint32_t done, uint32_t total) {
    assert(ctx == &storage && done <= total && total == bytes);
    return !(fault == Cancel && target.exists && done);
}
static void exercise(bool rename_backup, bool emmc) {
    unsigned sector = emmc ? 512 : 528;
    bytes = sector * Pages;
    uint8_t data[MaxBytes];
    for(unsigned i = 0; i < bytes; ++i) data[i] = (uint8_t)(i ^ (i >> 7));
    source = target = receipt = copy = (Entry){0};
    marker=(Entry){.path=ZF_ROOT "/JRunner-0001.bin.part"};
    char part[48], bin[48];
    ZfCapture capture = {.pages = Pages, .sector = sector};
    ZfFile file = {.action = ZfRestore};
    if(rename_backup) {
        file.path = source.path = emmc ? ZF_ROOT "/A.emmc" : ZF_ROOT "/A.nand";
        target.path = emmc ? ZF_ROOT "/B.emmc" : ZF_ROOT "/B.nand";
        receipt.path = emmc ? ZF_ROOT "/A.emmc.verified" : ZF_ROOT "/A.nand.verified";
        copy.path = emmc ? ZF_ROOT "/B.emmc.verified" : ZF_ROOT "/B.nand.verified";
        source.exists = receipt.exists = true;
        source.size = file.receipt.evidence.bytes = bytes;
        memcpy(source.data, data, bytes);
        NandSha256 hash;
        nand_sha256_init(&hash);
        nand_sha256_update(&hash, data, bytes);
        nand_sha256_final(&hash, file.receipt.evidence.sha256);
        if(fault == WrongDigest) file.receipt.evidence.sha256[0] ^= 1;
        receipt.size = sizeof(file.receipt);
        memcpy(receipt.data, &file.receipt, receipt.size);
    } else {
        source.path = ZF_ROOT "/JRunner-0001.part";
        target.path = ZF_ROOT "/JRunner-0001.bin";
        assert(!zf_capture_start(&storage, &capture, part, bin));
        for(unsigned i = 0; i < Pages; ++i)
            assert(zf_capture_page(&capture, emmc ? 0x57 : 3, i, data + i * sector));
        if(fault == WrongDigest) nand_sha256_update(&capture.hash, data, 1);
    }
    if(fault == Collision) {
        target.exists = true;
        target.data[0] = 0xaa;
        target.size = 1;
    }
    const char* error = rename_backup ?
        zf_rename_backup(&storage, &file, "B", progress, &storage) :
        zf_capture_finish(&storage, &capture, part, bin, NULL, progress, &storage);
    if(fault == Good) {
        assert(!error && !source.exists && !receipt.exists && target.exists);
        assert(target.size == bytes && !memcmp(data, target.data, bytes));
        assert(copy.exists == rename_backup);
    } else {
        assert(error && source.exists && source.size == bytes && !memcmp(source.data, data, bytes));
        if(rename_backup)
            assert(receipt.exists && !memcmp(receipt.data, &file.receipt, sizeof(file.receipt)));
        if(fault == Collision || fault == LateCollision)
            assert(target.exists && target.size == 1 && target.data[0] == 0xaa);
        if(fault == LowSpace) assert(!target.exists && !copy.exists);
    }
}
int main(void) {
    for(fault = Good; fault <= BadReceipt; ++fault) {
        for(unsigned emmc = 0; emmc <= 1; ++emmc) {
            exercise(true, emmc);
            if(fault != BadReceipt) exercise(false, emmc);
        }
    }
    puts("Official firmware storage tests passed for NAND and eMMC capture and backup renaming");
}
