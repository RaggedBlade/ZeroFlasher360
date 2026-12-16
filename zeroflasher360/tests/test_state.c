/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_state.h"
#include "../../app/nand_sha256.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define FOLDER ZF_ROOT "/Xbox-0123456789ab"

typedef struct { uint8_t data[512]; size_t size; bool exists; } Entry;
static Entry prefs, log_file, marker;
static Storage storage;
static File file;
static FS_Error status;
static FS_Error old_write, old_pc;
FS_Error storage_common_stat(Storage* s, const char* path, void* info) {
    assert(s == &storage && !info);
    if(!strcmp(path, "/ext/nand360/write.pending")) return old_write;
    assert(!strcmp(path, "/ext/nand360/.pc-pending"));
    return old_pc;
}
static enum {
    Healthy, NoMemory, NoOpen, SizeError, ShortRead, ReadError, ShortWrite, WriteError,
    SyncError, CloseError
} fault;
static unsigned at, reads, writes;

bool zf_folder_path(const char* path) { return !strcmp(path, FOLDER); }
File* storage_file_alloc(Storage* s) {
    assert(s == &storage && !file.open);
    return fault == NoMemory ? NULL : &file;
}
void storage_file_free(File* f) { assert(!f->open); }
bool storage_file_open(File* f, const char* path, int mode, int how) {
    Entry* e = !strcmp(path, ZF_ROOT "/.zf-prefs") ? &prefs :
               !strcmp(path, FOLDER "/.zf-log") ? &log_file : &marker;
    if(e == &marker) assert(!strcmp(path, ZF_PC_PENDING));
    status = FSE_OK;
    if(fault == NoOpen) return false;
    if(mode == FSAM_READ) {
        assert(how == FSOM_OPEN_EXISTING);
        if(!e->exists) return false;
    } else {
        assert(mode == FSAM_WRITE && how == (e == &marker ? FSOM_CREATE_NEW : FSOM_CREATE_ALWAYS));
        if(e->exists && how == FSOM_CREATE_NEW) return false;
        *e = (Entry){.exists = true};
    }
    *f = (File){.handle = e, .open = true, .source = mode == FSAM_READ};
    reads = writes = 0;
    return true;
}
FS_Error storage_file_get_error(File* f) { (void)f; return status; }
uint64_t storage_file_size(File* f) {
    status = fault == SizeError ? FSE_ERROR : FSE_OK;
    return ((Entry*)f->handle)->size;
}
size_t storage_file_read(File* f, void* data, size_t n) {
    Entry* e = f->handle;
    assert(f->open && f->source && f->position + n <= e->size);
    ++reads;
    if(fault == ShortRead && reads == at) --n;
    status = fault == ReadError && reads == at ? FSE_ERROR : FSE_OK;
    memcpy(data, e->data + f->position, n);
    f->position += n;
    return n;
}
size_t storage_file_write(File* f, const void* data, size_t n) {
    Entry* e = f->handle;
    assert(f->open && !f->source && e->size + n <= sizeof(e->data));
    ++writes;
    if(fault == ShortWrite && writes == at) --n;
    status = fault == WriteError && writes == at ? FSE_ERROR : FSE_OK;
    memcpy(e->data + e->size, data, n);
    e->size += n;
    return n;
}
bool storage_file_sync(File* f) { assert(f->open && !f->source); return fault != SyncError; }
bool storage_file_close(File* f) { f->open = false; return fault != CloseError; }

static void damaged(Entry* e) {
    ZfPreferences p;
    ZfHistory h;
    char label[32] = "unchanged";
    Entry saved = *e;
    for(unsigned i = 0; i < 5; ++i) {
        *e = saved;
        if(i < 3) e->data[i == 0 ? 0 : i == 1 ? 4 : e->size - 1] ^= 1;
        else if(i == 3) --e->size;
        else ++e->size;
        if(e == &prefs) {
            assert(!zf_preferences(&storage, &p, false));
            assert(!memcmp(&p, &(ZfPreferences){0}, sizeof(p)));
        } else if(e == &log_file) {
            assert(!zf_history(&storage, FOLDER, &h, NULL));
            assert(!memcmp(&h, &(ZfHistory){0}, sizeof(h)));
        } else {
            assert(!zf_pc_marker(&storage, label, false) && !strcmp(label, "unchanged"));
            assert(!zf_pc_marker(&storage, label, true) && e->exists);
        }
    }
    *e = saved;
}

int main(void) {
    assert(!strcmp(ZF_PC_PENDING, "/ext/apps_data/zeroflasher360/.pc-pending"));
    old_write = old_pc = FSE_NOT_EXIST;
    assert(zf_legacy_write_status(&storage) == FSE_NOT_EXIST);
    old_write = FSE_OK;
    assert(zf_legacy_write_status(&storage) == FSE_OK);
    old_write = FSE_NOT_EXIST;
    old_pc = FSE_OK;
    assert(zf_legacy_write_status(&storage) == FSE_OK);
    old_pc = FSE_ERROR;
    assert(zf_legacy_write_status(&storage) == FSE_ERROR);
    old_pc = FSE_NOT_EXIST;
    old_write = FSE_ERROR;
    assert(zf_legacy_write_status(&storage) == FSE_ERROR && !writes && !reads);
    old_write = FSE_NOT_EXIST;
    ZfPreferences p = {.gpio = 1, .details = 1, .vibrate = 1, .remember = 1, .directory = FOLDER}, q;
    assert(!zf_preferences(&storage, &q, false));
    assert(zf_preferences(&storage, &p, true) && zf_preferences(&storage, &q, false));
    assert(!memcmp(&p, &q, sizeof(p)));
    q.remember = 0;
    assert(!zf_preferences(&storage, &q, true));
    q = p;
    strcpy(q.directory, "/ext/../bad");
    assert(!zf_preferences(&storage, &q, true));
    damaged(&prefs);

    /* Valid digest with out-of-range flag still must not select a harness. */
    prefs.data[4] = 2;
    NandSha256 hash;
    nand_sha256_init(&hash);
    nand_sha256_update(&hash, prefs.data, prefs.size - 32);
    nand_sha256_final(&hash, prefs.data + prefs.size - 32);
    assert(!zf_preferences(&storage, &q, false) && !q.gpio);

    ZfHistory h;
    assert(!zf_history(&storage, "/ext", &h, "Other"));
    assert(!zf_history(&storage, FOLDER, &h, NULL));
    const char* events[] = {"First", "Backup", "Scan", "Compare"};
    for(unsigned i = 0; i < 4; ++i) assert(zf_history(&storage, FOLDER, &h, events[i]));
    assert(!zf_history(&storage, FOLDER, &h, "Invalid\nname"));
    assert(!zf_history(&storage, FOLDER, &h, "012345678901234567890123"));
    assert(zf_history(&storage, FOLDER, &h, NULL));
    for(unsigned i = 0; i < 3; ++i) assert(!strcmp(h.rows[i], events[3 - i]));
    damaged(&log_file);

    char label[32] = "Trinity.nand", readback[32] = "";
    assert(!zf_pc_marker(&storage, readback, true) && !marker.exists);
    assert(zf_pc_marker(&storage, label, true) && reads == 3);
    assert(!zf_pc_marker(&storage, "Other.nand", true));
    assert(zf_pc_marker(&storage, readback, false) && !strcmp(readback, label));
    damaged(&marker);

    for(at = 1; at <= 3; ++at) {
        for(fault = NoMemory; fault <= CloseError; ++fault) {
            marker = (Entry){0};
            assert(!zf_pc_marker(&storage, label, true));
            assert(!file.open);
        }
    }
    puts("Preferences, recent history and exclusive USB recovery marker fault checks passed");
}
