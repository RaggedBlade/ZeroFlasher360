/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_checks.h"
#include "../../tests/optional_alloc_mock.c"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static Storage storage;
static File handle, other;
static uint8_t* peer;
static uint8_t* image;
static unsigned size, calls;
static bool short_read, fail_close, occupied, fail_stat, wrong_size;
static char folder[64], alias[32];

File* storage_file_alloc(Storage* s) { assert(s == &storage && !other.open); return handle.open ? &other : &handle; }
void storage_file_free(File* f) { assert(!f->open); }
bool storage_file_open(File* f, const char* path, int mode, int how) {
    bool label = strstr(path, "/.zf-name") != NULL;
    assert(mode == FSAM_READ || (label && how == FSOM_CREATE_ALWAYS));
    *f = (File){.open = true, .sidecar = label};
    return true;
}
bool storage_file_close(File* f) { f->open = false; return !fail_close; }
FS_Error storage_file_get_error(File* f) { (void)f; return FSE_OK; }
bool storage_file_is_open(File* f) { return f->open; }
uint64_t storage_file_size(File* f) {
    return f->sidecar ? strlen(alias) : size - (f == &other && wrong_size);
}
bool storage_file_seek(File* f, uint32_t pos, bool absolute) {
    assert(absolute);
    f->position = pos;
    return pos <= storage_file_size(f);
}
size_t storage_file_read(File* f, void* out, size_t n) {
    assert(f->open && f->position + n <= storage_file_size(f));
    memcpy(out, (f->sidecar ? (uint8_t*)alias : f == &other ? peer : image) + f->position, n);
    f->position += n;
    return n - short_read;
}
size_t storage_file_write(File* f, const void* in, size_t n) {
    assert(f->sidecar && n < sizeof(alias));
    memcpy(alias, in, n);
    alias[n] = 0;
    return n;
}
bool storage_file_sync(File* f) { return f->sidecar; }
FS_Error storage_common_stat(Storage* s, const char* path, void* info) {
    assert(s == &storage && !info);
    if(fail_stat) return FSE_ERROR;
    return occupied && strstr(path, "/Original.nand.verified") ? FSE_OK : FSE_NOT_EXIST;
}
void storage_simply_mkdir(Storage* s, const char* path) {
    assert(s == &storage && zf_folder_path(path));
    strcpy(folder, path);
}
bool storage_dir_exists(Storage* s, const char* path) { return s == &storage && !strcmp(path, folder); }
void furi_string_printf(FuriString* out, const char* format, ...) {
    va_list args;
    va_start(args, format);
    int n = vsnprintf(out->text, sizeof(out->text), format, args);
    va_end(args);
    assert(n > 0 && (unsigned)n < sizeof(out->text));
}
const char* furi_string_get_cstr(const FuriString* p) { return p->text; }
void furi_string_cat_str(FuriString* p, const char* suffix) { strcat(p->text, suffix); }
bool zf_valid_stem(const char* name) { return *name && strlen(name) <= 24; }
bool zf_receipt_matches(Storage* s, const ZfFile* file, const uint8_t digest[32]) {
    return s == &storage && !memcmp(file->receipt.evidence.sha256, digest, 32);
}
static bool cancel(void* ctx, const char* stage, uint32_t done, uint32_t total) {
    assert(!ctx && stage && done < total);
    return ++calls < 3;
}
static bool target(void* ctx, NandProgramInput input, uint32_t off, void* out, size_t n) {
    assert(!ctx && input == NandProgramTarget && n == 528 && !(off % n) && off + n <= size);
    memcpy(out, image + off, n);
    return true;
}
static unsigned samples, flip_at, fail_at;
static bool live_read(void* ctx, uint32_t off, void* dst, size_t n) {
    (void)ctx;
    if(++samples == fail_at) return false;
    assert(off + n <= size);
    memcpy(dst, image + off, n);
    if(samples == flip_at) *(uint8_t*)dst ^= 1;
    return true;
}

int main(void) {
    ZfMeter m = {0};
    assert(zf_meter_update(&m, true, UINT32_MAX - 499, 1000, 0, 4096, 512));
    assert(!zf_meter_update(&m, false, UINT32_MAX - 399, 1000, 10, 4096, 512));
    assert(zf_meter_update(&m, false, 500, 1000, 1024, 4096, 512));
    assert(m.elapsed == 1 && m.kib == 512 && m.remaining == 3 && m.eta);
    assert(zf_meter_update(&m, false, 600, 1000, 0, 0, 528) && !m.eta);
    assert(zf_meter_update(&m, false, 1600, 1000, 1024, 0, 528) && m.kib == 528 && !m.eta);
    assert(zf_meter_update(&m, true, 1000, 1000, 100, 300, 512));
    assert(zf_meter_update(&m, false, 2000, 1000, 200, 300, 512));
    assert(m.kib == 50 && m.remaining == 1);
    ZfForecast f = {.save = 20, .read = 20, .sd = 5, .validate = 6, .compare = 3};
    zf_forecast_apply(&f, "Save full backup", &m);
    assert(m.remaining == 18 && m.projected);
    assert(zf_forecast_write(&f, 0, 100) == 63);
    assert(zf_forecast_write(&f, 10, 100) == 70);
    zf_forecast_stage(&f, NULL, &m, "Validate source");
    m.remaining = 6;
    zf_forecast_apply(&f, "Validate source", &m);
    assert(m.remaining == 70 && m.projected);
    assert(!zf_forecast_write(&f, 200, 100));
    assert(zf_space_needed(32768, 528, false) == 34u * 1024 * 1024);
    assert(zf_space_needed(98304, 512, true) == 97u * 1024 * 1024 + 36u * 98304);
    assert(zf_space_needed(0x800000u, 512, true) > UINT32_MAX);
    size = 48u << 20;
    image = calloc(1, size);
    assert(image);
    ZfFile file = {.path = "/ext/dump.bin", .action = ZfCompare};
    ZfScan scan;
    file.probe.image.file_bytes = size;
    assert(!zf_scan(&storage, &file, &scan, NULL, NULL));
    ZfMap map;
    peer = malloc(size);
    assert(peer);
    memcpy(peer, image, size);
    peer[size-1] = 1;
    assert(!zf_map(&storage, &file, "second", &map, NULL, NULL));
    assert(map.logical && map.blocks == 3072 && map.changed == 1 && map.different_bytes == 1);
    assert(map.flags[3071] == ZfChanged && !strcmp(map.identity, "unknown"));
    free(map.flags);
    const char* expected = "152ba99dbaf6c7dde5955a8484835194ed4fc0f20a0ea774667f148a25cb03c4";
    char hex[65];
    for(unsigned i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", scan.digest[i]);
    assert(!strcmp(hex, expected) && !scan.metadata && !scan.raw && !scan.receipt);
    FuriString dest;
    assert(zf_destination(&storage, file.path, size, true, &dest));
    assert(strstr(dest.text, "Unsorted-0001.emmc"));
    file.probe.image.file_bytes = size = 32768u * 528;
    for(unsigned i = 0; i < 32768; i++) {
        uint8_t* p = image + i * 528;
        memset(p + 512, 255, 16);
        p[513] = i / 32;
        p[514] = i / 8192;
        p[0] = i;
        nand_ecc_update(p);
    }
    assert(zf_destination(&storage, file.path, size, false, &dest));
    assert(strstr(dest.text, "/Original.nand"));
    char original[64];
    strcpy(original, folder);
    char match[ZfFolderSize];
    assert(zf_known_folder(&storage, live_read, NULL, 528, match));
    assert(!strcmp(match, folder) && samples == 64);
    flip_at = samples + 33;
    assert(!zf_known_folder(&storage, live_read, NULL, 528, match) && !*match);
    memset(image + 32*528, 0xff, 528);
    assert(!zf_known_folder(&storage, live_read, NULL, 528, match));
    memcpy(image + 32*528, image, 528);
    image[32*528] = 32;
    image[32*528+513] = 1;
    nand_ecc_update(image + 32*528);
    assert(zf_known_folder(&storage, live_read, NULL, 528, match));
    image[100 * 528] ^= 1;
    occupied = true;
    assert(zf_destination(&storage, file.path, size, false, &dest));
    assert(!strcmp(original, folder) && strstr(dest.text, "/Backup-0002.nand"));
    image[32 * 528] ^= 1;
    nand_ecc_update(image + 32 * 528);
    assert(zf_destination(&storage, file.path, size, false, &dest) && strcmp(original, folder));
    fail_stat = true;
    assert(!zf_destination(&storage, file.path, size, false, &dest));
    fail_stat = false;
    assert(!zf_folder_path("/ext/apps_data/zeroflasher360/Xbox-0123456789ab/other"));
    assert(!zf_folder_path("/ext/nand360/Xbox-0123456789ab/other"));
    char name[25] = "Living room";
    assert(zf_folder_name(&storage, folder, name, true));
    name[0] = 0;
    assert(zf_folder_name(&storage, folder, name, false) && !strcmp(name, "Living room"));
    for(unsigned i = 320; i <= 321; i++) {
        image[i * 528 + 517] = 0;
        nand_ecc_update(image + i * 528);
    }
    /* The reserve references bad block 10. A mismatched last ID is insufficient. */
    uint8_t* reserve = image + 1023u * 32 * 528;
    reserve[513] = 10; reserve[514] = 0;
    nand_ecc_update(reserve);
    assert(!zf_map(&storage, &file, NULL, &map, NULL, NULL));
    assert(!map.remaps && map.errors == 1 && map.bad == 1);
    free(map.flags);
    memcpy(reserve + 31 * 528, reserve, 528);
    flip_at = samples + 6;
    assert(!zf_live_health(live_read, NULL, 32768, 1, &map, NULL, NULL));
    assert(map.unstable == 1 && map.first_unstable == 2 && map.ecc_pages == 2);
    assert(map.bad == 1 && map.remaps == 1);
    free(map.flags);
    fail_at = samples + 2;
    assert(zf_live_health(live_read, NULL, 32768, 1, &map, NULL, NULL) && !map.flags);
    assert(!zf_live_health(live_read, NULL, 256, 3, &map, NULL, NULL));
    assert(map.logical && !map.ecc_pages && !map.bad && !map.unstable);
    free(map.flags);
    assert(zf_live_health(live_read, NULL, 256, 3, &map, cancel, NULL) && !map.flags);
    calls = 0;
    memcpy(peer, image, size);
    assert(!zf_map(&storage, &file, "second", &map, NULL, NULL));
    assert(map.identified && map.ecc_pages == 1);
    assert(!map.logical && map.blocks == 1024 && !map.changed && !map.different_bytes);
    assert(!strcmp(map.identity, "match") && !strcmp(map.board, "unknown"));
    assert(map.remaps == 1 && map.flags[1023] == ZfRemap && map.flags[10] == ZfBad);
    free(map.flags);
    peer[100 * 528] ^= 1;
    peer[10 * 32 * 528 + 517] ^= 1;
    assert(!zf_map(&storage, &file, "second", &map, NULL, NULL));
    assert(map.flags[3] == (ZfEcc | ZfChanged) && map.flags[10] == (ZfBad | ZfChanged));
    assert(map.changed == 2 && map.different_bytes == 2);
    assert(map.first_page == 100 && map.spare_bytes == 1 && !strcmp(map.kernel, "unknown"));
    free(map.flags);
    peer[32 * 528] ^= 1;
    nand_ecc_update(peer + 32 * 528);
    assert(!zf_map(&storage, &file, "second", &map, NULL, NULL));
    assert(!strcmp(map.identity, "different") && map.changed == 3);
    free(map.flags);
    wrong_size = true;
    assert(strstr(zf_map(&storage, &file, "second", &map, NULL, NULL), "sizes differ"));
    assert(!map.flags && !handle.open && !other.open);
    wrong_size = false;
    assert(zf_map(&storage, &file, file.path, &map, NULL, NULL));
    assert(zf_map(&storage, &file, "second", &map, cancel, NULL));
    assert(!map.flags && !handle.open && !other.open);
    calls = 0;
    free(peer);
    ZfProbe live;
    NandProgramPlan plan = {.total_pages = 32768, .sector = 528};
    assert(zf_target_info(&(NandProgramIo){.read = target}, &plan, &live));
    assert(live.have_layout && live.layout == 1);
    file.action = ZfRestore;
    assert(!zf_scan(&storage, &file, &scan, NULL, NULL));
    assert(scan.receipt && !scan.hash_match && scan.raw && scan.ecc_errors == 1);
    assert(scan.layout_known && scan.bad_blocks == 1 && scan.first_bad == 10);
    memcpy(file.receipt.evidence.sha256, scan.digest, 32);
    nand_optional_mock.max_block = 0;
    assert(zf_map(&storage, &file, NULL, &map, NULL, NULL) && !map.flags);
    assert(!zf_scan(&storage, &file, &scan, NULL, NULL) && scan.hash_match);
    assert(zf_scan(&storage, &file, &scan, cancel, NULL) && !scan.hash_match && !handle.open);
    short_read = true;
    assert(zf_scan(&storage, &file, &scan, NULL, NULL) && !handle.open);
    short_read = false;
    fail_close = true;
    assert(zf_scan(&storage, &file, &scan, NULL, NULL) && !handle.open);
    free(image);
    puts("Scan, faults, digest, bad blocks, identity folders, target probe, ETA and space passed");
    return 0;
}
