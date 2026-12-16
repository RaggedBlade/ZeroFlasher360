/* SPDX-License-Identifier: GPL-2.0-only */
#define main inherited_host_tests
#define storage_file_sync fixture_file_sync
#define storage_file_size fixture_file_size
#include "test_host.c"
#undef storage_file_sync
#undef storage_file_size
#undef main

static int corrupt_header_byte = -1;
static unsigned corrupt_sync = 1;
static bool fail_size;
uint64_t storage_file_size(File* file) {
    return fail_size ? 0 : fixture_file_size(file);
}

bool storage_file_sync(File* file) {
    bool ok = fixture_file_sync(file);
    /* The storage acknowledgement succeeds, but the persisted header has a bad bit. */
    if(ok && model.sd_syncs == corrupt_sync && corrupt_header_byte >= 0)
        file->image->bytes[corrupt_header_byte] ^= 1;
    return ok;
}

int main(void) {
    uint8_t data[528]; memset(data, 0x55, sizeof(data));
    setup(false);
    ZfHost* host = start(true);
    assert(!zf_host_command(host, 3, 0, data));
    unsigned first_reads = model.sd_reads;
    uint64_t first_bytes = model.sd_read_bytes;
    assert(!zf_host_command(host, 3, 32, data));
    assert(model.sd_reads - first_reads == first_reads - 2);
    assert(model.sd_read_bytes - first_bytes == first_bytes - 152);
    zf_host_free(host); assert(!live_file_handles);
    for(corrupt_sync = 1; corrupt_sync <= 3; ++corrupt_sync)
    for(unsigned byte = 0; byte < 24; ++byte) {
        setup(false); corrupt_header_byte = (int)byte; host = start(true);
        uint32_t status = zf_host_command(host, 3, 0, data);
        if(!status || model.erases || model.writes) {
            fprintf(stderr, "Corrupt saved header byte %u authorized mutation: status=%08x erases=%u programs=%u\n",
                    byte, (unsigned)status, model.erases, model.writes);
            zf_host_free(host); return 1;
        }
        assert(zf_host_error(host));
        zf_host_free(host); assert(!live_file_handles);
    }
    setup(false); corrupt_header_byte = -1; fail_size = true; host = start(true);
    uint32_t status = zf_host_command(host, 3, 0, data);
    if(!status || model.erases || model.writes) {
        fprintf(stderr, "Failed journal size authorized mutation: status=%08x erases=%u programs=%u\n",
                (unsigned)status, model.erases, model.writes);
        zf_host_free(host); return 1;
    }
    zf_host_free(host); assert(!live_file_handles);
    puts("Journal header: one readback per journal, 72 corrupt-header/counter cases and failed size checked before NAND mutation");
    return 0;
}
