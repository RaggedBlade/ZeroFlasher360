/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_import.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    Healthy, BadSourceSize, BadSourceOffset, BadTargetSize, BadTargetOffset,
    BadTargetMagic, FirstChanged, LastChanged, BlankZero, BlankFF, BadEcc, BadMarker
} Fault;

typedef struct {
    unsigned sector, layout, reads, fail_at, target_reads, cancel;
    Fault fault;
} Fixture;

static void be32(uint8_t* data, uint32_t value) {
    for(unsigned i = 0; i < 4; ++i) data[i] = value >> (24 - 8 * i);
}

/* No dumps or device data. Generate a sparse physical image and double-check
 * that reads of both media are aligned and limited to expected page ranges. */
static bool read_page(void* ctx, NandProgramInput input, uint32_t offset, void* out, size_t n) {
    Fixture* f = ctx;
    assert(input == NandProgramSource || input == NandProgramTarget);
    assert(n == f->sector && !(offset % f->sector));
    bool target = input == NandProgramTarget;
    unsigned page = offset / f->sector;
    assert(page < 8192);
    if(target) {
        assert(!page || (page >= 32 && page < 64));
        ++f->target_reads;
    }
    ++f->reads;
    assert(f->reads < 160);
    if(f->reads == f->fail_at) return false;
    uint8_t* data = out;
    memset(data, 0, n);
    if(!page) {
        /* An external build can have a different header version from the
         * original console. The console-specific region must still match. */
        be32(data, !target ? 0xff4f1234 : f->fault == BadTargetMagic ? 0 : 0xff4f1233);
        be32(data + 8, 0x8000);
        be32(data + 0x60, 0x4000);
        be32(data + 0x6c, 0x4000);
        be32(data + 0x78, 0x200);
        be32(data + 0x7c, 0x1ff8);
        if(f->fault == (target ? BadTargetSize : BadSourceSize)) data[0x63] ^= 1;
        if(f->fault == (target ? BadTargetOffset : BadSourceOffset)) data[0x6c] ^= 1;
    } else if(page == 16) {
        /* Known SMC 3.11 metadata vector, split from the previous page. */
        data[248] = 0x12;
        data[249] = 0x18;
        data[250] = 0xec;
    } else if(page == 64) {
        be32(data, 0x43420032);
        be32(data + 12, 16);
    } else if(page >= 32 && page < 64) {
        memset(data, f->fault == BlankFF ? 255 : f->fault == BlankZero ? 0 : page, 512);
        if(target && page == 32 && f->fault == FirstChanged) data[0] ^= 1;
        if(target && page == 63 && f->fault == LastChanged) data[511] ^= 1;
    }
    if(n == 528) {
        memset(data + 512, 0xff, 16);
        unsigned at = f->layout ? 513 : 512;
        data[at] = page / (f->layout == 2 ? 256 : 32);
        data[at + 1] = 0;
        if(target) data[520] = 0; /* Different spare data is allowed. */
        if(target && page == 32 && f->fault == BadMarker) data[517] = 0;
        nand_ecc_update(data);
        if(target && page == 63 && f->fault == BadEcc) data[524] ^= 0x80;
    }
    return true;
}

static bool progress(void* ctx, NandProgramStage stage, uint32_t done, uint32_t total) {
    Fixture* f = ctx;
    assert(stage == NandProgramValidate && done <= total);
    return !f->cancel || done != f->cancel;
}

static void run(unsigned mib, unsigned layout, uint32_t config) {
    Fixture f = {.sector = layout == 3 ? 512 : 528, .layout = layout};
    NandProgramIo io = {.context = &f, .read = read_page, .progress = progress};
    ZfProbe p = {
        .layout = layout, .have_header = true, .have_layout = true, .have_smc = true,
        .header = {.valid_magic = true, .build = 0x1234, .entry = 0x8000,
                   .smc_offset = 0x1ff8, .smc_size = 0x200},
        .smc = {.family = 5, .major = 3, .minor = 11},
        .boot_count = 1, .boot = {{.name = "CB", .build = 50, .size = 16, .aligned_size = 16}},
    };
    uint64_t bytes = (uint64_t)mib * 2048 * f.sector;
    assert(nand_image_detect(bytes, &p.image));
    assert(zf_import_candidate(&p));
    assert(!zf_import_check(&p, &io, config, bytes));
    assert(f.target_reads == 33);
    unsigned reads = f.reads;
    for(unsigned n = 1; n <= reads; ++n) {
        f.reads = 0;
        f.fail_at = n;
        assert(zf_import_check(&p, &io, config, bytes));
        assert(f.reads == n);
    }
    f.fail_at = 0;
    for(Fault fault = BadSourceSize; fault <= BadMarker; ++fault) {
        if(fault == BadMarker && layout > 1) continue;
        if(fault == BadEcc && layout == 3) continue;
        f.fault = fault;
        f.reads = 0;
        assert(zf_import_check(&p, &io, config, bytes));
    }
    f.fault = Healthy;
    f.cancel = 5;
    f.reads = 0;
    assert(zf_import_check(&p, &io, config, bytes));
    f.cancel = 0;
    f.reads = f.target_reads = 0;
    assert(zf_import_check(&p, &io, config, bytes - 1));
    assert(zf_import_check(&p, &io, 0, bytes));
    assert(zf_import_check(&p, NULL, config, bytes));
    if(layout == 1) {
        assert(zf_import_check(&p, &io, 0x01198010, bytes)); /* wrong spare layout */
        assert(zf_import_check(&p, &io, 0x01198030, bytes)); /* partial NAND */
    }
    assert(!f.reads);
    ZfProbe changed = p;
    changed.boot[0].build++;
    assert(zf_import_check(&changed, &io, config, bytes));
    f.reads = 0;
    changed = p;
    changed.cf[1] = 17559;
    assert(zf_import_check(&changed, &io, config, bytes));
    f.reads = 0;
    changed = p;
    changed.cg[0] = 17559;
    assert(zf_import_check(&changed, &io, config, bytes));
    f.reads = 0;
    changed = p;
    changed.header.flags++;
    assert(zf_import_check(&changed, &io, config, bytes));
    f.reads = 0;
    changed = p;
    changed.smc.family = 4;
    assert(zf_import_check(&changed, &io, config, bytes));
    assert(!f.target_reads);
    p.ecc_error = true;
    assert(!zf_import_candidate(&p));
    p.ecc_error = false;
    p.boot[0].name[0] = 'S';
    assert(zf_import_candidate(&p));
    p.boot[0].name[1] = 'D';
    assert(!zf_import_candidate(&p));
    p.boot[0].name[1] = 'B';
    p.have_smc = false;
    assert(!zf_import_candidate(&p));
    p.have_smc = true;
    p.have_layout = false;
    assert(!zf_import_candidate(&p));
    p.have_layout = true;
    p.layout = 2;
    assert(nand_image_detect(64u * 2048 * 528, &p.image));
    assert(!zf_import_candidate(&p));
    p.layout = 3;
    assert(nand_image_detect(16u << 20, &p.image));
    assert(!zf_import_candidate(&p));
}

int main(void) {
    assert(!zf_import_candidate(NULL));
    run(16, 0, 0x01198010);
    run(16, 1, 0x00023010);
    run(256, 2, 0x008a3020);
    run(48, 3, 0xc0462002);
    puts("Offline import checks passed for matching and rejected images and all read faults");
    return 0;
}
