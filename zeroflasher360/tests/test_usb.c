/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_host.h"
#include "../zf_protocol.h"
#include <furi_hal.h>
#include <furi_hal_usb_cdc.h>
#include <cli/cli_vcp.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <stdlib.h>
#ifdef ZF_USB_ALLOC_MOCK
#undef calloc
#endif
#include "../../tests/optional_alloc_mock.c"

struct ZfHost { bool writable, cancelled; bool (*cancel_check)(void*); void* cancel_context; };
static struct {
    uint8_t input[2048], output[32 * 532 + 8];
    size_t length, consumed, sent, expected, expected_packets;
    uint8_t* rx_spill;
    uint8_t rx_prefix[3];
    size_t direct_bytes;
    CdcCallbacks* callbacks;
    void* context;
    FuriHalUsbInterface* config;
    _Atomic uint32_t tick;
    atomic_bool backend_finished;
    uint32_t send_ticks[512], command_delay, command_error, job_start, break_at, back_at;
    size_t send_sizes[512];
    unsigned worker_allocated, worker_freed, commits;
    bool job_pending, job_started, ignore_abort, hold_tx, backend_waiting, worker_waiting_space;
    bool stream_mode, stream_emmc, stream_cleanup_error, tx_pending, image_bound;
    atomic_bool stream_ended;
    atomic_uint stream_nexts, stream_ends;
    uint32_t stream_count, stream_error_at, tx_delay, tx_started, stream_starts[32];
    uint8_t* tx_pointer;
    unsigned batches;
    uint8_t tx_snapshot[64];
    uint16_t tx_size;
    unsigned overlap, hold_after, irq_submits, irq_completions, tx_notifications, irq_drop_after;
    unsigned irq_back_after, last_notify_sends, max_run_packets;
    uint32_t time_scale, wake_delay;
    bool reply_mode, fail_pool_alloc, idle_reconnect;
    void* pool;
    size_t pool_size;
    size_t free_heap;
    unsigned pool_attempts, pool_allocations, reply_reads;
    ZfHost* host;
    FuriMessageQueue* keys;
    unsigned receives, sends, zlp, allocated, freed, restores, restarted, writes, cli_disabled, cli_enabled;
    bool locked, fail_setup, fail_restore, disconnect, reconnect, disconnected, dtr_drop;
    uint32_t idle_delay;
    bool idle_dtr;
} model;
static struct usb_device_descriptor normal_descriptor = {0x0483, 0x5740};
FuriHalUsbInterface usb_cdc_single = {&normal_descriptor};
static CliVcp cli;

void* zf_usb_test_calloc(size_t count, size_t size) {
    assert(!model.cli_disabled && !model.pool_allocations && model.worker_allocated == 1);
    ++model.pool_attempts;
    if(model.fail_pool_alloc) return NULL;
    model.pool = calloc(count, size);
    model.pool_size = count * size;
    model.pool_allocations += model.pool != NULL;
    return model.pool;
}

#include "usb_thread_mock.inc"
uint32_t furi_get_tick(void) { assert(mock_thread_id != 3); return model.tick; }
uint32_t furi_ms_to_ticks(uint32_t ms) { assert(mock_thread_id != 3); return ms * model.time_scale; }
void furi_delay_ms(uint32_t ms) { assert(mock_thread_id == 1); model.tick += ms * model.time_scale; }
void* furi_record_open(const char* name) { assert(!strcmp(name, RECORD_CLI_VCP)); return &cli; }
void furi_record_close(const char* name) { assert(!strcmp(name, RECORD_CLI_VCP)); }
size_t memmgr_get_free_heap(void) { assert(nand_optional_mock.state == 1); return model.free_heap; }
void cli_vcp_disable(CliVcp* c) {
    assert(c == &cli && model.worker_allocated == 1);
#ifdef ZF_USB_ALLOC_MOCK
    assert(model.pool_allocations == 1);
#endif
    ++model.cli_disabled;
}
void cli_vcp_enable(CliVcp* c) { assert(c == &cli); ++model.cli_enabled; }
FuriHalUsbInterface* furi_hal_usb_get_config(void) { return model.config; }
bool furi_hal_usb_is_locked(void) { return model.locked; }
bool furi_hal_usb_set_config(FuriHalUsbInterface* config, void* ctx) {
    assert(!ctx);
    if(config != &usb_cdc_single) {
        assert(config->dev_descr->idVendor == 0x600d && config->dev_descr->idProduct == 0x7001);
        if(model.fail_setup) return false;
    } else {
        if(model.tx_pending) assert(!memcmp(model.tx_pointer, model.tx_snapshot, model.tx_size));
        if(model.fail_restore) return false;
        ++model.restores;
    }
    model.config = config; return true;
}
void furi_hal_cdc_set_callbacks(uint8_t port, CdcCallbacks* cb, void* ctx) {
    assert(port == 0);
    model.callbacks = cb; model.context = ctx;
    if(cb) {
        cb->state_callback(ctx, CdcStateConnected);
        cb->ctrl_line_callback(ctx, CdcCtrlLineDTR);
        if(model.idle_reconnect) {
            cb->state_callback(ctx, CdcStateDisconnected);
            cb->state_callback(ctx, CdcStateConnected);
        }
    }
}
int32_t furi_hal_cdc_receive(uint8_t port, uint8_t* data, uint16_t capacity) {
    assert(port == 0 && capacity == 64);
    if(model.idle_dtr && model.tick>=10) {
        model.idle_dtr=false;
        model.callbacks->ctrl_line_callback(model.context,CdcCtrlLineNone);
        return 0;
    }
    if(model.tick<model.idle_delay)return 0;
    ++model.receives;
    if(model.disconnect && model.receives == 2) {
        if(model.dtr_drop) model.callbacks->ctrl_line_callback(model.context, CdcCtrlLineNone);
        else model.callbacks->state_callback(model.context, CdcStateDisconnected);
        model.disconnected = true;
        if(model.reconnect) model.callbacks->state_callback(model.context, CdcStateConnected);
        model.consumed = model.length;
        return 0;
    }
    /* The first receive is always a five-byte command header via the spill buffer. */
    if(model.receives == 1) model.rx_spill = data;
    if(model.receives <= sizeof(model.rx_prefix)) capacity = model.rx_prefix[model.receives - 1];
    size_t size = model.length - model.consumed;
    if(size > capacity) size = capacity;
    if(data != model.rx_spill) model.direct_bytes += size;
    memcpy(data, model.input + model.consumed, size); model.consumed += size; return size;
}
void furi_hal_cdc_send(uint8_t port, uint8_t* data, uint16_t size) {
    assert(port == 0 && (mock_thread_id == 1 || mock_thread_id == 3) && size <= 64 &&
           model.sent + size <= sizeof(model.output));
    model.irq_submits += mock_thread_id == 3;
    assert(model.sends < 512);
    model.send_ticks[model.sends] = model.tick; model.send_sizes[model.sends] = size;
    if(!model.stream_mode && model.job_started && size && (model.sent + size) % 4 == 0 && !data[size - 1])
        assert(atomic_load(&model.backend_finished)); /* Never announce success before verification. */
    memcpy(model.output + model.sent, data, size); model.sent += size;
    ++model.sends; if(!size) ++model.zlp;
    if(model.hold_after && model.sends >= model.hold_after) model.hold_tx = true;
    {
        assert(!model.tx_pending);
        model.tx_pending = true; model.tx_pointer = data; model.tx_size = size;
        model.tx_started = model.tick;
        memcpy(model.tx_snapshot, data, size);
        if(model.stream_mode && atomic_load(&model.stream_nexts) > model.sent / 516 + 1) ++model.overlap;
    }
}
ZfHost* zf_host_alloc(Storage* s, FuriMessageQueue* q, bool writable) {
    (void)s; ++model.allocated; ZfHost* h = calloc(1, sizeof(*h)); h->writable = writable;
    model.host = h; model.keys = q; return h;
}
bool zf_host_bind_image(ZfHost* h, File* file, uint32_t config, uint32_t pages, uint32_t sector) {
    assert(h && !h->writable && !model.cli_disabled && !model.image_bound);
    (void)file; /* Capture supplies geometry with no template file. */
    assert((config == 0x23010 && sector == 528) || (config == 0xc0462002 && sector == 512));
    model.image_bound = pages == 32768 || pages == 2;
    return model.image_bound;
}
void zf_host_free(ZfHost* h) { assert(!model.job_pending); ++model.freed; free(h); }
void zf_host_set_cancel_check(ZfHost* h, bool (*check)(void*), void* context) {
    h->cancel_check = check; h->cancel_context = context;
}
bool zf_host_cancelled(ZfHost* h) {
    if(h->cancel_check && h->cancel_check(h->cancel_context)) return true;
    if(mock_thread_id == 2) return false;
    InputKey key;
    while(furi_message_queue_get(model.keys, &key, 0) == FuriStatusOk)
        if(key == InputKeyBack) h->cancelled = true;
    return h->cancelled || (model.expected && model.sent >= model.expected && model.sends >= model.expected_packets && !model.tx_pending) ||
           (model.disconnected && model.restarted);
}
const char* zf_host_error(ZfHost* h) { (void)h; return NULL; }
const char* zf_host_journal(ZfHost* h) {
    assert(h == model.host);
    return model.commits ? "/ext/apps_data/zeroflasher360/mini_usb_0003.undo" : "";
}
uint32_t zf_host_command(void* ctx, unsigned cmd, uint32_t arg, uint8_t data[528]) {
    ZfHost* h = ctx;
    if(cmd == 0x22) { assert(!model.job_pending); ++model.restarted; }
    if(cmd == ZfReadNandBegin || cmd == ZfReadEmmcBegin) {
        assert(mock_thread_id == 2 && model.stream_mode);
        model.stream_count = arg; model.stream_emmc = cmd == ZfReadEmmcBegin;
        return 0;
    }
    if(cmd == ZfReadNext) {
        assert(mock_thread_id == 2 && !atomic_load(&model.stream_ended));
        unsigned page = atomic_fetch_add(&model.stream_nexts, 1);
        assert(page < model.stream_count && page < 32);
        model.stream_starts[page] = model.tick;
        if(mock_backend_wait()) return ZfProtocolError;
        if(page + 1 == model.stream_error_at ||
           (page + 1 == model.stream_count && model.stream_cleanup_error)) return ZfProtocolError;
        for(unsigned i = 0; i < (model.stream_emmc ? 512U : 528U); ++i) data[i] = (uint8_t)(i ^ page);
        return 0;
    }
    if(cmd == ZfReadEnd) {
        assert(mock_thread_id == 2);
        atomic_fetch_add(&model.stream_ends, 1);
        atomic_store(&model.stream_ended, true);
        return model.stream_cleanup_error ? ZfProtocolError : 0;
    }
    if(cmd == 3 || cmd == 0x57 || cmd == 5) {
        assert(h->writable); ++model.writes;
        if(mock_thread_id == 2) {
            if(mock_backend_wait()) return 0x8000;
            if(model.command_error) return model.command_error;
            ++model.commits;
        }
        if(cmd != 5) for(unsigned i = 0; i < (cmd == 3 ? 528U : 512U); ++i)
            assert(data[i] == (uint8_t)(i ^ arg));
    }
    if(cmd == 2 || cmd == 0x55 || cmd == 0x54) {
        ++model.reply_reads;
        if(model.reply_mode) {
            model.job_start = model.tick;
            model.tick += model.command_delay;
        }
        for(unsigned i = 0; i < (cmd == 2 ? 528U : 512U); ++i) data[i] = (uint8_t)(i ^ arg);
    }
    return 0;
}
uint32_t zf_host_image_frames(ZfHost* host, uint8_t* frames, size_t space, unsigned count) {
    assert(model.image_bound && host == model.host && mock_thread_id == 2);
    unsigned size = model.stream_emmc ? 516 : 532;
    assert(count && count <= ZfImageBatchMax && space >= count * size);
    unsigned first = atomic_fetch_add(&model.stream_nexts, count);
    assert(first + count <= model.stream_count);
    ++model.batches;
    if(mock_backend_wait() || (model.stream_error_at && first + count >= model.stream_error_at))
        return ZfProtocolError;
    for(unsigned i = 0; i < count; i++, frames += size) {
        memset(frames, 0, 4);
        for(unsigned j = 4; j < size; ++j) frames[j] = (uint8_t)((j - 4) ^ (first + i));
    }
    return 0;
}
static void reset(void) {
    memset(&model, 0, sizeof(model)); model.config = &usb_cdc_single; model.time_scale = 1;
    model.free_heap = 65536;
    memset(model.rx_prefix, 64, sizeof(model.rx_prefix));
}
static void clean(void) {
    assert(model.allocated == model.freed && model.config == &usb_cdc_single);
    assert(!model.callbacks && !model.context && model.cli_enabled == model.cli_disabled);
    assert(model.worker_allocated == model.worker_freed && !model.job_pending);
}
static unsigned captured;
uint16_t storage_file_write(File* f, const void* data, uint16_t size) {
    assert(f && (size == 528 || size == 512));
    for(unsigned i=0; i<size; ++i) assert(((const uint8_t*)data)[i] == (uint8_t)(i ^ captured));
    ++captured;
    return size;
}
int storage_file_get_error(File* f) { assert(f); return 0; }

static void request(unsigned cmd, uint32_t argument) {
    size_t offset = model.length;
    size_t payload = cmd == 3 ? 528 : cmd == 0x57 ? 512 : 0;
    assert(offset + 5 + payload <= sizeof(model.input));
    model.input[offset] = cmd;
    for(unsigned i = 0; i < 4; ++i) model.input[offset + 1 + i] = argument >> (8 * i);
    for(size_t i = 0; i < payload; ++i) model.input[offset + 5 + i] = (uint8_t)(i ^ argument);
    model.length += 5 + payload;
}
static unsigned streamed;
static void observe(void* ctx, const char* stage, uint32_t done, uint32_t total, unsigned sector) {
    assert(ctx == &model && mock_thread_id == 1 && !strcmp(stage, "USB read"));
    assert(done <= total && (sector == 528 || sector == 512));
    streamed = done;
}

static void stream_tests(Storage* storage, FuriMessageQueue* keys) {
    const unsigned counts[] = {1, 2, 3, 15, 16, 17, 32};
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        for(unsigned slow = 0; slow < 2; ++slow) {
            for(unsigned test = 0; test < sizeof(counts) / sizeof(counts[0]); ++test) {
                unsigned count = counts[test];
                size_t payload = emmc ? 512 : 528, frame = payload + 4;
                reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, count);
                model.expected = count * frame; model.command_delay = slow ? 300 : 0;
                model.tx_delay = 20;
                streamed = 0;
                zf_usb_observe(observe, &model);
                assert(!zf_usb_run(storage, keys, false));
                zf_usb_observe(NULL, NULL);
                assert(streamed == count);
                assert(model.sent == count * frame && atomic_load(&model.stream_nexts) == count);
                assert(atomic_load(&model.stream_ends) == 1 && !model.tx_pending);
                for(unsigned page = 0; page < count; ++page) {
                    for(unsigned i = 0; i < 4; ++i) assert(!model.output[page * frame + i]);
                    for(unsigned i = 0; i < payload; ++i)
                        assert(model.output[page * frame + 4 + i] == (uint8_t)(i ^ page));
                }
                size_t bytes = count * frame;
                assert(model.sends == (slow ? count * 9 : (bytes + 63) / 64 + (bytes % 64 == 0)));
                assert(model.zlp == (!slow && bytes % 64 == 0));
                unsigned short_packets = 0;
                for(unsigned packet = 0; packet < model.sends; ++packet)
                    short_packets += model.send_sizes[packet] && model.send_sizes[packet] < 64;
                assert(short_packets == (slow ? count : bytes % 64 != 0));
                if(slow && count > 1) /* Tail leaves before the next flash page is ready. */
                    assert(model.send_ticks[8] + model.tx_delay < model.stream_starts[1] + model.command_delay);
                if(count == 32) printf("USB packet benchmark %s %s: %u packets, %u short, %u ZLP, %u virtual ms\n",
                    emmc ? "eMMC" : "NAND", slow ? "flash-bound" : "USB-bound",
                    model.sends, short_packets, model.zlp, (unsigned)model.tick);
                clean();
            }
        }
    }
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 3);
        size_t payload = emmc ? 512 : 528, frame = payload + 4;
        model.expected = 3 * frame; model.command_delay = 100; model.tx_delay = 20;
        assert(!zf_usb_run(storage, keys, false));
        assert(model.sent == 3 * frame && atomic_load(&model.stream_nexts) == 3);
        assert(atomic_load(&model.stream_ends) == 1 && !model.zlp && model.worker_allocated == 1);
        for(unsigned page = 0; page < 3; ++page) {
            for(unsigned i = 0; i < 4; ++i) assert(!model.output[page * frame + i]);
            for(unsigned i = 0; i < payload; ++i) assert(model.output[page * frame + 4 + i] == (uint8_t)(i ^ page));
        }
        /* The second flash read starts before the first page finishes USB TX. */
        assert(model.stream_starts[1] < model.send_ticks[8] + model.tx_delay);
        assert(model.tick < 840);
        printf("USB %s stream: 3 pages, %u virtual ms, sequential floor 840 ms\n", emmc ? "eMMC" : "NAND", (unsigned)model.tick);
        clean();
    }
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        const unsigned errors[] = {2, 16, 17};
        for(unsigned test = 0; test < sizeof(errors) / sizeof(errors[0]); ++test) {
            unsigned error = errors[test];
            size_t payload = emmc ? 512 : 528, frame = payload + 4;
            reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32); request(0, 0);
            model.stream_error_at = error; model.tx_delay = 20;
            assert(zf_usb_run(storage, keys, false));
            assert(model.sent == (error - 1) * frame + 4 && !model.tx_pending);
            assert(atomic_load(&model.stream_nexts) == error && atomic_load(&model.stream_ends) == 1);
            for(unsigned page = 0; page < error - 1; ++page) {
                for(unsigned i = 0; i < 4; ++i) assert(!model.output[page * frame + i]);
                for(unsigned i = 0; i < payload; ++i)
                    assert(model.output[page * frame + 4 + i] == (uint8_t)(i ^ page));
            }
            assert(!model.output[model.sent - 4] && model.output[model.sent - 3] == 0x80);
            assert(!model.output[model.sent - 2] && !model.output[model.sent - 1] && !model.restarted);
            clean();
        }
        /* Abort while CDC owns a joined tail/header packet, after the first eight packets. */
        reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
        model.tx_delay = 20; model.hold_after = 9; model.back_at = 200;
        assert(zf_usb_run(storage, keys, false));
        assert(model.sends == 9 && model.sent == 576 && model.tx_pending);
        assert(atomic_load(&model.stream_ends) == 1 && !model.restarted);
        model.tx_pending = false; clean();
    }
    reset(); model.stream_mode = true; request(4, 3); request(0, 0); request(3, 5);
    model.expected = 3 * 532 + 8;
    assert(!zf_usb_run(storage, keys, true));
    assert(model.output[3 * 532] == 5 && model.writes == 1 && model.commits == 1);
    assert(model.worker_allocated == 1 && atomic_load(&model.stream_ends) == 1); clean();

    reset(); model.stream_mode = true; request(0x56, 0); request(0, 0); model.expected = 4;
    assert(!zf_usb_run(storage, keys, false));
    assert(model.worker_allocated == 1 && !atomic_load(&model.stream_nexts)); clean();

    for(unsigned error = 0; error < 2; ++error) {
        reset(); model.stream_mode = true; request(0x56, 3); request(0, 0);
        model.stream_error_at = error ? 0 : 2; model.stream_cleanup_error = error;
        assert(zf_usb_run(storage, keys, false));
        assert(model.sent == (error ? 2 * 516U : 516U) + 4);
        assert(model.output[model.sent - 3] == 0x80 && !model.output[model.sent - 1]);
        assert(atomic_load(&model.stream_nexts) == (error ? 3U : 2U));
        assert(atomic_load(&model.stream_ends) == 1 && !model.restarted); clean();
    }
    for(unsigned variant = 0; variant < 4; ++variant) {
        reset(); model.stream_mode = true; request(4, 3); request(0, 0);
        model.command_delay = 1000; model.break_at = variant == 3 ? 0 : 250;
        model.back_at = variant == 3 ? 250 : 0;
        model.reconnect = variant == 1; model.dtr_drop = variant == 2;
        assert(zf_usb_run(storage, keys, false));
        assert(!model.sent && atomic_load(&model.stream_ends) == 1 && !model.restarted); clean();
    }
    reset(); model.stream_mode = true; request(0x56, 3); model.command_delay = 40000;
    assert(zf_usb_run(storage, keys, false));
    assert(!model.sent && atomic_load(&model.stream_ends) == 1 && model.tick >= 30000); clean();

    reset(); model.stream_mode = true; request(4, 3); model.hold_tx = true; model.back_at = 20;
    assert(zf_usb_run(storage, keys, false));
    assert(model.sent == 64 && atomic_load(&model.stream_ends) == 1 && model.tick < 1000);
    model.tx_pending = false; clean();

    reset(); model.stream_mode = true; request(0x56, 3); model.hold_tx = true;
    assert(zf_usb_run(storage, keys, false));
    assert(model.sent == 64 && atomic_load(&model.stream_nexts) <= 2);
    assert(atomic_load(&model.stream_ends) == 1);
    /* A successful restore detaches the endpoint before freeing the pool. */
    model.tx_pending = false; clean();
}

static void assert_stream_prefix(bool emmc) {
    size_t frame = (emmc ? 512 : 528) + 4;
    for(size_t offset = 0; offset < model.sent; ++offset) {
        size_t page = offset / frame, part = offset % frame;
        assert(model.output[offset] == (part < 4 ? 0 : (uint8_t)((part - 4) ^ page)));
    }
    assert(model.max_run_packets <= (model.image_bound ? 133u : 9u));
}

static void scheduling_tests(Storage* storage, FuriMessageQueue* keys) {
    const unsigned reads[] = {0, 550, 800, 1500}, wakes[] = {0, 40, 100};
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        for(unsigned read = 0; read < sizeof(reads) / sizeof(reads[0]); ++read) {
            for(unsigned wake = 0; wake < sizeof(wakes) / sizeof(wakes[0]); ++wake) {
                size_t payload = emmc ? 512 : 528, frame = payload + 4;
                reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
                model.time_scale = 1000; model.tx_delay = 64;
                model.command_delay = reads[read]; model.wake_delay = wakes[wake];
                model.expected = 32 * frame;
                assert(!zf_usb_run(storage, keys, false));
                assert(model.sent == 32 * frame && !model.tx_pending);
                assert(model.irq_completions == model.sends);
                assert(model.irq_submits + model.tx_notifications == model.sends);
                assert_stream_prefix(emmc);
                printf("USB scheduling %s read=%u us wake=%u us: packets=%u notify=%u irq=%u elapsed=%u us maxrun=%u\n",
                    emmc ? "eMMC" : "NAND", reads[read], wakes[wake], model.sends,
                    model.tx_notifications, model.irq_submits, (unsigned)model.tick, model.max_run_packets);
                clean();
            }
        }
        /* The first page has no joined head and remains bounded to 512 bytes. */
        reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
        model.time_scale = 1000; model.tx_delay = 64; model.back_at = 100;
        assert(zf_usb_run(storage, keys, false));
        assert(model.sent >= 128 && model.sent <= 512 && model.sent % 64 == 0);
        assert(atomic_load(&model.stream_ends) == 1 && !model.restarted);
        model.tx_pending = false; clean();
        const unsigned back_packets[] = {25, 121};
        for(unsigned test = 0; test < sizeof(back_packets) / sizeof(back_packets[0]); ++test) {
            reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
            model.time_scale = 1000; model.tx_delay = 64; model.irq_back_after = back_packets[test];
            assert(zf_usb_run(storage, keys, false));
            assert(model.sends >= back_packets[test] && model.sends <= back_packets[test] + 8);
            assert(model.sent == 64 * model.sends && !model.tx_pending);
            assert(atomic_load(&model.stream_ends) == 1 && !model.restarted);
            assert_stream_prefix(emmc); clean();
        }
        const unsigned boundaries[] = {3, 9, 10, 25, 26, 121, 122};
        for(unsigned test = 0; test < sizeof(boundaries) / sizeof(boundaries[0]); ++test) {
            for(unsigned drop = 0; drop < 3; ++drop) {
                reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
                model.tx_delay = 20; model.irq_drop_after = boundaries[test];
                model.reconnect = drop == 1; model.dtr_drop = drop == 2;
                assert(zf_usb_run(storage, keys, false));
                assert(model.sent == 64 * boundaries[test] && model.sends == boundaries[test] && !model.tx_pending);
                assert(atomic_load(&model.stream_ends) == 1 && !model.restarted);
                assert_stream_prefix(emmc); clean();
            }
        }
        const unsigned holds[] = {1, 9, 10};
        for(unsigned test = 0; test < sizeof(holds) / sizeof(holds[0]); ++test) {
            reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
            model.tx_delay = 20; model.hold_after = holds[test];
            model.fail_restore = true; model.back_at = 200;
            assert(zf_usb_run(storage, keys, false));
            assert(model.sent == 64 * holds[test] && model.tx_pending && !model.callbacks && !model.context);
            assert(!memcmp(model.tx_pointer, model.tx_snapshot, model.tx_size));
            assert(atomic_load(&model.stream_ends) == 1 && model.allocated == model.freed);
            FuriHalUsbInterface* retained = model.config;
            void* retained_pool = model.pool;
            model.fail_restore = false;
            assert(furi_hal_usb_set_config(&usb_cdc_single, NULL));
            model.tx_pending = false; free(retained_pool); free(retained); clean();
        }
    }
}

static void image_stream_tests(Storage* storage, FuriMessageQueue* keys, File* file) {
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        unsigned sector = emmc ? 512 : 528, config = emmc ? 0xc0462002 : 0x23010;
        for(unsigned batch = 1; batch <= ZfImageBatchMax; batch *= 2) {
            nand_optional_mock.max_block = 4096 + 512 + 2048 + 2 * batch * ZfImageFrameMax + 128;
            for(unsigned count = 31; count <= 32; ++count) {
                reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, count);
                model.expected = count * (sector + 4);
                model.time_scale = 1000; model.tx_delay = 64; model.wake_delay = 40;
                model.command_delay = 1500;
                assert(!zf_usb_image_run(storage, keys, file, config, 32768, sector));
                assert(model.sent == model.expected && model.batches == (count+batch-1)/batch);
                ZfImageTiming timing = zf_usb_image_timing();
                assert(timing.batch == batch && timing.wait_percent <= 100);
                if(batch == 1) assert(timing.wait_percent > 40);
                if(batch == 16) assert(timing.wait_percent < 20);
                assert_stream_prefix(emmc);
                assert(model.sends == model.expected / 64 + 1 && model.zlp == (count == 32));
                assert(!model.writes && !model.tx_pending && atomic_load(&model.stream_ends) == 1);
                if(count == 32)
                    printf("SD USB %s batch=%u reads=%u notifications=%u packets=%u\n",
                           emmc ? "eMMC" : "NAND", batch, model.batches, model.tx_notifications, model.sends);
                clean();
            }
            reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
            model.stream_error_at = batch + 1;
            assert(zf_usb_image_run(storage, keys, file, config, 32768, sector));
            assert(model.sent == batch * (sector + 4) + 4 && !model.tx_pending);
            assert(!zf_usb_image_timing().batch);
            assert(model.output[model.sent-3] == 0x80 && model.batches == 2);
            clean();
        }
        nand_optional_mock.max_block = 0;
        reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
        assert(zf_usb_image_run(storage, keys, file, config, 32768, sector));
        assert(!model.cli_disabled && !model.sent && !model.worker_allocated && !model.batches);
        clean(); nand_optional_mock_reset();
        /* Real fragmented heap: fewer than 10 KiB contiguous, plenty in total. */
        reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 3);
        model.expected = 3 * (sector + 4);
        nand_optional_mock.max_block = 9208; model.free_heap = 39408;
        assert(!zf_usb_image_run(storage, keys, file, config, 32768, sector));
        assert(zf_usb_image_timing().batch == 2 && model.batches == 2);
        clean(); nand_optional_mock_reset();
        reset(); model.free_heap = 11264;
        assert(zf_usb_image_run(storage, keys, file, config, 32768, sector));
        assert(!model.cli_disabled && !model.worker_allocated && !zf_usb_image_timing().batch);
        clean();
        reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
        model.time_scale = 1000; model.tx_delay = 64; model.irq_back_after = 71;
        assert(zf_usb_image_run(storage, keys, file, config, 32768, sector));
        assert(model.sends >= 71 && model.sends <= 133 && !model.tx_pending);
        assert(atomic_load(&model.stream_ends) == 1 && !model.restarted);
        assert_stream_prefix(emmc); clean();
        reset(); model.stream_mode = true; request(emmc ? 0x56 : 4, 32);
        model.irq_drop_after = 71; model.tx_delay = 1;
        const char* error = zf_usb_image_run(storage, keys, file, config, 32768, sector);
        assert(error && strstr(error, "USB disconnected"));
        assert(model.sent == 71*64 && !model.tx_pending && atomic_load(&model.stream_ends) == 1);
        assert_stream_prefix(emmc); clean();
    }
}
static void assert_reply_prefix(unsigned kind) {
    unsigned header = kind == 2 ? 0 : 4;
    size_t frame = kind == 0 ? 532 : kind == 1 ? 516 : 512;
    for(size_t offset = 0; offset < model.sent; ++offset) {
        size_t page = offset / frame, part = offset % frame;
        unsigned argument = kind == 2 ? 0 : page;
        assert(model.output[offset] == (part < header ? 0 : (uint8_t)((part - header) ^ argument)));
    }
}

static void reply_benchmarks(Storage* storage, FuriMessageQueue* keys) {
    const unsigned commands[] = {2, 0x55, 0x54}, reads[] = {0, 550, 1500}, wakes[] = {0, 40, 100};
    const char* names[] = {"NAND", "eMMC", "EXT_CSD"};
    for(unsigned kind = 0; kind < 3; ++kind) {
        for(unsigned read = 0; read < 3; ++read) {
            for(unsigned wake = 0; wake < 3; ++wake) {
                reset(); model.reply_mode = true; model.time_scale = 1000; model.tx_delay = 64;
                model.command_delay = reads[read]; model.wake_delay = wakes[wake];
                size_t frame = kind == 0 ? 532 : kind == 1 ? 516 : 512;
                for(unsigned page = 0; page < 32; ++page) request(commands[kind], kind == 2 ? 0 : page);
                model.expected = 32 * frame; model.expected_packets = 32 * 9;
                assert(!zf_usb_run(storage, keys, false));
                assert(model.sent == model.expected && model.sends == 288 && !model.tx_pending);
                assert(model.zlp == (kind == 2 ? 32U : 0U) && model.reply_reads == 32);
                assert(model.worker_allocated == 1 && model.max_run_packets <= 9);
                for(unsigned packet = 0; packet < model.sends; ++packet)
                    assert(model.send_sizes[packet] == (packet % 9 < 8 ? 64U : kind == 0 ? 20U : kind == 1 ? 4U : 0U));
                assert_reply_prefix(kind);
                printf("USB reply %s read=%u us wake=%u us: packets=%u notify=%u irq=%u elapsed=%u us maxrun=%u pool=%zu\n",
                    names[kind], reads[read], wakes[wake], model.sends, model.tx_notifications,
                    model.irq_submits, (unsigned)model.tick, model.max_run_packets, model.pool_size);
                clean();
            }
        }
    }
}

static void reply_fault_tests(Storage* storage, FuriMessageQueue* keys) {
    const unsigned commands[] = {2, 0x55, 0x54}, positions[] = {1, 3, 8};
    for(unsigned kind = 0; kind < 3; ++kind) {
        for(unsigned test = 0; test < 3; ++test) {
            for(unsigned drop = 0; drop < 3; ++drop) {
                reset(); model.reply_mode = true; request(commands[kind], 0); request(0, 0);
                model.tx_delay = 20; model.irq_drop_after = positions[test];
                model.reconnect = drop == 1; model.dtr_drop = drop == 2;
                assert(zf_usb_run(storage, keys, false));
                assert(model.sent == positions[test] * 64 && !model.restarted && !model.tx_pending);
                assert_reply_prefix(kind); clean();
            }
        }
        reset(); model.reply_mode = true; request(commands[kind], 0); request(0, 0);
        model.tx_delay = 20; model.back_at = 50;
        assert(zf_usb_run(storage, keys, false));
        assert(model.sent && model.sent < 512 && !model.restarted);
        assert_reply_prefix(kind); model.tx_pending = false; clean();
#ifdef ZF_USB_ALLOC_MOCK
        for(unsigned test = 0; test < 3; ++test) {
            reset(); model.reply_mode = true; request(commands[kind], 0); request(0, 0);
            model.tx_delay = 20; model.hold_after = positions[test];
            model.fail_restore = true; model.back_at = 200;
            assert(zf_usb_run(storage, keys, false));
            assert(model.sent == positions[test] * 64 && model.tx_pending && !model.restarted);
            assert(!model.callbacks && !model.context && model.pool_allocations == 1);
            assert(!memcmp(model.tx_pointer, model.tx_snapshot, model.tx_size));
            assert_reply_prefix(kind);
            FuriHalUsbInterface* retained = model.config;
            model.fail_restore = false; assert(furi_hal_usb_set_config(&usb_cdc_single, NULL));
            model.tx_pending = false; free(model.pool); free(retained); clean();
        }
#endif
    }
    for(unsigned mode = 0; mode < 2; ++mode) {
        reset(); request(0x55, 0); request(0x56, 3); request(2, 0); request(0, 0);
        model.stream_mode = true; model.expected = 516 + 3 * 516 + 532 + 4;
        assert(!zf_usb_run(storage, keys, mode != 0));
        assert(model.reply_reads == 2 && atomic_load(&model.stream_nexts) == 3);
        assert(model.worker_allocated == 1);
#ifdef ZF_USB_ALLOC_MOCK
        assert(model.pool_allocations == 1);
#endif
        clean();
    }
    reset(); model.idle_reconnect = true; request(0, 0); model.expected = 4;
    assert(!zf_usb_run(storage, keys, false));
    assert(model.output[0] == 5 && model.worker_allocated == 1); clean();
#ifdef ZF_USB_ALLOC_MOCK
    reset(); model.reply_mode = true; request(2, 0); request(0, 0); model.expected = 536;
    nand_optional_mock.max_block = 12288;
    assert(!zf_usb_run(storage, keys, true));
    assert(model.worker_allocated == 1 && model.pool_allocations == 1 && model.sent == 536);
    clean(); nand_optional_mock_reset();
    const unsigned oom_commands[] = {2, 0x55, 0x54, 4, 0x56};
    for(unsigned pressure = 0; pressure < 2; ++pressure) for(unsigned test = 0; test < 5; ++test) {
        reset(); model.fail_pool_alloc = pressure == 0;
        if(pressure) nand_optional_mock.max_block = 0;
        request(oom_commands[test], test >= 3 ? 3 : 0);
        assert(zf_usb_run(storage, keys, false));
        assert(!model.cli_disabled && !model.sent && !model.pool && model.pool_attempts == (pressure ? 0u : 1u));
        clean(); nand_optional_mock_reset();
    }
#endif
}

static void jrunner_tests(Storage* storage, FuriMessageQueue* keys) {
    reset(); nand_optional_mock.max_block = 8192;
    assert(zf_usb_run(storage, keys, true));
    assert(!model.cli_disabled && !model.worker_allocated && model.allocated == model.freed);
    nand_optional_mock_reset();
    reset(); request(3, 7); request(0x57, 11); request(5, 32); model.expected = 12;
    assert(!zf_usb_run(storage, keys, true));
    assert(model.writes == 3 && model.commits == 3 && model.sent == 12 && model.sends == 3);
    assert(zf_usb_verified_writes() == 2 && !strcmp(zf_usb_undo_path(), "/ext/apps_data/zeroflasher360/mini_usb_0003.undo"));
    assert(model.worker_allocated == 1 && !model.zlp); clean();
    reset(); request(3, 0); model.irq_drop_after = 1; model.expected = 4;
    assert(zf_usb_run(storage, keys, true));
    assert(model.commits == 1 && zf_usb_verified_writes() == 1 && *zf_usb_undo_path());
    clean();

    /* A stream with a missing trailer still changed two pages, but never
       completed. Neither case counts a later GET_VERSION as a write. */
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        for(unsigned truncated = 0; truncated < 2; ++truncated) {
            reset(); request(emmc ? 0x58 : 6, 2);
            for(unsigned page = 0; page < 2; ++page)
                for(unsigned i = 0; i < (emmc ? 512u : 528u); ++i)
                    model.input[model.length++] = (uint8_t)(page ^ i);
            if(!truncated) {
                model.input[model.length++] = 0;
                request(0, 0);
                model.expected = 8;
            }
            assert((zf_usb_run(storage, keys, true) != NULL) == (truncated != 0));
            assert(zf_usb_verified_writes() == 2 && model.writes == 2);
            assert(model.sent == model.expected); clean();
        }
    }

    reset(); request(3, 0); model.expected = 4; model.command_delay = 10000;
    assert(!zf_usb_run(storage, keys, true));
    assert(model.commits == 1 && model.sent == 4 && model.sends == 4);
    assert(zf_usb_verified_writes() == 1);
    for(unsigned i = 0; i < 4; ++i) {
        assert(!model.output[i] && model.send_sizes[i] == 1);
        assert(model.send_ticks[i] == (i == 3 ? 10000U : (i + 1) * 3000U));
    }
    clean();

    reset(); request(3, 0); request(3, 1); model.command_delay = 10000; model.command_error = 0x8000;
    assert(zf_usb_run(storage, keys, true));
    assert(!zf_usb_verified_writes() && !*zf_usb_undo_path());
    assert(model.writes == 1 && !model.commits && model.sent == 4 && model.output[3] == 0x80); clean();

    for(unsigned ignore = 0; ignore < 2; ++ignore) {
        reset(); request(3, 0); request(3, 1); model.command_delay = ignore ? 15000 : 20000;
        model.ignore_abort = ignore;
        assert(zf_usb_run(storage, keys, true));
        assert(model.writes == 1 && model.commits == ignore && model.sent == 4 && model.output[3] == 0x80);
        assert(model.send_ticks[3] == 12000 && model.tick >= (ignore ? 15000U : 12000U)); clean();
    }

    for(unsigned variant = 0; variant < 3; ++variant) {
        reset(); request(3, 0); request(3, 1); model.command_delay = 10000; model.break_at = 3500;
        model.reconnect = variant == 1; model.dtr_drop = variant == 2;
        assert(zf_usb_run(storage, keys, true));
        assert(model.writes == 1 && !model.commits && model.sent == 1 && !model.restarted); clean();
    }
    reset(); request(3, 0); model.command_delay = 10000; model.back_at = 3500;
    assert(zf_usb_run(storage, keys, true));
    assert(model.writes == 1 && !model.commits && model.sent == 4 && model.output[3] == 0x80); clean();

    reset(); request(3, 0); model.command_delay = 10000; model.hold_tx = true;
    assert(zf_usb_run(storage, keys, true));
    assert(!model.commits && model.sent == 1 && model.sends == 1 && model.tick < 5000); clean();

    reset(); request(3, 0); model.command_delay = 7000; model.expected = 4; model.tick = UINT32_MAX - 4000U;
    uint32_t start = model.tick;
    assert(!zf_usb_run(storage, keys, true));
    assert(model.commits == 1 && model.sent == 4 && model.sends == 3);
    assert((uint32_t)(model.send_ticks[0] - start) == 3000 && (uint32_t)(model.send_ticks[2] - start) == 7000); clean();

    reset(); request(5, 32); model.command_error = 0x8000;
    assert(zf_usb_run(storage, keys, true));
    assert(model.sent == 4 && model.sends == 1 && model.output[3] == 0x80 && !model.commits); clean();

    reset(); request(0x57, 3); model.command_delay = 12000;
    assert(zf_usb_run(storage, keys, true));
    assert(model.sent == 4 && model.output[3] == 0x80 && model.send_ticks[3] == 12000); clean();

    reset(); request(3, 0); model.expected = 4; model.fail_restore = true;
    assert(zf_usb_run(storage, keys, true));
    assert(model.worker_allocated == 1 && model.worker_freed == 1 && !model.job_pending);
    assert(!model.callbacks && !model.context && model.allocated == model.freed);
    FuriHalUsbInterface* retained = model.config;
    model.fail_restore = false; assert(furi_hal_usb_set_config(&usb_cdc_single, NULL));
    free(retained); clean();

    reset(); model.fail_setup = true;
    assert(zf_usb_run(storage, keys, true) && model.worker_allocated == 1); clean();
}
int main(void) {
    Storage storage; FuriMessageQueue keys = {0};
    if(getenv("ZF360_BENCH_ONLY")) {
        scheduling_tests(&storage, &keys);
        reply_benchmarks(&storage, &keys);
        return 0;
    }
    File* image = (File*)&storage; /* Opaque handle, never dereferenced by the USB layer. */
    for(unsigned trial=0;trial<2;++trial) {
        reset();model.reply_mode=true;model.back_at=32000;
        model.idle_delay=trial?30100:60;model.idle_dtr=!trial;
        request(0,0);model.expected=4;
        assert(!zf_usb_image_run(&storage,&keys,image,0x23010,32768,528));
        assert(model.consumed==5 && model.sent==4 && model.output[0]==5);
        clean();
    }
    reset();
    assert(zf_usb_image_run(&storage, &keys, image, 0x23010, 0, 528));
    assert(!model.cli_disabled && !model.image_bound); clean();
    reset(); request(0, 0); model.expected = 4;
    assert(!zf_usb_image_run(&storage, &keys, image, 0x23010, 32768, 528));
    assert(model.output[0] == 5 && model.worker_allocated == 1); clean();
    reset(); model.stream_mode = true; request(4, 2); model.expected = 2 * 532;
    assert(!zf_usb_image_run(&storage, &keys, image, 0x23010, 32768, 528));
    assert(model.image_bound && !model.writes && model.sent == model.expected);
    assert(atomic_load(&model.stream_nexts) == 2 && atomic_load(&model.stream_ends) == 1);
    clean();
    image_stream_tests(&storage, &keys, image);
    zf_usb_observe(NULL, NULL);
    for(unsigned emmc=0; emmc<2; ++emmc) {
        unsigned op = emmc ? 0x57 : 3;
        uint32_t config = emmc ? 0xc0462002 : 0x23010;
        ZfCapture c = {.output=(File*)&keys, .pages=32768, .sector=emmc ? 512 : 528};
        nand_sha256_init(&c.hash);
        reset(); captured=0; request(op,0); request(op,1); request(op,3);
        assert(zf_usb_capture_run(&storage, &keys, NULL, config, &c));
        assert(c.next==2 && captured==2 && !model.writes && model.sent==12 && model.output[9]==0x80);
        assert(!zf_usb_verified_writes()); clean();
        reset(); c.next=captured=0; request(op,0); request(op,0);
        assert(zf_usb_capture_run(&storage, &keys, NULL, config, &c));
        assert(c.next==1 && captured==1 && model.sent==8 && !model.writes); clean();
        c.pages=2;
        reset(); c.next=captured=0; nand_sha256_init(&c.hash);
        request(op,0); request(op,1);
        assert(!zf_usb_capture_run(&storage, &keys, NULL, config, &c));
        assert(c.next==2 && captured==2 && !model.writes && model.sent==8);
        assert(!memcmp(model.output, (uint8_t[8]){0}, 8)); clean();
        reset(); c.next=captured=0; request(op,0); request(op,1);
        model.disconnect=true;
        assert(zf_usb_capture_run(&storage, &keys, NULL, config, &c));
        assert(!c.next && !model.writes); clean();
        reset(); c.next=captured=0; request(op,0); request(op,1);
        model.hold_after=2; model.back_at=100;
        assert(zf_usb_capture_run(&storage, &keys, NULL, config, &c));
        assert(c.next==2 && !model.writes); clean();
    }
    reset(); model.length = 10; model.expected = 8; /* Two GET_VERSIONs in one USB packet. */
    assert(!zf_usb_run(&storage, &keys, false));
    assert(model.sent == 8 && model.output[0] == 5 && model.output[4] == 5 && model.receives == 1); clean();
    reset(); model.input[0] = 0x55; model.length = 5; model.expected = 516; model.expected_packets = 9;
    assert(!zf_usb_run(&storage, &keys, false));
    assert(model.zlp == 0 && model.sends == 9 && !model.output[0]);
    for(unsigned i = 0; i < 512; ++i) assert(model.output[4 + i] == (uint8_t)i); clean();
    reset(); model.input[0] = 0x54; model.length = 5; model.expected = 512; model.expected_packets = 9;
    assert(!zf_usb_run(&storage, &keys, false));
    assert(model.zlp == 1 && model.sends == 9); clean();
    reset(); model.input[0] = 3; model.length = 533; model.expected = 4;
    for(unsigned i = 0; i < 528; ++i) model.input[5 + i] = (uint8_t)i;
    assert(!zf_usb_run(&storage, &keys, true));
    assert(model.writes == 1 && model.receives == 9 && model.direct_bytes == 7 * 64); clean();
    /* A standalone header, an empty poll and a short packet leave exactly eight full packets. */
    reset(); request(3, 7); model.expected = 4;
    model.rx_prefix[0] = 5; model.rx_prefix[1] = 0; model.rx_prefix[2] = 16;
    assert(!zf_usb_run(&storage, &keys, true));
    assert(model.commits == 1 && model.direct_bytes == 528 && model.receives == 11); clean();
    /* The last packet contains the tail of this payload and the next command header. */
    for(unsigned emmc = 0; emmc < 2; ++emmc) {
        reset(); request(emmc ? 0x57 : 3, 42); request(0, 0); model.expected = 8;
        assert(!zf_usb_run(&storage, &keys, true));
        assert(model.commits == 1 && model.direct_bytes == 7 * 64 && model.receives == 9);
        assert(model.output[4] == 5 && model.consumed == model.length); clean();
    }
    /* An incomplete write cannot be reported as a clean idle exit. */
    reset(); request(3, 7); model.length = 130; model.disconnected = true;
    assert(zf_usb_run(&storage, &keys, true));
    assert(!model.writes && !model.sent && model.direct_bytes == 66);
    assert(model.tick >= 500 && !model.restarted && !zf_usb_verified_writes()); clean();
    reset(); request(3, 7); request(3, 8); model.length -= 32;
    assert(zf_usb_run(&storage, &keys, true));
    assert(zf_usb_verified_writes() == 1 && *zf_usb_undo_path() && model.commits == 1); clean();
    for(unsigned variant = 0; variant < 3; ++variant) {
        reset(); model.input[0] = 3; model.length = 533; model.disconnect = true;
        model.reconnect = variant == 1; model.dtr_drop = variant == 2;
        assert(zf_usb_run(&storage, &keys, true));
        assert(!model.writes && !model.sent && !model.restarted && !zf_usb_verified_writes()); clean();
    }
    reset(); model.fail_setup = true;
    assert(zf_usb_run(&storage, &keys, true)); clean();
    reset(); model.length = 5; model.expected = 4; model.fail_restore = true;
    assert(zf_usb_run(&storage, &keys, false));
    assert(model.config->dev_descr->idVendor == 0x600d && model.config->dev_descr->idProduct == 0x7001);
    assert(!model.callbacks && !model.context && model.allocated == model.freed);
    FuriHalUsbInterface* retained = model.config;
    model.fail_restore = false; assert(furi_hal_usb_set_config(&usb_cdc_single, NULL));
    free(retained); /* The SDK-only descriptor remains valid until a later USB reset. */
    clean();
    reset(); model.locked = true;
    assert(zf_usb_run(&storage, &keys, true) && !model.allocated); clean();
    jrunner_tests(&storage, &keys);
    stream_tests(&storage, &keys);
    scheduling_tests(&storage, &keys);
    reply_fault_tests(&storage, &keys);
    reply_benchmarks(&storage, &keys);
    puts("ZeroFlasher360 USB tests passed: CDC framing, J-Runner paced status, worker reuse, timeout, cancellation, reconnect and teardown");
}
