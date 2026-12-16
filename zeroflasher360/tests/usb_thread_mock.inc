/* SPDX-License-Identifier: GPL-2.0-only */
/* Real worker thread with a deterministic virtual clock. Only the USB/main
   thread advances time; the backend waits for completion time or cancellation. */
#include <pthread.h>
#include <input/input.h>

struct FuriThread { pthread_t thread; int32_t (*callback)(void*); void* context; };
static _Thread_local FuriThreadId mock_thread_id = 1;
static pthread_mutex_t thread_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t thread_event = PTHREAD_COND_INITIALIZER;
static uint32_t thread_flags[3];

static bool mock_abort(void) {
    return model.host && model.host->cancel_check && model.host->cancel_check(model.host->cancel_context);
}
static bool mock_can_finish(void) {
    return (uint32_t)(atomic_load(&model.tick) - model.job_start) >= model.command_delay ||
           (!model.ignore_abort && mock_abort());
}
static void* mock_thread_entry(void* context) {
    FuriThread* thread = context;
    mock_thread_id = 2;
    thread->callback(thread->context);
    return NULL;
}
FuriThread* furi_thread_alloc_ex(const char* name, uint32_t stack, int32_t (*callback)(void*), void* ctx) {
    assert(!strcmp(name, "ZF flash") && stack == (model.image_bound ? 4096u : 8192u));
    assert(!model.cli_disabled && !model.worker_allocated && nand_optional_mock.state == 1);
    if(nand_optional_mock.max_block != SIZE_MAX) nand_optional_mock.max_block -= stack + 512;
    model.free_heap -= stack + 512;
    FuriThread* thread = calloc(1, sizeof(*thread));
    thread->callback = callback; thread->context = ctx; ++model.worker_allocated;
    return thread;
}
void furi_thread_start(FuriThread* thread) { assert(!pthread_create(&thread->thread, NULL, mock_thread_entry, thread)); }
FuriThreadId furi_thread_get_id(FuriThread* thread) { assert(thread); return 2; }
bool furi_thread_join(FuriThread* thread) { return pthread_join(thread->thread, NULL) == 0; }
void furi_thread_free(FuriThread* thread) {
    if(nand_optional_mock.max_block != SIZE_MAX) nand_optional_mock.max_block += (model.image_bound ? 4096 : 8192) + 512;
    ++model.worker_freed;
    free(thread);
}
FuriThreadId furi_thread_get_current_id(void) { return mock_thread_id; }
uint32_t furi_thread_flags_set(FuriThreadId thread, uint32_t flags) {
    assert(thread == 1 || thread == 2);
    pthread_mutex_lock(&thread_lock);
    if(thread == 2 && (flags & (1 | 4))) {
        model.job_pending = true; model.job_started = false;
        atomic_store(&model.backend_finished, false);
    }
    if(thread == 1 && (flags & 8) && (!model.stream_mode || atomic_load(&model.stream_ended))) model.job_pending = false;
    if(thread == 1 && (flags & 2)) {
        unsigned packets = model.sends - model.last_notify_sends;
        if(packets > model.max_run_packets) model.max_run_packets = packets;
        model.last_notify_sends = model.sends;
        ++model.tx_notifications;
    }
    thread_flags[thread] |= flags;
    pthread_cond_broadcast(&thread_event);
    pthread_mutex_unlock(&thread_lock);
    return flags;
}
uint32_t furi_thread_flags_clear(uint32_t flags) {
    pthread_mutex_lock(&thread_lock);
    uint32_t old = thread_flags[mock_thread_id];
    thread_flags[mock_thread_id] &= ~flags;
    pthread_mutex_unlock(&thread_lock);
    return old;
}
static void mock_sync_worker(void) {
    while(model.job_pending && !model.job_started) pthread_cond_wait(&thread_event, &thread_lock);
    pthread_cond_broadcast(&thread_event);
    while(model.job_pending && (model.stream_mode ? model.backend_waiting : model.job_started) && mock_can_finish())
        pthread_cond_wait(&thread_event, &thread_lock);
    while(model.stream_mode && model.job_pending && !model.backend_waiting &&
          (!model.worker_waiting_space || (thread_flags[2] & 8)))
        pthread_cond_wait(&thread_event, &thread_lock);
}
static void* mock_usb_irq(void* context) {
    (void)context;
    mock_thread_id = 3;
    ++model.irq_completions;
    if(model.irq_back_after == model.irq_completions) model.keys->cancelled = true;
    if(model.irq_drop_after == model.irq_completions) {
        if(model.dtr_drop) model.callbacks->ctrl_line_callback(model.context, CdcCtrlLineNone);
        else model.callbacks->state_callback(model.context, CdcStateDisconnected);
        if(model.reconnect) model.callbacks->state_callback(model.context, CdcStateConnected);
    }
    model.callbacks->tx_ep_callback(model.context);
    return NULL;
}
uint32_t furi_thread_flags_wait(uint32_t flags, uint32_t mode, uint32_t timeout) {
    (void)mode;
    assert(mock_thread_id == 1 || mock_thread_id == 2);
    pthread_mutex_lock(&thread_lock);
    bool waited = false;
    if(mock_thread_id == 2) {
        model.worker_waiting_space = flags == 8;
        pthread_cond_broadcast(&thread_event);
        while(!(thread_flags[2] & flags)) pthread_cond_wait(&thread_event, &thread_lock);
        model.worker_waiting_space = false;
    } else {
        mock_sync_worker();
        uint32_t start = atomic_load(&model.tick);
        while(!(thread_flags[1] & flags)) {
            waited = true;
            uint32_t advance = timeout - (uint32_t)(atomic_load(&model.tick) - start);
            if(model.job_pending && model.backend_waiting) {
                uint32_t elapsed = (uint32_t)(atomic_load(&model.tick) - model.job_start);
                uint32_t left = elapsed < model.command_delay ? model.command_delay - elapsed : 0;
                if(left < advance) advance = left;
            }
            if(model.tx_pending && !model.hold_tx) {
                uint32_t elapsed_tx = (uint32_t)(atomic_load(&model.tick) - model.tx_started);
                uint32_t left = elapsed_tx < model.tx_delay ? model.tx_delay - elapsed_tx : 0;
                if(left < advance) advance = left;
            }
            atomic_fetch_add(&model.tick, advance);
            uint32_t elapsed = (uint32_t)(atomic_load(&model.tick) - model.job_start);
            if((model.job_pending || model.reply_mode) && model.break_at && elapsed >= model.break_at && !model.disconnected) {
                model.disconnected = true;
                pthread_mutex_unlock(&thread_lock);
                if(model.dtr_drop) model.callbacks->ctrl_line_callback(model.context, CdcCtrlLineNone);
                else model.callbacks->state_callback(model.context, CdcStateDisconnected);
                if(model.reconnect) model.callbacks->state_callback(model.context, CdcStateConnected);
                pthread_mutex_lock(&thread_lock);
            }
            if((model.job_pending || model.reply_mode) && model.back_at && elapsed >= model.back_at) {
                model.keys->cancelled = true; model.back_at = 0;
            }
            mock_sync_worker();
            if(model.tx_pending) {
                assert(!memcmp(model.tx_pointer, model.tx_snapshot, model.tx_size));
                if(!model.hold_tx && (uint32_t)(atomic_load(&model.tick) - model.tx_started) >= model.tx_delay) {
                    model.tx_pending = false;
                    pthread_mutex_unlock(&thread_lock);
                    pthread_t irq;
                    assert(!pthread_create(&irq, NULL, mock_usb_irq, NULL));
                    assert(!pthread_join(irq, NULL));
                    pthread_mutex_lock(&thread_lock);
                }
            }
            if((uint32_t)(atomic_load(&model.tick) - start) >= timeout) break;
        }
    }
    uint32_t result = thread_flags[mock_thread_id] & flags;
    thread_flags[mock_thread_id] &= ~result;
    if(mock_thread_id == 1 && waited && result && model.wake_delay) {
        atomic_fetch_add(&model.tick, model.wake_delay);
        mock_sync_worker();
    }
    pthread_mutex_unlock(&thread_lock);
    return result;
}
static bool mock_backend_wait(void) {
    pthread_mutex_lock(&thread_lock);
    model.job_start = atomic_load(&model.tick);
    model.job_started = true;
    model.backend_waiting = true;
    pthread_cond_broadcast(&thread_event);
    while(!mock_can_finish()) pthread_cond_wait(&thread_event, &thread_lock);
    bool aborted = mock_abort() && !model.ignore_abort;
    model.backend_waiting = false;
    pthread_cond_broadcast(&thread_event);
    pthread_mutex_unlock(&thread_lock);
    atomic_store(&model.backend_finished, true);
    return aborted;
}
int furi_message_queue_get(FuriMessageQueue* queue, void* data, uint32_t timeout) {
    (void)timeout;
    assert(mock_thread_id != 3);
    if(!queue->cancelled) return FuriStatusError;
    queue->cancelled = false; *(InputKey*)data = InputKeyBack; return FuriStatusOk;
}
