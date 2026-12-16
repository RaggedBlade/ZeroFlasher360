/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <string.h>
#include <furi.h>
#include <core/memmgr_heap.h>

static struct {
    File file;
    bool source, full, occupied, corrupt, fail_remove, fail_close, fail_sync;
    unsigned writes, reads, removed, ticks, cancel_at;
    uint32_t limit;
    size_t largest;
    char path[48];
} test;
static uint8_t data[1u << 20];
static Storage storage;
static const char* image = "/ext/apps_data/zeroflasher360/example.bin";

size_t memmgr_get_free_heap(void) { return 22000; }
size_t memmgr_get_minimum_free_heap(void) { return 12288; }
size_t memmgr_heap_get_max_free_block(void) { return test.largest; }
int32_t furi_kernel_lock(void) { return 0; }
int32_t furi_kernel_unlock(void) { return 1; }
bool furi_kernel_is_irq_or_masked(void) { return false; }
uint32_t furi_get_tick(void) { return test.ticks; }
uint32_t furi_ms_to_ticks(uint32_t ms) { return ms; }

#include "../zf_bench.c"

FS_Error storage_common_fs_info(Storage* s, const char* path, uint64_t* total, uint64_t* avail) {
    assert(s == &storage && !strcmp(path, "/ext") && !test.source);
    *total = 64 * Sample;
    *avail = test.full ? Sample : *total;
    return FSE_OK;
}
File* storage_file_alloc(Storage* s) { assert(s == &storage); return &test.file; }
void storage_file_free(File* f) { assert(!f->open); }
bool storage_file_open(File* f, const char* path, int mode, int how) {
    if(test.source) {
        assert(!strcmp(path, image) && mode == FSAM_READ && how == FSOM_OPEN_EXISTING);
    } else {
        assert(mode == FSAM_READ_WRITE && how == FSOM_CREATE_NEW && strcmp(path, image));
        snprintf(test.path, sizeof(test.path), "%s", path);
    }
    f->position = 0;
    return f->open = !test.occupied;
}
bool storage_file_close(File* f) { f->open = false; return !test.fail_close; }
FS_Error storage_file_get_error(File* f) { (void)f; return FSE_OK; }
bool storage_file_seek(File* f, uint32_t pos, bool abs) {
    assert(f->open && !test.source && !pos && abs);
    f->position = pos;
    return true;
}
size_t storage_file_read(File* f, void* out, size_t n) {
    assert(f->open && f->position + n <= Sample);
    if(test.limit && f->position >= test.limit) return 0;
    memcpy(out, data + f->position, n);
    if(test.corrupt) ((uint8_t*)out)[n - 1] ^= 1;
    f->position += n;
    test.ticks += n / 1024;
    ++test.reads;
    return n;
}
size_t storage_file_write(File* f, const void* in, size_t n) {
    assert(f->open && !test.source && f->position + n <= Sample);
    if(test.limit && f->position >= test.limit) return n - 1;
    memcpy(data + f->position, in, n);
    f->position += n;
    test.ticks += n / 1024;
    ++test.writes;
    return n;
}
bool storage_file_sync(File* f) {
    assert(f->open && !test.source);
    test.ticks += 1024;
    return !test.fail_sync;
}
FS_Error storage_common_remove(Storage* s, const char* path) {
    assert(s == &storage && !test.file.open && !test.source && !test.occupied);
    assert(!strcmp(path, test.path));
    ++test.removed;
    return test.fail_remove ? FSE_ERROR : FSE_OK;
}
static bool progress(void* context, const char* stage, uint32_t done, uint32_t total) {
    assert(context == &test && stage && done <= total && total == 2048);
    return !test.cancel_at || test.reads + test.writes < test.cancel_at;
}
static void run(const char* expected) {
    ZfBench rates;
    const char* error = zf_bench_sd(&storage, test.source ? image : NULL, &rates, progress, &test);
    assert(!test.file.open && test.removed == (unsigned)(!test.source && !test.full && !test.occupied));
    if(expected) {
        assert(error && !strcmp(error, expected));
        assert(!rates.write_kib && !rates.read_kib && !rates.chunk_bytes);
    } else {
        assert(!error && rates.read_kib == 1000 && rates.write_kib == (test.source ? 0 : 500));
        assert(rates.chunk_bytes == (test.largest ? Chunk : 1024));
        assert(test.reads == Sample / rates.chunk_bytes && test.writes == (test.source ? 0 : test.reads));
    }
    memset(&test, 0, sizeof(test));
}
int main(void) {
    char ram[80];
    test.largest = 18000;
    zf_bench_ram(ram);
    assert(strstr(ram, "Largest block 17 KiB"));
    test.ticks = UINT32_MAX - 100;
    run(NULL);
    run(NULL);
    test.source = true; run(NULL);
    test.full = true; run("Need 2 MiB free");
    test.occupied = true; run("Cannot create test file");
    test.corrupt = true; run("SD data mismatch");
    test.fail_remove = true; run("Test file remains\nin app data");
    test.fail_close = true; run("SD close failed");
    test.fail_sync = true; run("SD sync failed");
    test.limit = 2048; run("SD write failed");
    test.source = true; test.limit = 2048; run("SD read failed");
    test.cancel_at = 1; run("Cancelled");
    test.cancel_at = 1030; run("Cancelled");
    test.source = true; test.cancel_at = 10; run("Cancelled");
    puts("SD benchmark rates, temp ownership, data verification, low RAM, failure and cancellation passed");
}
