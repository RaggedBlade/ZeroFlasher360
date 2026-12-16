/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_host.h"
#include "../zf_protocol.h"
#include <input/input.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../tests/optional_alloc_mock.c"

#ifdef TEST_BASELINE_HOST
static const bool baseline_host = true;
#else
static const bool baseline_host = false;
#endif

#if defined(TEST_BASELINE_HOST) || defined(TEST_RECOVERY_BASELINE) || \
    defined(TEST_JOURNAL_BASELINE) || defined(TEST_JOURNAL_PRE_RECORD)
enum { HeaderReads = 0, CurrentHost = 0 };
#else
enum { HeaderReads = 1, CurrentHost = 1 };
#endif

/* In-memory SD and console: failures are independent of the production journal logic. */
typedef struct { char name[64]; uint8_t bytes[300000]; size_t length; } Image;
static Image images[8];
struct File { Image* image; size_t offset; int error; bool registered; };
static unsigned live_file_handles;
static struct {
    uint8_t flash[256][528];
    uint32_t slot_address[256];
    uint8_t higher[258][528];
    bool emmc;
    uint32_t config, capacity, tick, max_good, erase_pages, slow_above;
    int write_fail, sync_fail, read_fail;
    unsigned sd_writes, sd_syncs, sd_reads, reads, writes, erases;
    unsigned sd_seeks;
    bool offline, bad_size, bad_seek, short_read, bad_read, cancel_read;
    unsigned create_attempts, failed_closes;
    bool create_all_exists, create_io_fail;
    unsigned mismatch_at, cancel_at;
    uint64_t sd_read_bytes;
    bool program_fail, verify_fail, corrupt_footer, stream_cleanup_fail;
    bool flip_replay, flipped, other_console, other_card;
    unsigned stream_begins, stream_ends, init_calls, ext_reads, stops;
    bool init_fail;
} model;
static Storage storage;
static FuriMessageQueue keys;

File* storage_file_alloc(Storage* s) { (void)s; return calloc(1, sizeof(File)); }
void storage_file_free(File* f) { if(f->registered) storage_file_close(f); free(f); }
bool storage_file_open(File* f, const char* path, int access, int mode) {
    /* Momentum registers the File before even a failed CREATE_NEW backend open. */
    (void)access; assert(!f->registered);
    f->registered = true; ++live_file_handles;
    if(mode == FSOM_CREATE_NEW) {
        ++model.create_attempts;
        if(model.create_all_exists || model.create_io_fail) {
            f->error = model.create_all_exists ? FSE_EXIST : FSE_IO; return false;
        }
    }
    for(unsigned i = 0; i < 8; ++i) if(!strcmp(images[i].name, path)) {
        if(mode == FSOM_CREATE_NEW) { f->error = FSE_EXIST; return false; }
        f->image = &images[i]; f->offset = 0; f->error = 0; return true;
    }
    if(mode != FSOM_CREATE_NEW) { f->error = FSE_NOT_EXIST; return false; }
    for(unsigned i = 0; i < 8; ++i) if(!*images[i].name) {
        snprintf(images[i].name, sizeof(images[i].name), "%s", path);
        images[i].length=0;
        f->image = &images[i]; f->offset = 0; f->error = 0; return true;
    }
    f->error = FSE_IO; return false;
}
bool storage_file_is_open(File* f) { return f->registered; }
bool storage_file_close(File* f) {
    bool ok = f->image != NULL;
    if(f->registered) {
        assert(live_file_handles); --live_file_handles;
        if(!ok) ++model.failed_closes;
    }
    f->registered = false; f->image = NULL; f->error = ok ? 0 : FSE_IO;
    return ok; /* Failed backend opens can close with an error but still release the registration. */
}
int storage_file_get_error(File* f) { return f->error; }
uint64_t storage_file_size(File* f) {
    assert(f->image);
    if(model.bad_size) f->error = FSE_IO;
    return f->image->length;
}
bool storage_file_seek(File* f, uint32_t pos, bool absolute) {
    ++model.sd_seeks;
    if(model.bad_seek) return false;
    assert(absolute); if(!f->image || pos > f->image->length) return false; f->offset = pos; return true;
}
uint16_t storage_file_write(File* f, const void* data, uint16_t size) {
    assert(f->image); unsigned call = model.sd_writes++;
    if((int)call == model.write_fail) return 0;
    assert(f->offset + size <= sizeof(f->image->bytes));
    memcpy(f->image->bytes + f->offset, data, size); f->offset += size;
    if(f->offset > f->image->length) f->image->length = f->offset;
    return size;
}
uint16_t storage_file_read(File* f, void* data, uint16_t size) {
    assert(f->image); unsigned call = model.sd_reads++;
    if((int)call == model.read_fail || size > f->image->length - f->offset) return 0;
    if(model.short_read && size) --size;
    if(model.bad_read) f->error = FSE_IO;
    if(model.cancel_read) keys.cancelled = true;
    memcpy(data, f->image->bytes + f->offset, size); f->offset += size;
    if(model.flip_replay && !model.flipped && model.erases > 2 &&
       f->image == &images[0] && size >= 528) {
        ((uint8_t*)data)[3] ^= 1;
        model.flipped = true;
    }
    model.sd_read_bytes += size; return size;
}
bool storage_file_sync(File* f) {
    assert(f->image); unsigned call = model.sd_syncs++;
    if(model.corrupt_footer && strstr(f->image->name,".undo") && f->image->length>24) f->image->bytes[f->image->length - 1] ^= 1;
    return (int)call != model.sync_fail;
}
int furi_message_queue_get(FuriMessageQueue* q, void* data, uint32_t timeout) {
    (void)timeout;
    if(!q->cancelled) return FuriStatusError;
    q->cancelled = false; *(InputKey*)data = InputKeyBack; return FuriStatusOk;
}
void nand_bus_close(NandBus* bus) { assert(!model.offline); bus->active = false; }
static ZfTransportProfile speed_profile;
static uint32_t speed_rate = 250000, speed_cap, speed_config;
static bool reference_speed, fallback_speed;
bool zf_transport_select(ZfTransportProfile p) {
    assert(!model.offline);
    speed_profile = p; speed_rate = 250000; speed_cap = 0; reference_speed = fallback_speed = false; return true;
}
ZfTransportProfile zf_transport_profile(void) { return speed_profile; }
uint32_t zf_transport_rate(void) { return speed_rate; }
uint32_t zf_transport_clock(uint32_t khz) {
    uint32_t max = speed_profile == ZfTransportSafe ? 250000 : speed_profile == ZfTransportSpi1 ? 32000000 : 4000000;
    if(speed_cap && speed_cap < max) max = speed_cap;
    speed_rate = !khz || (uint64_t)khz * 1000 > max ? max : khz * 1000;
    return speed_rate;
}
void zf_transport_reference(bool enabled) { reference_speed = enabled; }
void zf_transport_accept(uint32_t hz, uint32_t config, bool fallback) {
    speed_cap = speed_rate = hz; speed_config = config; reference_speed = false; fallback_speed = fallback;
}
bool zf_transport_ready(void) { return speed_profile == ZfTransportSafe || speed_cap; }
bool zf_transport_write_allowed(uint32_t config) {
    return speed_profile == ZfTransportSafe || (speed_cap && (config & ~8u) == (speed_config & ~8u));
}
uint32_t zf_bus_clock(uint32_t khz) { assert(!model.offline); return zf_transport_clock(khz); }
uint32_t furi_get_tick(void) { return model.tick; }
uint32_t furi_ms_to_ticks(uint32_t ms) { return ms; }
int32_t zf_smbus_transfer(uint32_t arg, uint8_t data[528]) {
    assert(!model.offline); (void)arg; (void)data; return 0;
}
void zf_smbus_release(void) { assert(!model.offline); }
static uint8_t* model_page(uint32_t page) {
    if(page < 256)return model.flash[page];
    if(page < 512)return model.higher[page-256];
    if(page == 0x18000 || page == 0x18001)return model.higher[256+page-0x18000];
    return NULL;
}

uint32_t zf_bus_command(NandBus* bus, unsigned cmd, uint32_t arg, uint8_t data[528]) {
    assert(!model.offline);
    if(cmd == 0x21) {
        ++model.stops;
        bus->active = true; bus->emmc = false; bus->config = 0; return 0;
    }
    if(cmd == 0x22) { bus->active = false; return 0; }
    if(cmd == 0x01) {
        if(!bus->active) return 0;
        bus->emmc = model.emmc;
        return bus->config = model.config;
    }
    if(cmd == 0x51) {
        ++model.init_calls;
        return model.init_fail || !bus->emmc ? 0x8000 : 0;
    }
    if(cmd == 0x24) { memcpy(data, &model.config, 4); return 0; }
    if(cmd == 0x52) {memset(data,model.other_card?0x76:0x22,16);return 0;}
    if(cmd == 0x54) {
        ++model.ext_reads;
        memset(data, 0, 512);
        for(unsigned i = 0; i < 4; ++i) data[212 + i] = model.capacity >> (8 * i);
        return 0;
    }
    if(!bus->active || arg >= model.capacity) return 0x8000;
    unsigned slot = arg % 256;
    uint8_t* physical = model_page(arg);
    if(cmd == 2 || cmd == 0x55) {
        ++model.reads;
        if(model.reads == model.cancel_at) keys.cancelled = true;
        model.tick += reference_speed || speed_profile == ZfTransportSafe ? 10 :
            model.slow_above && speed_rate > model.slow_above ? 12 : 1;
        if(physical)memcpy(data,physical,model.emmc ? 512 : 528);
        else for(unsigned b = 0; b < (model.emmc ? 512u : 528u); ++b)data[b]=(uint8_t)(arg+b);
        if(model.other_console)memset(data, 0x76, model.emmc ? 512 : 528);
        if(!reference_speed && !fallback_speed && speed_rate > model.max_good) data[0] ^= 1;
        if(model.reads == model.mismatch_at || (model.verify_fail && model.writes)) data[0] ^= 1;
        return 0;
    }
    if(cmd == 5) {
        assert(!model.emmc && arg % model.erase_pages == 0);
        ++model.erases;
        for(unsigned i = 0; i < model.erase_pages; ++i) {
            uint8_t* p = model_page(arg+i);
            assert(p);memset(p,255,528);
        }
        return 0;
    }
    if(cmd == 3 || cmd == 0x57) {
        ++model.writes;
        model.slot_address[slot] = arg;
        if(model.program_fail) return 0x8000;
        assert(physical);
        if(model.emmc) memcpy(physical, data, 512);
        else for(unsigned i = 0; i < 528; ++i) physical[i] &= data[i];
        return 0;
    }
    return 0;
}
bool zf_bus_stream_begin(NandBus* bus, ZfBusStream* stream, uint32_t first, uint32_t count) {
    assert(!model.offline);
    if(!bus->active || stream->active || first > model.capacity || count > model.capacity - first) return false;
    ++model.stream_begins;
    *stream = (ZfBusStream){.next = first, .remaining = count, .active = count != 0};
    return true;
}
bool zf_bus_stream_end(NandBus* bus, ZfBusStream* stream) {
    assert(!model.offline);
    if(!stream->active) return true;
    ++model.stream_ends; stream->active = false;
    if(model.stream_cleanup_fail) { bus->status = ZfProtocolError; bus->active = false; return false; }
    return true;
}
bool zf_bus_stream_next(NandBus* bus, ZfBusStream* stream, uint8_t data[528]) {
    assert(!model.offline);
    if(!stream->active || !stream->remaining) return false;
    if(zf_bus_command(bus, bus->emmc ? 0x55 : 2, stream->next++, data)) return false;
    if(!--stream->remaining) return zf_bus_stream_end(bus, stream);
    return true;
}
static void setup(bool emmc) {
    nand_optional_mock_reset(); nand_optional_mock.max_block = 0; /* Exercise the fixed-buffer fallback by default. */
    memset(&model, 0, sizeof(model)); memset(images, 0, sizeof(images)); keys.cancelled = false;
    model.emmc = emmc; model.config = emmc ? 0xc0462002 : 0x1198010;
    model.capacity = emmc ? 0x18002 : 32768;
    model.erase_pages = 32;
    model.write_fail = model.read_fail = model.sync_fail = -1;
    model.max_good = UINT32_MAX;
    zf_transport_select(ZfTransportSafe);
    for(unsigned page = 0; page < 258; ++page)
        for(unsigned b = 0; b < 528; ++b)model.higher[page][b]=(uint8_t)(page+b);
    for(unsigned page = 0; page < 256; ++page) {
        model.slot_address[page] = page;
        for(unsigned b = 0; b < 528; ++b) model.flash[page][b] = (uint8_t)(page + b);
    }
}
static ZfHost* start(bool writable) {
    ZfHost* h = zf_host_alloc(&storage, &keys, writable); uint8_t data[528];
    assert(zf_host_command(h, 0x21, 0, data) == 0); return h;
}
static bool recover(const char* path) {
    ZfHost* h = zf_host_alloc(&storage, &keys, true);
    bool ok = zf_host_recover(h, path); zf_host_free(h); return ok;
}
static bool cancel_after_reads(void* context) {
    return model.reads >= *(unsigned*)context;
}
static void read_stream_tests(void) {
    uint8_t data[528];
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        setup(emmc); ZfHost* h = start(false);
        unsigned begin = emmc ? ZfReadEmmcBegin : ZfReadNandBegin;
        assert(zf_host_command(h, emmc ? ZfReadNandBegin : ZfReadEmmcBegin, 1, data));
        assert(zf_host_command(h, begin, model.capacity + 1, data) && !model.stream_begins);
        assert(!zf_host_command(h, begin, 0, data) && !model.reads);
        assert(!zf_host_command(h, ZfReadEnd, 0, NULL));
        assert(!zf_host_command(h, begin, 3, data));
        for(unsigned page = 0; page < 3; ++page) {
            assert(!zf_host_command(h, ZfReadNext, 0, data));
            assert(!memcmp(data, model.flash[page], emmc ? 512 : 528));
        }
        assert(model.reads == 3 && model.stream_ends == 1);
        assert(!zf_host_command(h, ZfReadEnd, 0, NULL) && model.stream_ends == 1);
        assert(!zf_host_command(h, begin, 2, data));
        assert(zf_host_command(h, 1, 0, data) && model.stream_ends == 2);
        assert(!zf_host_command(h, begin, 2, data));
        unsigned stop = model.reads;
        zf_host_set_cancel_check(h, cancel_after_reads, &stop);
        assert(zf_host_command(h, ZfReadNext, 0, data));
        assert(!zf_host_command(h, ZfReadEnd, 0, NULL) && model.stream_ends == 3);
        zf_host_free(h);
        assert(!model.sd_writes && !model.writes && !model.erases);
    }
    setup(true); ZfHost* h = start(true);
    assert(!zf_host_command(h, ZfReadEmmcBegin, 2, data));
    model.stream_cleanup_fail = true;
    assert(zf_host_command(h, 0x57, 0, data));
    assert(!model.writes && !model.sd_writes && zf_host_error(h)); zf_host_free(h);
    setup(true); h = start(false);
    assert(!zf_host_command(h, ZfReadEmmcBegin, 2, data)); zf_host_free(h);
    assert(model.stream_ends == 1);
}
static void journal_name_tests(void) {
    uint8_t data[528]; memset(data, 0xa5, sizeof(data));
    // A legacy journal must be refused before reading or updating its checkpoints.
    setup(false);
    strcpy(images[0].name, "/ext/nand360/mini_usb_0001.undo");
    strcpy(images[1].name, "/ext/nand360/mini_usb_0001.undo.state");
    images[0].length = 512;
    memcpy(images[1].bytes, "KEEP", 4); images[1].length = 4;
    ZfHost* h = start(true);
    assert(!zf_host_recover(h, images[0].name) && zf_host_error(h));
    zf_host_free(h);
    assert(!model.sd_reads && !model.sd_writes && !model.create_attempts && !live_file_handles);
    assert(!model.writes && !model.erases);
    assert(images[1].length == 4 && !memcmp(images[1].bytes, "KEEP", 4));

    setup(false);
    for(unsigned i = 0; i < 2; ++i) {
        snprintf(images[i].name, sizeof(images[i].name), "/ext/apps_data/zeroflasher360/mini_usb_%04u.undo", i + 1);
        memcpy(images[i].bytes, "KEEP", 4); images[i].length = 4;
    }
    h = start(true);
    assert(!zf_host_command(h, 3, 0, data));
    assert(!strcmp(zf_host_journal(h), "/ext/apps_data/zeroflasher360/mini_usb_0003.undo"));
    assert(model.create_attempts == 5 && model.failed_closes == 4);
    for(unsigned i = 0; i < 2; ++i)
        assert(images[i].length == 4 && !memcmp(images[i].bytes, "KEEP", 4));
    zf_host_free(h); assert(!live_file_handles);
    setup(false); model.create_io_fail = true; h = start(true);
    assert(zf_host_command(h, 3, 0, data));
    assert(model.create_attempts == 1 && model.failed_closes == 2 && !live_file_handles);
    assert(!*zf_host_journal(h));
    assert(!model.writes && !model.erases); zf_host_free(h);
    setup(false); model.create_all_exists = true; h = start(true);
    assert(zf_host_command(h, 3, 0, data));
    assert(model.create_attempts == 9999 && model.failed_closes == 10000 && !live_file_handles);
    assert(!*zf_host_journal(h));
    assert(!model.writes && !model.erases); zf_host_free(h);
    setup(false); model.sync_fail = 0; h = start(true);
    assert(zf_host_command(h, 3, 0, data) && !*zf_host_journal(h));
    assert(!model.writes && !model.erases); zf_host_free(h);
    puts("Journal names: collisions preserved, failed opens closed, I/O refusal and 9999-name exhaustion passed");
}
static void detection_tests(void) {
    uint8_t data[528] = {0};
    setup(true);
    ZfHost* h = zf_host_alloc(&storage, &keys, false);
    assert(!zf_host_command(h, 0x50, 0, data) && model.stops == 0);
    assert(zf_host_command(h, 0x01, 0, data) == model.config && model.stops == 1);
    assert(zf_host_command(h, 0x50, 0, data) == 1 && model.stops == 1);
    assert(!model.init_calls && !model.ext_reads && !zf_host_recover(h, "absent"));
    assert(!zf_host_command(h, 0x22, 0, data));
    assert(!zf_host_command(h, 0x20, 0, data));
    assert(!zf_host_command(h, 0x50, 0, data) && model.stops == 1);
    /* J-Runner OpenSerial + getFlashConfigEmmc, then a bounded transfer. */
    assert(!zf_host_command(h, 0x21, 0, data));
    assert(zf_host_command(h, 0x01, 0, data) == model.config);
    assert(zf_host_command(h, 0x50, 0, data) == 1 && !model.init_calls && !model.ext_reads);
    for(unsigned cmd = 0x51; cmd <= 0x54; ++cmd) assert(!zf_host_command(h, cmd, 0, data));
    assert(!zf_host_command(h, 0x55, model.capacity - 1, data));
    assert(zf_host_command(h, 0x55, model.capacity, data));
    assert(model.init_calls == 1 && model.ext_reads == 1);
    assert(!zf_host_command(h, 0x21, 0, data));
    model.init_fail = true;
    assert(zf_host_command(h, 0x51, 0, data) == 0x8000);
    assert(zf_host_command(h, 0x55, 0, data) && model.reads == 1);
    model.init_fail = false;
    assert(!zf_host_command(h, 0x55, 0, data) && model.ext_reads == 2);
    zf_host_free(h);
    setup(false); h = start(true);
    assert(!zf_host_command(h, 0x50, 0, data));
    assert(zf_host_command(h, 0x51, 0, data) && !model.init_calls);
    assert(!zf_host_command(h, 3, 0, data));
    model.config = 0x23010;
    assert(!zf_host_command(h, 0x21, 0, data));
    assert(zf_host_command(h, 3, 1, data) && model.writes == 1 && model.erases == 1);
    zf_host_free(h);
    puts("Fresh detect, J-Runner eMMC setup (1 init, 1 EXT_CSD), retry, range and changed-config undo checks passed");
}

static void image_tests(void) {
    uint8_t data[528];
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        setup(emmc);
        unsigned sector = emmc ? 512 : 528;
        unsigned read = emmc ? 0x55 : 2;
        unsigned begin = emmc ? ZfReadEmmcBegin : ZfReadNandBegin;
        unsigned range = emmc ? ZfCheckEmmcRange : ZfCheckNandRange;
        strcpy(images[0].name, "source");
        images[0].length = 3 * sector;
        for(unsigned i = 0; i < 3; ++i) memset(images[0].bytes + i * sector, i + 1, sector);
        File file = {0};
        assert(storage_file_open(&file, "source", FSAM_READ, FSOM_OPEN_EXISTING));
        ZfHost* h = zf_host_alloc(&storage, &keys, true);
        assert(!zf_host_bind_image(h, &file, model.config, 3, sector));
        zf_host_free(h);
        h = start(false);
        assert(!zf_host_bind_image(h, &file, model.config, 3, sector));
        zf_host_free(h);

        model.offline = true; /* All hardware mocks now assert, including cleanup. */
        for(unsigned i = 1; i < 5; ++i) {
            h = zf_host_alloc(&storage, &keys, false);
            model.bad_size = i == 4;
            assert(!zf_host_bind_image(h, i == 0 ? NULL : &file, model.config,
                                      i == 1 ? 4 : i == 2 ? UINT32_MAX : 3, i == 3 ? 513 : sector));
            assert(zf_host_command(h, read, 0, data));
            zf_host_free(h);
        }
        model.bad_size = false;
        file.error = 0;
        file.offset = sector; /* The caller could have probed the image before binding. */
        h = zf_host_alloc(&storage, &keys, false);
        assert(zf_host_bind_image(h, &file, model.config, 3, sector));
        assert(!zf_host_bind_image(h, &file, model.config, 3, sector));
        ZfTuneResult tune;
        assert(!zf_host_tune(h, ZfTransportSafe, &tune) && !zf_host_recover(h, "source"));
        unsigned controls[] = {0x20, 0x21, 0x22, 0x23, 0x27, 0x102};
        for(unsigned i = 0; i < COUNT_OF(controls); ++i)
            assert(!zf_host_command(h, controls[i], 1, NULL));
        assert(zf_host_command(h, 1, 0, data) == model.config);
        assert(zf_host_command(h, 0x50, 0, data) == emmc);
        unsigned denied[] = {3, 5, 6, 0x24, 0x25, 0x26, 0x51, 0x52, 0x53, 0x54, 0x57, 0x58,
                             emmc ? 2 : 0x55, emmc ? ZfReadNandBegin : ZfReadEmmcBegin,
                             emmc ? ZfCheckNandRange : ZfCheckEmmcRange};
        for(unsigned i = 0; i < COUNT_OF(denied); ++i)
            assert(zf_host_command(h, denied[i], 1, data) == ZfProtocolError);
        assert(!zf_host_command(h, range, 3, data));
        assert(zf_host_command(h, range, 4, data) && zf_host_command(h, begin, UINT32_MAX, data));
        assert(zf_host_command(h, read, 3, data) && !model.sd_reads);
        assert(!zf_host_command(h, read, 2, data) && !memcmp(data, images[0].bytes + 2 * sector, sector));
        assert(!zf_host_command(h, begin, 0, NULL) && zf_host_command(h, ZfReadNext, 0, data));
        for(unsigned pass = 0; pass < 2; ++pass) {
            assert(!zf_host_command(h, begin, 3, NULL));
            for(unsigned i = 0; i < 3; ++i) {
                assert(!zf_host_command(h, ZfReadNext, 0, data));
                assert(!memcmp(data, images[0].bytes + i * sector, sector));
            }
            assert(zf_host_command(h, ZfReadNext, 0, data));
            assert(!zf_host_command(h, ZfReadEnd, 0, NULL));
        }
        assert(model.sd_seeks == 3 && model.sd_read_bytes == 7 * sector);
        assert(!zf_host_command(h, begin, 2, NULL) && !zf_host_command(h, ZfReadNext, 0, data));
        assert(!zf_host_command(h, ZfReadEnd, 0, NULL) && zf_host_command(h, ZfReadNext, 0, data));
        assert(!zf_host_error(h));
        zf_host_free(h);

        for(unsigned i = 0; i < 8; ++i) {
            h = zf_host_alloc(&storage, &keys, false);
            file.error = 0;
            assert(zf_host_bind_image(h, &file, model.config, 3, sector));
            model.bad_seek = i % 4 == 0;
            model.short_read = i % 4 == 1;
            model.bad_read = i % 4 == 2;
            model.cancel_read = i % 4 == 3;
            assert(!zf_host_command(h, begin, 2, NULL));
            uint8_t frames[2 * ZfImageFrameMax];
            unsigned start_reads = model.sd_reads;
            assert(zf_host_image_frames(h, frames, sizeof frames, 3));
            assert(zf_host_image_frames(h, frames, 1, 2));
            assert(model.sd_reads == start_reads);
            if(i < 4) assert(zf_host_command(h, ZfReadNext, 0, data));
            else assert(zf_host_image_frames(h, frames, sizeof frames, 2));
            assert(i % 4 == 3 ? zf_host_cancelled(h) : zf_host_error(h) != NULL);
            unsigned reads = model.sd_reads;
            assert(zf_host_command(h, read, 0, data) && model.sd_reads == reads);
            assert(!zf_host_command(h, ZfReadEnd, 0, NULL));
            zf_host_free(h);
        }
        assert(!model.sd_writes && !model.create_attempts && storage_file_close(&file));
    }
    puts("Offline image reads passed: bounds, repeated streams, cancellation, SD faults and no hardware");
}

#include "recovery_integrity.inc"

int main(void) {
    recovery_integrity_tests();
    if(CurrentHost) image_tests();
    if(CurrentHost) detection_tests();
    read_stream_tests();
    if(CurrentHost) journal_name_tests();
    uint8_t data[528]; memset(data, 0x55, sizeof(data));
    setup(false); ZfHost* h = start(false);
    assert(zf_host_command(h, 3, 0, data) && !model.erases && !model.writes && !model.sd_writes);
    assert(zf_host_command(h, 5, 0, data)); zf_host_free(h);
    setup(false); uint8_t original[64][528]; memcpy(original, model.flash, sizeof(original));
    h = start(true);
    assert(!zf_host_command(h, 3, 0, data));
    assert(model.erases == 1 && model.writes == 1 && !memcmp(model.flash[0], data, 528));
    assert(model.reads == 3 * 32 + 1 + 4); /* Snapshot, witness, erased-block check, page verify. */
    size_t snapshot = images[0].length;
    assert(snapshot == 24 + 4 + 32 * 528 + 32);
    assert(!zf_host_command(h, 3, 1, data) && images[0].length == snapshot);
    assert(model.reads == 3 * 32 + 2 + 4); /* Existing snapshot is reused within the block. */
    assert(!zf_host_command(h, 5, 35, data) && model.erases == 2);
    char path[64]; snprintf(path, sizeof(path), "%s", zf_host_journal(h)); zf_host_free(h);
    assert(recover(path) && !memcmp(original, model.flash, sizeof(original)));
    assert(images[0].length == 24 + 2 * (4 + 32 * 528 + 32));
    unsigned erases = model.erases, writes = model.writes;
    images[0].bytes[30] ^= 1;
    assert(!recover(path) && model.erases == erases && model.writes == writes);
    images[0].bytes[30] ^= 1;
    images[0].bytes[images[0].length - 1] ^= 1;
    assert(!recover(path) && model.erases == erases && model.writes == writes);
    images[0].bytes[images[0].length - 1] ^= 1;
    model.config ^= 1;
    assert(!recover(path) && model.erases == erases); model.config ^= 1;
    /* Every committed record is required, including a missing whole record. */
    size_t complete_length = images[0].length;
    images[0].length--;
    assert(!recover(path) && model.erases == erases);
    images[0].length = complete_length - (4 + 32 * 528 + 32);
    assert(!recover(path) && model.erases == erases);
    images[0].length = complete_length;
    images[0].bytes[images[0].length++] = 0;
    assert(!recover(path) && model.erases == erases);
    images[0].length = complete_length;
    setup(true); uint8_t saved[528]; memcpy(saved, model.flash[0], 528); h = start(true);
    assert(!zf_host_command(h, 0x57, 0x18000, data));
    memset(data, 0xaa, 512); assert(!zf_host_command(h, 0x57, 0x18000, data));
    assert(!model.erases && images[0].length == 24 + 2 * (4 + 512 + 32));
    assert(model.sd_writes == 6); /* Header + two complete undo records, not seven small writes. */
    assert(model.reads == 6); /* Three reads per eMMC overwrite, even for a repeated sector. */
    assert(model.sd_reads == (baseline_host ? 6u : 2u) + HeaderReads + 5 &&
           model.sd_read_bytes == 2 * (4 + 512 + 32) + 24u * HeaderReads + 2 * (32 + 256) + 128);
    assert(zf_host_command(h, 0x57, 0x18002, data));
    snprintf(path, sizeof(path), "%s", zf_host_journal(h)); zf_host_free(h);
    assert(recover(path) && !memcmp(saved, model.flash[0], 512));
    /* Fail every write involved in publishing the first NAND snapshot. */
    for(int fail = 0; fail < 7; ++fail) {
        setup(false); h = start(true); model.write_fail = fail;
        assert(zf_host_command(h, 3, 0, data));
        assert(!model.writes && !model.erases && zf_host_error(h));
        model.write_fail = -1;
        assert(zf_host_command(h, 3, 0, data) && !model.erases); zf_host_free(h);
    }
    for(int fail = 0; fail < 2; ++fail) {
        setup(false); h = start(true); model.sync_fail = fail;
        assert(zf_host_command(h, 5, 0, data) && !model.erases); zf_host_free(h);
    }
    for(int fail = 0; fail < 6; ++fail) {
        setup(false); h = start(true); model.read_fail = fail;
        assert(zf_host_command(h, 3, 0, data) && !model.erases && !model.writes);
        zf_host_free(h);
    }
    for(int fail = 0; fail < (baseline_host ? 3 : 1); ++fail) {
        setup(true); h = start(true); model.read_fail = fail;
        assert(zf_host_command(h, 0x57, 0, data) && !model.writes); zf_host_free(h);
    }
    /* Footer corruption is found after the complete matching witness, before erase. */
    setup(false); h = start(true); model.corrupt_footer = true;
    assert(zf_host_command(h, 3, 0, data) && model.reads == 64 && !model.erases && !model.writes);
    zf_host_free(h);
    setup(false); h = start(true); model.cancel_at = 64;
    assert(zf_host_command(h, 3, 0, data) && !model.erases && !model.writes); zf_host_free(h);
    setup(true); h = start(true); model.cancel_at = 2;
    assert(zf_host_command(h, 0x57, 0, data) && !model.writes); zf_host_free(h);
    /* Worker cancellation at the last witness, erased-block check, and final page verify. */
    const unsigned checkpoints[] = {64, 100, 101};
    for(unsigned i = 0; i < COUNT_OF(checkpoints); ++i) {
        setup(false); memcpy(original, model.flash, sizeof(original)); h = start(true);
        unsigned checkpoint = checkpoints[i];
        zf_host_set_cancel_check(h, cancel_after_reads, &checkpoint);
        assert(zf_host_command(h, 3, 0, data));
        assert(model.erases == (i > 0) && model.writes == (i > 1));
        assert(model.reads == checkpoint && zf_host_error(h));
        snprintf(path, sizeof(path), "%s", zf_host_journal(h));
        zf_host_set_cancel_check(h, NULL, NULL); zf_host_free(h);
        if(i) assert(recover(path) && !memcmp(original, model.flash, sizeof(original)));
        else assert(!recover(path) && !model.erases && !model.writes);
    }
    for(unsigned case_index = 0; case_index < 2; ++case_index) {
        unsigned checkpoint = case_index ? 3 : 2;
        setup(true); memcpy(saved, model.flash[0], sizeof(saved)); h = start(true);
        zf_host_set_cancel_check(h, cancel_after_reads, &checkpoint);
        assert(zf_host_command(h, 0x57, 0, data) && model.writes == case_index);
        snprintf(path, sizeof(path), "%s", zf_host_journal(h));
        zf_host_set_cancel_check(h, NULL, NULL); zf_host_free(h);
        if(case_index) assert(recover(path) && !memcmp(saved, model.flash[0], 512));
        else assert(!recover(path) && !model.writes);
    }
    setup(false); h = start(true); model.mismatch_at = 33;
    assert(zf_host_command(h, 3, 0, data) && !model.erases); zf_host_free(h);
    setup(false); memcpy(original, model.flash, sizeof(original)); h = start(true); model.program_fail = true;
    assert(zf_host_command(h, 3, 0, data) && model.erases == 1);
    snprintf(path, sizeof(path), "%s", zf_host_journal(h)); zf_host_free(h);
    model.program_fail = false; assert(recover(path) && !memcmp(original, model.flash, sizeof(original)));
    setup(false); h = start(true); model.verify_fail = true;
    assert(zf_host_command(h, 3, 0, data) && zf_host_error(h)); zf_host_free(h);
    setup(false); h = start(true); keys.cancelled = true;
    assert(zf_host_command(h, 3, 0, data) && !model.erases && !model.sd_writes); zf_host_free(h);
    setup(false); h = start(true);
    assert(zf_host_command(h, ZfCheckNandRange, 32769, data));
    assert(zf_host_command(h, ZfCheckEmmcRange, 1, data));
    assert(!zf_host_command(h, 0x20, 0, data));
    assert(!zf_host_command(h, 0x102, 0, data));
    assert(zf_host_command(h, 1, 0, data) == model.config);
    assert(!zf_host_command(h, 0x22, 0, data));
    assert(zf_host_command(h, 1, 0, data) == 0); zf_host_free(h);
    const uint32_t configs[][2] = {
        {0x1198010, 32768}, {0x1198030, 131072}, {0x43000, 32768},
        {0x23010, 32768}, {0x43010, 131072}, {0x8a3020, 524288},
        {0xaa3020, 1048576}, {0x8a3030, 524288},
    };
    for(unsigned i = 0; i < COUNT_OF(configs); ++i) {
        setup(false); model.config = configs[i][0]; model.capacity = configs[i][1]; h = start(false);
        assert(!zf_host_command(h, ZfCheckNandRange, configs[i][1], data));
        assert(zf_host_command(h, ZfCheckNandRange, configs[i][1] + 1, data));
        zf_host_free(h);
    }
    setup(false); model.config = 0x23000; h = start(false);
    assert(zf_host_command(h, ZfCheckNandRange, 1, data)); zf_host_free(h);
    for(int fail = 0; fail < 2; ++fail) {
        setup(true); h = start(true); model.write_fail = fail;
        assert(zf_host_command(h, 0x57, 0, data) && !model.writes); zf_host_free(h);
    }
    ZfTuneResult result;
    setup(false); model.max_good = 8000000; h = zf_host_alloc(&storage, &keys, false);
    assert(zf_host_tune(h, ZfTransportSpi1, &result));
    assert(!result.emmc && result.clock_hz == 8000000 && !result.fallback && result.bytes_per_second > result.baseline_bytes_per_second);
    assert(!model.writes && !model.erases && !model.sd_writes && zf_transport_ready());
    zf_host_free(h); assert(zf_transport_rate() == 8000000);
    h = zf_host_alloc(&storage, &keys, false);
    assert(zf_host_tune_below(h, ZfTransportSpi1, &result, 8000000, model.config));
    assert(result.clock_hz == 4000000 && !result.diagnosis && !model.writes && !model.erases);
    zf_host_free(h);
    h = zf_host_alloc(&storage, &keys, false);
    assert(!zf_host_tune_below(h, ZfTransportSpi1, &result, 4000000, 0x23010));
    assert(strstr(result.diagnosis, "changed") && !zf_transport_ready());
    zf_host_free(h);
    setup(false); model.config = 0; h = zf_host_alloc(&storage, &keys, false);
    assert(!zf_host_tune(h, ZfTransportSpi1, &result) && strstr(result.diagnosis, "No flash"));
    zf_host_free(h);
    /* Every clock reads cleanly, but the highest clocks move less data. */
    setup(false); model.slow_above = 4000000; h = zf_host_alloc(&storage, &keys, false);
    assert(zf_host_tune(h, ZfTransportSpi1, &result) && result.clock_hz == 4000000);
    assert(model.reads == 16 * 9 && !model.writes && !model.erases && !model.sd_writes);
    zf_host_free(h);
    setup(false); model.slow_above = 1; h = zf_host_alloc(&storage, &keys, false);
    assert(zf_host_tune(h, ZfTransportFastGpio, &result) && result.fallback);
    assert(result.bytes_per_second == result.baseline_bytes_per_second);
    zf_host_free(h);
    setup(false); model.cancel_at = 16 * 6; h = zf_host_alloc(&storage, &keys, false);
    assert(!zf_host_tune(h, ZfTransportFastGpio, &result) && !zf_transport_ready());
    assert(!model.writes && !model.erases);
    zf_host_free(h);
    setup(true); h = zf_host_alloc(&storage, &keys, false);
    assert(zf_host_tune(h, ZfTransportSpi1, &result) && result.emmc && result.clock_hz == 32000000);
    zf_host_free(h);
    setup(false); model.max_good = 0; h = zf_host_alloc(&storage, &keys, false);
    assert(zf_host_tune(h, ZfTransportFastGpio, &result) && result.fallback && result.clock_hz == 250000);
    zf_host_free(h);
    setup(false); model.mismatch_at = 1; h = zf_host_alloc(&storage, &keys, false);
    assert(!zf_host_tune(h, ZfTransportFastGpio, &result) && !zf_transport_ready()); zf_host_free(h);
    assert(strstr(result.diagnosis, "disagree"));
    setup(false); keys.cancelled = true; h = zf_host_alloc(&storage, &keys, false);
    assert(!zf_host_tune(h, ZfTransportFastGpio, &result) && !zf_transport_ready()); zf_host_free(h);
    setup(false); h = start(true); zf_transport_select(ZfTransportFastGpio);
    assert(zf_host_command(h, 3, 0, data) && !model.writes && !model.sd_writes); zf_host_free(h);
    const uint32_t write_geometries[][2] = {
        {0x1198010, 32}, {0x8a3020, 256}, {0x8a3030, 512},
    };
    for(unsigned i = 0; i < COUNT_OF(write_geometries); ++i) {
        setup(false); model.config = write_geometries[i][0];
        model.erase_pages = write_geometries[i][1]; model.capacity = 524288;
        h = start(true);
        assert(!zf_host_command(h, 3, 0, data));
        assert(model.reads == 3 * model.erase_pages + 5 && model.writes == 1 && model.erases == 1);
        assert(model.sd_writes == model.erase_pages / 8 + 5);
        assert(model.sd_reads == model.erase_pages / 8 + 5 + HeaderReads);
        assert(model.sd_read_bytes == 4 + model.erase_pages * 528 + 32 + 24u * HeaderReads + 32 + 128 + 256);
        printf("RAM staging: %u pages/block, %u SD writes (including header), %u SD reads\n",
               model.erase_pages, model.sd_writes, model.sd_reads);
        /* 48,568 us is independently measured by the actual default GPIO edge suite.
           This lower bound excludes GPIO CPU work, SD, hashing, erase and programming. */
        uint64_t read_us = (uint64_t)model.reads * 48568;
        printf("First NAND write: %u pages/block, %u console reads, %llu us safe-GPIO read-delay floor\n",
               model.erase_pages, model.reads, (unsigned long long)read_us);
        if(model.erase_pages > 32) assert(read_us > 5000000);
        assert(images[0].length == 24 + 4 + model.erase_pages * 528 + 32);
        zf_host_free(h);
    }
    puts("ZeroFlasher360 host tests passed: NAND auto-erase, eMMC beyond 48MiB, reverse recovery, corrupt/torn logs, SD faults, read/write faults, cancellation and write-timeout accounting");
    return 0;
}
