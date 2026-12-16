/* SPDX-License-Identifier: GPL-2.0-only */
#define ZF_UNDO_MAIN journal_base_checks_main
#define zf_bus_command journal_model_bus
#define storage_file_write journal_model_write
#define storage_file_sync journal_model_sync
#include "test_undo_io.c"
#undef ZF_UNDO_MAIN
#undef zf_bus_command
#undef storage_file_write
#undef storage_file_sync

#ifdef TEST_JOURNAL_BASELINE
static const bool old_journal = true;
#else
static const bool old_journal = false;
#endif
#if defined(TEST_JOURNAL_BASELINE) || defined(TEST_JOURNAL_PRE_RECORD)
static const bool complete_journal = false;
#else
static const bool complete_journal = true;
#endif
enum { WorkspaceBytes = 32u * 528u, GuardThreshold = WorkspaceBytes + 8192u + 32u,
       RecordBytes = WorkspaceBytes + 36u, RecordThreshold = RecordBytes + 8192u + 32u };
static void* workspace_live;
static size_t workspace_live_bytes;
static uint64_t allocated_bytes;
static unsigned attempts, allocations, releases, allocated_writes, allocated_erases;
static uint64_t wiped_bytes;
static bool reject_workspace, reject_record;
static int cut_write = -1;
static uint16_t cut_write_bytes;
static unsigned console_error_at;
void* journal_probe_malloc(size_t bytes) {
    assert((bytes == WorkspaceBytes || bytes == RecordBytes) && !workspace_live && nand_optional_mock.state == 1);
    ++attempts;
    if(reject_workspace || (reject_record && bytes == RecordBytes)) return NULL;
    workspace_live = malloc(bytes); assert(workspace_live && (uintptr_t)workspace_live % 4u == 0);
    workspace_live_bytes = bytes; allocated_bytes += bytes;
    memset(workspace_live, 0xa5, bytes); ++allocations;
    allocated_writes = model.writes; allocated_erases = model.erases;
    return workspace_live;
}
void journal_probe_free(void* pointer) {
    if(pointer && pointer == workspace_live) {
        assert(model.writes == allocated_writes && model.erases == allocated_erases);
        for(size_t i = 0; i < workspace_live_bytes; ++i) assert(((uint8_t*)pointer)[i] == 0);
        ++releases; wiped_bytes += workspace_live_bytes; workspace_live = NULL; workspace_live_bytes = 0;
    }
    free(pointer);
}
uint32_t zf_bus_command(NandBus* bus, unsigned command, uint32_t argument, uint8_t data[528]) {
    if(command == 3 || command == 5 || command == 0x57) assert(!workspace_live);
    uint32_t status = journal_model_bus(bus, command, argument, data);
    if(!status && (command == 2 || command == 0x55) && model.reads == console_error_at) return 0x8000;
    return status;
}
uint16_t storage_file_write(File* file, const void* data, uint16_t bytes) {
    if(replay_trace && file->image==&images[0]) assert(fprintf(replay_trace, "W,%zu,%u\n", file->offset, (unsigned)bytes) > 0);
    if((int)model.sd_writes == cut_write) { bytes = cut_write_bytes < bytes ? cut_write_bytes : bytes - 1; }
    return journal_model_write(file, data, bytes);
}
bool storage_file_sync(File* file) {
    if(replay_trace && file->image==&images[0]) assert(fputs("Y\n", replay_trace) >= 0);
    return journal_model_sync(file);
}
static void journal_setup(bool emmc, unsigned pages, uint32_t config, unsigned available) {
    assert(!workspace_live); setup(emmc); reset_io();
    model.config = config; model.erase_pages = pages;
    if(!emmc) model.capacity = 524288;
    nand_optional_mock.max_block = available == 2 ? GuardThreshold : available ? SIZE_MAX : 0;
    attempts = allocations = releases = 0; wiped_bytes = allocated_bytes = 0;
    reject_workspace = reject_record = false; cut_write = -1; console_error_at = 0;
}
static unsigned chosen_batch(bool available) { return !old_journal && available ? 32u : 8u; }
static void released(void) {
    assert(!workspace_live && allocations == releases && wiped_bytes == allocated_bytes);
    assert(nand_optional_mock.state == 0);
}
static void healthy(const char* directory, unsigned available, bool emmc, unsigned pages,
                    uint32_t config, unsigned records) {
    journal_setup(emmc, pages, config, available);
    uint8_t original[256][528], data[528]; memcpy(original, model.flash, sizeof(original));
    char leaf[96], trace[112], path[64];
    const char* mode = available == 2 ? "compact" : available ? "available" : "refused";
    snprintf(leaf, sizeof(leaf), "%s_%s_%u_%u.undo", mode, emmc ? "eMMC" : "NAND", pages, records);
    snprintf(trace, sizeof(trace), "%s.save.trace", leaf); begin_trace(directory, trace);
    ZfHost* host = start(true);
    for(unsigned i = 0; i < records; ++i) {
        payload(data, i); assert(!zf_host_command(host, emmc ? 0x57 : 3, emmc ? emmc_page(i) : i * pages, data)); released();
    }
    end_trace(); unsigned batch = emmc ? 8u : chosen_batch(available);
    bool whole = !emmc && complete_journal && available == 1 && pages == 32;
    unsigned requests = emmc || whole ? 1u : pages / batch + 2u;
    assert(model.sd_reads == records * (requests+2) + HeaderReads + 1);
    assert(model.sd_read_bytes == (uint64_t)records * (36u + pages * (emmc ? 512u : 528u)) + 24u * HeaderReads + 128u + (32u + 256u) * records);
    assert(model.sd_writes == 2u + records * (requests+1));
    assert(model.sd_syncs == 2u * records + 2u && seeks == 5u * records + HeaderReads + 2);
    assert(model.reads == (emmc ? 3u : 3u * pages + 5u) * records);
    assert(model.writes == records && model.erases == (emmc ? 0u : records));
    unsigned expected_allocs = !old_journal && available && !emmc ? records : 0;
    assert(allocations == expected_allocs && attempts == expected_allocs);
    assert(wiped_bytes == (uint64_t)expected_allocs * (whole ? RecordBytes : WorkspaceBytes));
    snprintf(path, sizeof(path), "%s", zf_host_journal(host)); zf_host_free(host); dump_image(directory, leaf);
    printf("JOURNAL,%s,%s,%u,%u,%u,%u,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%s\n",
           mode, emmc ? "eMMC" : "NAND", pages, records, batch,
           model.sd_reads, (unsigned long long)model.sd_read_bytes, model.sd_writes, model.sd_syncs,
           seeks, model.reads, model.writes, model.erases, allocations, releases,
           (unsigned long long)wiped_bytes, leaf);
    unsigned saved_allocations = allocations;
    reset_io(); assert(recover(path) && !memcmp(original, model.flash, sizeof(original)));
    assert(allocations == saved_allocations); released();
}
static void failed_write_checked(ZfHost* host, uint8_t data[528]) {
    assert(zf_host_command(host, 3, 0, data) && !model.writes && !model.erases && zf_host_error(host)); released();
    unsigned reads = model.sd_reads, writes = model.sd_writes, a = attempts;
    assert(zf_host_command(host, 3, 0, data) && model.sd_reads == reads && model.sd_writes == writes && attempts == a);
    zf_host_free(host); released();
}
static unsigned fault_writes, fault_reads, fault_syncs, fault_seeks, short_reads, short_writes, console_faults, cancel_faults;
static void faults_for(unsigned pages, uint32_t config, unsigned available) {
    unsigned batch = chosen_batch(available), chunks = pages / batch;
    bool whole = complete_journal && available == 1 && pages == 32;
    uint8_t data[528]; payload(data, 0); ZfHost* host;
    for(unsigned kind = 0; kind < 4; ++kind) {
        unsigned count = kind == 0 ? (whole ? 2u : chunks + 3u) : kind == 1 ? (whole ? 1u : chunks + 2u) : 2u;
        if(kind == 1 || kind == 3) count += HeaderReads;
        for(unsigned call = 0; call < count; ++call) {
            journal_setup(false, pages, config, available); host = start(true);
            if(kind == 0) { model.write_fail = (int)call; ++fault_writes; }
            else if(kind == 1) { model.read_fail = (int)call; ++fault_reads; }
            else if(kind == 2) { model.sync_fail = (int)call; ++fault_syncs; }
            else { seek_fail = (int)call; ++fault_seeks; }
            failed_write_checked(host, data);
        }
    }
    /* Exhaust all short lengths of the largest request on32-page geometry;
     * include record/header/footer cuts and first/middle/last batch boundaries. */
    for(unsigned writing = 0; writing < 2; ++writing) {
        unsigned calls[5] = {writing ? 2u : 1u, writing ? 1u : 0u, chunks + (writing ? 2u : 1u),
                             writing ? 2u + chunks / 2u : 1u + chunks / 2u, writing ? chunks + 1u : chunks};
        if(whole) calls[0] = writing ? 1u : 0u;
        if(!writing) for(unsigned i = 0; i < COUNT_OF(calls); ++i) calls[i] += HeaderReads;
        for(unsigned selected = 0; selected < (whole ? 1u : 5u); ++selected) {
            if(selected >= 3 && (calls[selected] == calls[0] || calls[selected] == calls[selected-1])) continue;
            unsigned size = whole ? RecordBytes : selected == 1 ? 4u : selected == 2 ? 32u : batch * 528u;
            unsigned limit = pages == 32 && selected <= 2 ? size : 8u;
            const unsigned boundaries[] = {0, 1, 527, 528, 529, size / 2u, size > 1 ? size - 2u : 0, size - 1u};
            for(unsigned cut = 0; cut < limit; ++cut) {
                unsigned returned = limit == size ? cut : boundaries[cut]; if(returned >= size) continue;
                journal_setup(false, pages, config, available); host = start(true);
                if(writing) { cut_write = (int)calls[selected]; cut_write_bytes = (uint16_t)returned; ++short_writes; }
                else { short_at = (int)calls[selected]; short_bytes = (uint16_t)returned; ++short_reads; }
                failed_write_checked(host, data);
            }
        }
    }
    for(unsigned cut = 0; cut < 24u; ++cut) {
        journal_setup(false, pages, config, available); host = start(true);
        cut_write = 0; cut_write_bytes = (uint16_t)cut; ++short_writes;
        failed_write_checked(host, data);
        if(HeaderReads) {
            journal_setup(false, pages, config, available); host = start(true);
            short_at = 0; short_bytes = (uint16_t)cut; ++short_reads;
            failed_write_checked(host, data);
        }
    }
    for(unsigned call = 1; call <= 3u * pages + 1u; ++call) {
        journal_setup(false, pages, config, available); host = start(true); console_error_at = call;
        assert(zf_host_command(host, 3, 0, data) && zf_host_error(host)); released();
        unsigned writes = model.writes, erases = model.erases, a = attempts;
        assert(zf_host_command(host, 3, 0, data) && model.writes == writes && model.erases == erases && attempts == a);
        zf_host_free(host); ++console_faults;
    }
    for(unsigned stop = 1; stop <= 3u * pages + chunks + 5u; ++stop) {
        journal_setup(false, pages, config, available); host = start(true); poll_calls = 0; poll_target = stop;
        zf_host_set_cancel_check(host, cancel_on_poll, NULL);
        assert(zf_host_command(host, 3, 0, data) && poll_calls == stop);
        assert(model.reads == cancelled_reads && model.writes == cancelled_writes && model.erases == cancelled_erases);
        released(); zf_host_free(host); ++cancel_faults;
    }
    journal_setup(false, pages, config, available); host = start(true); model.corrupt_footer = true;
    failed_write_checked(host, data);
}
static void guard_cases(void) {
    const size_t blocks[] = {0, WorkspaceBytes, GuardThreshold - 1u, GuardThreshold,
                             RecordThreshold - 1u, RecordThreshold, SIZE_MAX};
    for(unsigned i = 0; i < COUNT_OF(blocks); ++i) {
        journal_setup(false, 32, 0x1198010, true); nand_optional_mock.max_block = blocks[i];
        ZfHost* host = start(true); uint8_t data[528]; payload(data, 0);
        assert(!zf_host_command(host, 3, 0, data)); released();
        assert(attempts == (!old_journal && blocks[i] >= GuardThreshold ? 1u : 0u));
        unsigned reads = old_journal || blocks[i] < GuardThreshold ? 6u :
                         complete_journal && blocks[i] >= RecordThreshold ? 1u : 3u;
        assert(model.sd_reads == reads + HeaderReads + 3);
        assert(wiped_bytes == (reads == 1 ? RecordBytes : reads == 3 ? WorkspaceBytes : 0u));
        unsigned saved_attempts = attempts, saved_writes = model.sd_writes;
        assert(!zf_host_command(host, 3, 1, data) && attempts == saved_attempts && model.sd_writes == saved_writes);
        zf_host_free(host);
    }
    journal_setup(false, 32, 0x1198010, true); reject_workspace = true;
    ZfHost* host = start(true); uint8_t data[528]; payload(data, 0);
    assert(!zf_host_command(host, 3, 0, data) && model.sd_reads == 9u + HeaderReads && !allocations && !releases);
    assert(attempts == (old_journal ? 0u : complete_journal ? 2u : 1u)); zf_host_free(host);
    journal_setup(false, 32, 0x1198010, true); reject_record = true; host = start(true);
    assert(!zf_host_command(host, 3, 0, data)); released();
    assert(model.sd_reads == (old_journal ? 6u : 3u) + HeaderReads + 3);
    assert(attempts == (old_journal ? 0u : complete_journal ? 2u : 1u)); zf_host_free(host);
    journal_setup(false, 32, 0x1198010, true); host = start(false);
    assert(!zf_host_command(host, 2, 0, data) && !attempts && !allocations); zf_host_free(host);
}
int main(int argc, char** argv) {
    assert(argc == 2 && !journal_base_checks_main(argc, argv));
    puts("JOURNAL,mode,media,block_pages,records,batch,save_reads,save_read_bytes,save_writes,syncs,seeks,console_reads,programs,erases,allocations,releases,wiped_bytes,journal_file");
    for(unsigned available = 0; available < 2; ++available) {
        const unsigned counts[] = {1, 2, 8, 32, 65, 129};
        for(unsigned i = 0; i < COUNT_OF(counts); ++i) healthy(argv[1], available, true, 1, 0xc0462002, counts[i]);
        healthy(argv[1], available, false, 32, 0x1198010, 1); healthy(argv[1], available, false, 256, 0x8a3020, 1);
        healthy(argv[1], available, false, 512, 0x8a3030, 1);
        for(unsigned n = 2; n <= 15; n = n == 2 ? 7 : 15) { healthy(argv[1], available, false, 32, 0x1198010, n); if(n == 15) break; }
        faults_for(32, 0x1198010, available); faults_for(256, 0x8a3020, available); faults_for(512, 0x8a3030, available);
    }
    const unsigned compact_records[] = {1, 2, 7, 15};
    for(unsigned i = 0; i < COUNT_OF(compact_records); ++i)
        healthy(argv[1], 2, false, 32, 0x1198010, compact_records[i]);
    faults_for(32, 0x1198010, 2);
    guard_cases();
    printf("Journal faults: writes=%u reads=%u syncs=%u seeks=%u short_reads=%u short_writes=%u console=%u cancel=%u guard=10\n",
           fault_writes, fault_reads, fault_syncs, fault_seeks, short_reads, short_writes, console_faults, cancel_faults);
    return 0;
}
