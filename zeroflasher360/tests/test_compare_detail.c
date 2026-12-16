/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_compare.h"
#include "../../tests/optional_alloc_mock.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { Pages = 65 };
static File file;
static NandBus bus;
static unsigned bytes, console_reads, sizes;
static ZfCompareResult fault;

bool storage_file_is_open(File* f) { return f->open; }
uint64_t storage_file_size(File* f) {
    assert(f == &file);
    ++sizes;
    return Pages * bytes - (fault == ZfCompareSize);
}
FS_Error storage_file_get_error(File* f) { (void)f; return FSE_OK; }
size_t storage_file_read(File* f, void* data, size_t n) {
    memset(data, 0, n);
    if(fault == ZfCompareSd && f->position == 32 * bytes) return n - 1;
    f->position += n;
    return n;
}
bool nand_bus_read_page(NandBus* b, uint32_t page, uint8_t data[528]) {
    assert(b->active && page == console_reads);
    ++console_reads;
    memset(data, 0, 528);
    if(page == 47 && fault == ZfCompareMismatch) data[bytes - 1] ^= 1;
    return !(page == 38 && fault == ZfCompareBus);
}
static bool progress(void* ctx, const char* stage, uint32_t page, uint32_t total) {
    assert(ctx == &bus && stage && total == Pages);
    return !(page == 32 && fault == ZfCompareCancelled);
}

static void check(ZfCompareResult expected, uint32_t position, unsigned reads) {
    fault = expected;
    file = (File){.open = true};
    sizes = console_reads = 0;
    uint32_t at = 0;
    assert(zf_compare_detail(&file, &bus, Pages, progress, &bus, &at) == expected);
    assert(position == at && console_reads == reads && file.open && bus.active);
    assert(sizes == (expected == ZfCompareMatch ? 2u : 1u));
}

int main(void) {
    for(bytes = 512; bytes <= 528; bytes += 16) {
        bus = (NandBus){.active = true, .emmc = bytes == 512};
        for(unsigned small = 0; small <= 1; ++small) {
            nand_optional_mock.max_block = small ? 0 : SIZE_MAX;
            check(ZfCompareMatch, UINT32_MAX, Pages);
            check(ZfCompareSize, UINT32_MAX, 0);
            check(ZfCompareCancelled, UINT32_MAX, 32);
            check(ZfCompareSd, 32, 32);
            check(ZfCompareBus, 38, 39);
            check(ZfCompareMismatch, 47, 48);
        }
    }
    puts("Live compare diagnostic classification, first failing page and fallback passed");
}
