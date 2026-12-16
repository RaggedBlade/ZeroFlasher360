/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct {
    bool irq, competing;
    int32_t state;
    size_t max_block;
    unsigned locks, unlocks, queries, blocked;
} NandOptionalAllocMock;
extern NandOptionalAllocMock nand_optional_mock;
void nand_optional_mock_reset(void);
bool furi_kernel_is_irq_or_masked(void);
int32_t furi_kernel_lock(void);
int32_t furi_kernel_unlock(void);
size_t memmgr_heap_get_max_free_block(void);
