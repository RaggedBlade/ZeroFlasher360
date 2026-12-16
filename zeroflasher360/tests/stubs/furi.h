/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
typedef struct FuriMessageQueue { bool cancelled; } FuriMessageQueue;
#define FuriStatusOk 0
#define FuriStatusError 1
int furi_message_queue_get(FuriMessageQueue*, void*, uint32_t);
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))
#define UNUSED(a) ((void)(a))
void furi_delay_us(uint32_t);
void furi_delay_ms(uint32_t);
uint32_t furi_get_tick(void);
uint32_t furi_ms_to_ticks(uint32_t);
#define MIN(a,b) ((a) < (b) ? (a) : (b))
typedef uintptr_t FuriThreadId;
typedef struct FuriThread FuriThread;
#define FuriWaitForever UINT32_MAX
FuriThread* furi_thread_alloc_ex(const char*, uint32_t, int32_t (*)(void*), void*);
void furi_thread_start(FuriThread*);
FuriThreadId furi_thread_get_id(FuriThread*);
bool furi_thread_join(FuriThread*);
void furi_thread_free(FuriThread*);
#define FuriFlagWaitAny 0
FuriThreadId furi_thread_get_current_id(void);
uint32_t furi_thread_flags_set(FuriThreadId, uint32_t);
uint32_t furi_thread_flags_wait(uint32_t, uint32_t, uint32_t);
uint32_t furi_thread_flags_clear(uint32_t);
void* furi_record_open(const char*);
void furi_record_close(const char*);
