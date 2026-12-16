/* SPDX-License-Identifier: GPL-2.0-only */
#define ZF_UNDO_MAIN undo_checks_main
#include "test_undo_io.c"
#undef ZF_UNDO_MAIN

/* Only the separately compiled production ZfHost object uses this wrapper.
 * The SD/console model and SHA implementation retain their normal memcpy. */
static bool counting_copies;
static unsigned copy_calls;
static uint64_t copy_bytes;
void* host_memcpy(void* destination, const void* source, size_t bytes) {
    if(counting_copies) { ++copy_calls; copy_bytes += bytes; }
    return memcpy(destination, source, bytes);
}
static void measured_recovery(const char* path, const char* media, unsigned pages, unsigned records,
                              const uint8_t original[256][528], const char* directory, const char* leaf) {
    unsigned reads = model.reads, writes = model.writes, erases = model.erases;
    reset_io(); copy_calls = 0; copy_bytes = 0; counting_copies = true;
    bool ok = recover(path); counting_copies = false;
    assert(ok && !memcmp(original, model.flash, sizeof(model.flash)));
    dump_image(directory, leaf);
    printf("COPY,%s,%u,%u,%u,%llu,%u,%llu,%u,%u,%u,%u,%u,%u,%s\n", media, pages, records,
           copy_calls, (unsigned long long)copy_bytes, model.sd_reads,
           (unsigned long long)model.sd_read_bytes, seeks, model.reads - reads,
           model.writes - writes, model.erases - erases, model.sd_writes, model.sd_syncs, leaf);
}
static void emmc_copy(unsigned count, const char* directory) {
    uint8_t original[256][528]; char path[64], leaf[64]; prepare(count, path, original);
    snprintf(leaf, sizeof(leaf), "emmc_%u.undo", count);
    measured_recovery(path, "eMMC", 1, count, original, directory, leaf);
}
static void nand_copy(uint32_t config, unsigned pages, unsigned records, const char* directory) {
    setup(false); reset_io(); model.config = config; model.erase_pages = pages; model.capacity = 524288;
    uint8_t original[256][528], data[528]; memcpy(original, model.flash, sizeof(original));
    ZfHost* host = start(true);
    for(unsigned i = 0; i < records; ++i) { payload(data, i); assert(!zf_host_command(host, 3, i * pages, data)); }
    char path[64], leaf[64]; snprintf(path, sizeof(path), "%s", zf_host_journal(host)); zf_host_free(host);
    if(records == 1) snprintf(leaf, sizeof(leaf), "nand_%u.undo", pages);
    else snprintf(leaf, sizeof(leaf), "nand_%u_%u.undo", pages, records);
    measured_recovery(path, "NAND", pages, records, original, directory, leaf);
}
int main(int argc, char** argv) {
    assert(argc == 2 && !undo_checks_main(argc, argv));
    puts("COPY,media,block_pages,records,copy_calls,copy_bytes,sd_reads,sd_read_bytes,seeks,console_reads,writes,erases,sd_writes,syncs,journal_file");
    const unsigned counts[] = {1, 2, 8, 32, 65, 129};
    for(unsigned i = 0; i < COUNT_OF(counts); ++i) emmc_copy(counts[i], argv[1]);
    nand_copy(0x1198010, 32, 1, argv[1]); nand_copy(0x8a3020, 256, 1, argv[1]); nand_copy(0x8a3030, 512, 1, argv[1]);
    nand_copy(0x1198010, 32, 2, argv[1]); nand_copy(0x1198010, 32, 7, argv[1]); nand_copy(0x1198010, 32, 15, argv[1]);
    return 0;
}
