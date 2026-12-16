/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_files.h"
#include "../zf_import.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Four FAT entries. Never permit writing the image or touching an unrelated file. */
#define STEM "Trinity 01"
#define DEST ZF_ROOT "/" STEM
#define SRC ZF_ROOT "/Original"
typedef struct {
    const char* path;
    unsigned bytes;
    ZfReceipt data;
} Entry;
static Entry image, original, renamed, copy;
static Storage storage;
static ZfFile view;
static const char* collision;
static unsigned stats, fail_stat, writes, moves, removals, verified_reads;
static enum {
    Good, ShortWrite, SyncFailed, CorruptRead, TargetAppears, MoveFailed, NoMove, BothNames, MovedWithError,
    PostMoveSize, PostMoveReceipt, SourceReceiptChanged, RemoveFailed
} fault;

static void reset(bool emmc) {
    const unsigned size = emmc ? 48u << 20 : 32768u * 528;
    ZfReceipt r = {.config = emmc ? 0xc0462002u : 0x01198010u, .evidence = {size, {1, 2, 3}}};
    image = (Entry){.path = emmc ? SRC ".emmc" : SRC ".nand", .bytes = size};
    original = (Entry){emmc ? SRC ".emmc.verified" : SRC ".nand.verified", sizeof(r), r};
    renamed = (Entry){.path = emmc ? DEST ".emmc" : DEST ".nand"};
    copy = (Entry){.path = emmc ? DEST ".emmc.verified" : DEST ".nand.verified"};
    view = (ZfFile){.action = ZfRestore, .path = image.path, .receipt = r};
    assert(nand_image_detect(size, &view.probe.image));
    fault = Good;
    collision = NULL;
    stats = fail_stat = writes = moves = removals = verified_reads = 0;
}

static Entry* lookup(const char* path) {
    Entry* entries[] = {&image, &original, &renamed, &copy};
    for(unsigned i = 0; i < 4; ++i)
        if(!strcasecmp(path, entries[i]->path)) return entries[i];
    return NULL;
}

FS_Error storage_common_stat(Storage* s, const char* path, void* out) {
    assert(s == &storage);
    if(++stats == fail_stat) return FSE_ERROR;
    Entry* e = lookup(path);
    bool other = collision && !strcasecmp(collision, path);
    if(!other && (!e || !e->bytes)) return FSE_NOT_EXIST;
    if(out) *(FileInfo*)out = (FileInfo){.size = other ? 7 : e->bytes};
    return FSE_OK;
}

FS_Error storage_common_rename_safe(Storage* s, const char* old, const char* dest) {
    assert(s == &storage && lookup(old) == &image && lookup(dest) == &renamed);
    assert(!moves && image.bytes && !renamed.bytes && original.bytes);
    assert(verified_reads && copy.bytes == sizeof(copy.data));
    assert(!memcmp(&copy.data, &view.receipt, sizeof(view.receipt)));
    ++moves;
    if(fault == TargetAppears) { renamed.bytes = 7; return FSE_EXIST; }
    if(fault == MoveFailed) return FSE_ERROR;
    if(fault == NoMove) return FSE_OK;
    renamed.bytes = image.bytes - (fault == PostMoveSize);
    if(fault != BothNames) image.bytes = 0;
    if(fault == PostMoveReceipt) copy.data.evidence.sha256[0] ^= 1;
    if(fault == SourceReceiptChanged) original.data.evidence.sha256[0] ^= 1;
    return fault == MovedWithError ? FSE_ERROR : FSE_OK;
}

FS_Error storage_common_remove(Storage* s, const char* path) {
    assert(s == &storage && lookup(path) == &original && !image.bytes && renamed.bytes);
    assert(!memcmp(&copy.data, &original.data, sizeof(copy.data)));
    ++removals;
    if(fault == RemoveFailed) return FSE_ERROR;
    original.bytes = 0;
    return FSE_OK;
}

FuriString* furi_string_alloc_printf(const char* format, ...) {
    FuriString* p = calloc(1, sizeof(*p));
    assert(p);
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(p->text, sizeof(p->text), format, ap);
    va_end(ap);
    assert(n > 0 && (size_t)n < sizeof(p->text));
    return p;
}
void furi_string_free(FuriString* p) { free(p); }
const char* furi_string_get_cstr(const FuriString* p) { return p->text; }
File* storage_file_alloc(Storage* s) { assert(s == &storage); return calloc(1, sizeof(File)); }
void storage_file_free(File* file) { assert(!file->open); free(file); }
bool storage_file_open(File* file, const char* path, int mode, int how) {
    Entry* e = lookup(path);
    assert(e == &original || e == &copy);
    file->handle = e;
    if(mode == FSAM_WRITE) {
        assert(e == &copy && how == FSOM_CREATE_NEW && !e->bytes && !moves);
        file->converted = true;
    } else {
        assert(mode == FSAM_READ && how == FSOM_OPEN_EXISTING);
        if(!e->bytes) return false;
    }
    file->open = true;
    return true;
}
bool storage_file_close(File* f) { f->open = false; return true; }
FS_Error storage_file_get_error(File* f) { (void)f; return FSE_OK; }
uint64_t storage_file_size(File* f) { return ((Entry*)f->handle)->bytes; }
bool storage_file_sync(File* f) { assert(f->converted); return fault != SyncFailed; }
size_t storage_file_write(File* f, const void* data, size_t n) {
    assert(f->converted && f->handle == &copy && n == sizeof(copy.data));
    ++writes;
    memcpy(&copy.data, data, n);
    copy.bytes = n - (fault == ShortWrite);
    return copy.bytes;
}
size_t storage_file_read(File* f, void* data, size_t n) {
    Entry* e = f->handle;
    assert(!f->converted && e->bytes == n && n == sizeof(e->data));
    memcpy(data, &e->data, n);
    if(e == &copy) {
        ++verified_reads;
        if(fault == CorruptRead) ((uint8_t*)data)[n-1] ^= 1;
    }
    return n;
}
bool storage_file_seek(File* f, uint32_t off, bool abs) {
    (void)f; (void)off; (void)abs; assert(false); return false;
}
bool zf_import_candidate(const ZfProbe* p) { (void)p; assert(false); return false; }
const char* zf_import_check(const ZfProbe* p, const NandProgramIo* io, uint32_t cfg, uint64_t n) {
    (void)p; (void)io; (void)cfg; (void)n; assert(false); return "unexpected import";
}

static void refused(const char* stem) {
    assert(zf_rename_backup(&storage, &view, stem, NULL, NULL));
    assert(!writes && !moves && !removals && image.bytes);
}

int main(void) {
    reset(false);
    assert(zf_can_rename(&view));
    assert(zf_valid_stem("a") && zf_valid_stem("A0-1_b") && zf_valid_stem(STEM));
    assert(zf_valid_stem("123456789012345678901234"));
    const char* bad[] = {NULL, "", " x", "x ", "../a", "a/b", "a\\b", "a:b", "x.nand", "a\tb",
        "1234567890123456789012345", "prewrite_backup_01", "PREWRITE_BACKUP_x", "\xc3\xa9"};
    for(unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        assert(!zf_valid_stem(bad[i]));
        refused(bad[i]);
    }
    for(unsigned action = ZfInspect; action <= ZfImport; ++action) {
        if(action == ZfRestore) continue;
        view.action = (ZfFileAction)action;
        assert(!zf_can_rename(&view));
        refused(STEM);
    }
    reset(false);
    view.path = ZF_ROOT "/Xbox-0123456789ab/Backup-0002.nand";
    assert(zf_can_rename(&view));
    const char* forbidden[] = {"/ext/nand360/Original.nand",
                               "/ext/nand360/Xbox-0123456789ab/Backup-0002.nand",
                               "/ext/apps_data/zeroflasher360_other/Backup-0002.nand",
                               ZF_ROOT "/Xbox-0123456789ab/Original.nand",
                               ZF_ROOT "/Xbox-0123456789ab/ORIGINAL.emmc",
                               ZF_ROOT "/Xbox-0123456789ab/nested/test.nand","/ext/other/a.nand", ZF_ROOT "/folder/a.nand", ZF_ROOT "/a.bin",
                               ZF_ROOT "/prewrite_backup_0001.nand"};
    for(unsigned i = 0; i < sizeof(forbidden)/sizeof(*forbidden); ++i) {
        image.path = view.path = forbidden[i];
        assert(!zf_can_rename(&view));
        refused(STEM);
    }
    reset(false);
    refused("ORIGINAL");
    const char* conflicts[] = {ZF_ROOT "/write.pending", SRC ".nand.sha256", SRC ".nand.write-reviewed",
        SRC ".nand.write-verified", ZF_ROOT "/TRINITY 01.NaNd", DEST ".bin", DEST ".emmc",
        DEST ".part", DEST ".verified", DEST ".nand.verified", DEST ".emmc.verified",
        DEST ".bin.verified", DEST ".sha256", DEST ".bin.sha256", DEST ".nand.write-verified",
        DEST ".emmc.write-reviewed"};
    for(unsigned i = 0; i < sizeof(conflicts)/sizeof(*conflicts); ++i) {
        collision = conflicts[i];
        refused(STEM);
    }
    collision = NULL;
    --image.bytes;
    refused(STEM);
    ++image.bytes;
    original.data.evidence.sha256[31] ^= 1;
    refused(STEM);
    original.bytes = 0;
    refused(STEM);

    for(unsigned emmc = 0; emmc <= 1; ++emmc) {
        reset(emmc);
        assert(!zf_rename_backup(&storage, &view, STEM, NULL, NULL));
        assert(renamed.bytes == view.receipt.evidence.bytes && !image.bytes && !original.bytes);
        assert(writes == 1 && moves == 1 && removals == 1 && verified_reads >= 2);
        unsigned total = stats;
        for(unsigned i = 1; i <= total; ++i) {
            reset(emmc);
            fail_stat = i;
            assert(zf_rename_backup(&storage, &view, STEM, NULL, NULL));
            assert(image.bytes ? original.bytes : (renamed.bytes && copy.bytes));
        }
    }
    for(unsigned i = ShortWrite; i <= RemoveFailed; ++i) {
        reset(false);
        fault = i;
        assert(zf_rename_backup(&storage, &view, STEM, NULL, NULL));
        assert(original.bytes && (i == RemoveFailed || !removals));
        if(i <= CorruptRead) assert(!moves && image.bytes);
        if(i == TargetAppears) assert(renamed.bytes == 7 && image.bytes);
        if(i == MoveFailed || i == NoMove) assert(image.bytes && !renamed.bytes);
        if(i == BothNames) assert(image.bytes && renamed.bytes && copy.bytes);
        if(i >= MovedWithError) assert(!image.bytes && renamed.bytes && copy.bytes);
    }
    puts("Backup rename: FAT collisions, path policy, receipt integrity, transfer and stat faults passed");
    return 0;
}
