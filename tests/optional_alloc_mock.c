/* SPDX-License-Identifier: GPL-2.0-only */
#include "optional_alloc_mock.h"
#include <assert.h>
NandOptionalAllocMock nand_optional_mock = {.max_block=SIZE_MAX};
void nand_optional_mock_reset(void) {
    nand_optional_mock=(NandOptionalAllocMock){.max_block=SIZE_MAX};
}
bool furi_kernel_is_irq_or_masked(void) {return nand_optional_mock.irq;}
int32_t furi_kernel_lock(void) {
    ++nand_optional_mock.locks;
    int32_t previous=nand_optional_mock.state;
    if(previous>=0)nand_optional_mock.state=1;
    return previous;
}
int32_t furi_kernel_unlock(void) {
    assert(nand_optional_mock.state==1);++nand_optional_mock.unlocks;
    nand_optional_mock.state=0;return 1;
}
size_t memmgr_heap_get_max_free_block(void) {
    assert(nand_optional_mock.state==1);++nand_optional_mock.queries;
    if(nand_optional_mock.competing)++nand_optional_mock.blocked;
    return nand_optional_mock.max_block;
}
