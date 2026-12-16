/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_probe.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { Smc = 0x11f8, Entry = 0x8000, Update = 0x70000, BigUpdate = 0x80000, Cg = 0x4560 };

typedef struct {
    unsigned layout, reads, fail_at;
    uint32_t bad_ecc, marked;
    uint64_t bytes;
    bool ambiguous;
    uint8_t payload[BigUpdate + 0x20000 + 0x4600];
} Fixture;

static void be32(uint8_t* p, uint32_t value) {
    for(unsigned i = 0; i < 4; ++i) p[i] = value >> (24 - 8 * i);
}

static void setup(Fixture* f, unsigned mib, unsigned layout) {
    memset(f, 0, sizeof(*f));
    f->layout = layout;
    f->bad_ecc = f->marked = UINT32_MAX;
    f->bytes = (uint64_t)mib * 2048 * (layout == 3 ? 512 : 528);
    uint8_t* h = f->payload;
    be32(h, 0xff4f1234);
    be32(h + 8, Entry);
    be32(h + 0x78, 0x200);
    be32(h + 0x7c, Smc);
    /* Fixed test vector for Trinity SMC 3.11 after 256 zero bytes. */
    h[Smc + 0x100] = 0x12;
    h[Smc + 0x101] = 0x18;
    h[Smc + 0x102] = 0xec;
    for(unsigned i = 0; i < 4; ++i) {
        uint8_t* b = h + Entry + i * 32;
        b[0] = 'C';
        b[1] = "BBDE"[i];
        b[3] = 50 + i;
        be32(b + 12, 17); /* The next stage starts at the aligned boundary. */
    }
}

static void patch_slots(Fixture* f, bool big) {
    uint32_t base = big ? BigUpdate : Update;
    uint32_t stride = big ? 0x20000 : 0x10000;
    be32(f->payload + 0x64, base);
    be32(f->payload + 0x68, 0x00020712); /* Only the upper half is the slot count. */
    be32(f->payload + 0x70, stride);
    for(unsigned i = 0; i < 2; ++i) {
        uint8_t* b = f->payload + base + i * stride;
        unsigned build = i ? 17511 : 17559;
        be32(b, 0x43460000 | build);
        be32(b + 12, Cg - 7); /* CG follows the 16-byte aligned CF size. */
        be32(b + Cg, 0x43470000 | build);
        be32(b + Cg + 12, 0x77a76); /* The CG payload exceeds its slot. */
    }
}

/* Generate ECC independently with the bitwise recurrence. */
static void ecc(uint8_t* page) {
    uint32_t value = 0;
    for(unsigned i = 0; i < 0x1066; ++i) {
        value ^= 1 ^ ((page[i / 8] >> (i % 8)) & 1);
        if(value & 1) value ^= 0x6954559;
        value >>= 1;
    }
    value = ~value;
    page[524] = (page[524] & 63) | (value << 6);
    for(unsigned i = 0; i < 3; ++i) page[525 + i] = value >> (2 + i * 8);
}

static bool read_sample(void* ctx, uint32_t off, void* out, size_t bytes) {
    Fixture* f = ctx;
    assert((uint64_t)off + bytes <= f->bytes && bytes <= 528);
    ++f->reads;
    assert(f->reads <= 81); /* 62 layout, header, SMC, six boot stages and four update headers. */
    if(f->fail_at == f->reads) return false;
    if(f->layout == 3) {
        assert((uint64_t)off + bytes <= sizeof(f->payload));
        memcpy(out, f->payload + off, bytes);
        return true;
    }
    assert(off % 528 == 0 && bytes == 528);
    uint8_t* raw = out;
    uint32_t page = off / 528;
    memset(raw, 0xff, bytes);
    if(page * 512 < sizeof(f->payload)) memcpy(raw, f->payload + page * 512, 512);
    unsigned id = page / (f->layout == 2 ? 256 : 32);
    unsigned at = f->layout && !(f->ambiguous && id % 2) ? 513 : 512;
    raw[at] = id;
    raw[at + 1] = id >> 8;
    if(f->marked == page) raw[f->layout == 2 ? 512 : 517] = 0;
    ecc(raw);
    if(f->bad_ecc == page) raw[4] ^= 1;
    return true;
}

static void verify(unsigned mib, unsigned layout) {
    static Fixture f;
    setup(&f, mib, layout);
    patch_slots(&f, layout == 2 || mib > 64);
    unsigned pages = mib * 2048;
    const char* board = zf_probe_board(read_sample, &f, pages, layout);
    assert(board && !strcmp(board, "Trinity") && f.reads <= 3);
    f.reads = 0;
    f.fail_at = 2;
    assert(!zf_probe_board(read_sample, &f, pages, layout));
    f.fail_at = f.reads = 0;
    if(layout != 3) {
        f.bad_ecc = Smc / 512;
        assert(!zf_probe_board(read_sample, &f, pages, layout));
        f.bad_ecc = UINT32_MAX;
        f.reads = 0;
    }
    ZfProbe p;
    assert(zf_probe(read_sample, &f, f.bytes, &p));
    assert(p.image.data_bytes == (uint64_t)mib << 20 && p.image.file_bytes == f.bytes);
    assert(p.have_layout && p.layout == layout && !p.ecc_error);
    assert(p.have_header && p.header.build == 0x1234);
    assert(p.have_smc && !strcmp(p.smc.family_name, "Trinity") &&
           p.smc.major == 3 && p.smc.minor == 11);
    assert(p.boot_count == 4 && !strcmp(p.boot[1].name, "CB") &&
           p.boot[2].build == 52 && !strcmp(p.boot[3].name, "CE"));
    assert(p.cf[0] == 17559 && p.cg[0] == 17559 && p.cf[1] == 17511 && p.cg[1] == 17511);
    unsigned reads = f.reads;
    for(unsigned i = 1; i <= reads; ++i) {
        f.reads = 0;
        f.fail_at = i;
        assert(!zf_probe(read_sample, &f, f.bytes, &p));
        assert(f.reads == i && !p.have_header && !p.have_smc && !p.boot_count &&
               !p.cf[0] && !p.cg[0] && !p.cf[1] && !p.cg[1]);
    }
}

static void check_slots(Fixture* f, unsigned cf0, unsigned cg0, unsigned cf1, unsigned cg1) {
    ZfProbe p;
    f->reads = 0;
    assert(zf_probe(read_sample, f, f->bytes, &p));
    assert(p.have_header && p.have_smc && p.boot_count == 4);
    assert(p.cf[0] == cf0 && p.cg[0] == cg0 && p.cf[1] == cf1 && p.cg[1] == cg1);
}

static void verify_updates(Fixture* f) {
    setup(f, 48, 3);
    uint8_t* h = f->payload;
    check_slots(f, 0, 0, 0, 0);
    unsigned normal = f->reads;
    patch_slots(f, false);
    be32(h + 0x70, 0); /* Default stride. */
    check_slots(f, 17559, 17559, 17511, 17511);
    assert(f->reads == normal + 4);
    h[0x69] = 1;
    check_slots(f, 17559, 17559, 0, 0);
    assert(f->reads == normal + 2);
    h[0x68] = 1; /* Invalid BE16 count, not just its low byte. */
    check_slots(f, 0, 0, 0, 0);
    assert(f->reads == normal);
    patch_slots(f, false);
    be32(h + 0x64, Update + 1);
    check_slots(f, 0, 0, 0, 0);
    assert(f->reads == normal);
    be32(h + 0x64, 0xfffffff0);
    check_slots(f, 0, 0, 0, 0);
    be32(h + 0x64, Update);
    be32(h + 0x70, 0x80000000);
    check_slots(f, 0, 0, 0, 0);
    patch_slots(f, false);
    be32(h + 0x70, 0x10010);
    check_slots(f, 0, 0, 0, 0);
    assert(f->reads == normal);
    patch_slots(f, false);
    be32(h + Update + 12, 16);
    check_slots(f, 0, 0, 17511, 17511);
    patch_slots(f, false);
    h[Update] = 'S';
    check_slots(f, 0, 0, 17511, 17511);
    h[Update] = 'C';
    h[Update + Cg + 1] = 'F';
    check_slots(f, 17559, 0, 17511, 17511);
    patch_slots(f, false);
    be32(h + Update + Cg, 0x43470000 | 17489);
    check_slots(f, 17559, 17489, 17511, 17511);
    be32(h + Update + Cg + 12, 48u << 20);
    check_slots(f, 17559, 0, 17511, 17511);
    be32(h + Update + 12, 0x10001);
    check_slots(f, 0, 0, 17511, 17511);
    setup(f, 16, 1);
    patch_slots(f, false);
    f->marked = Update / 512;
    check_slots(f, 0, 0, 17511, 17511);
    f->marked = UINT32_MAX;
    f->bad_ecc = (Update + Cg) / 512;
    check_slots(f, 17559, 0, 17511, 17511);
}

int main(void) {
    verify(16, 0);
    verify(16, 1);
    verify(64, 1);
    verify(64, 2);
    verify(256, 2);
    verify(512, 2);
    verify(16, 3);
    verify(48, 3);
    verify(256, 3);
    static Fixture f;
    verify_updates(&f);
    ZfProbe p;
    setup(&f, 16, 1);
    assert(!zf_probe(NULL, &f, f.bytes, &p));
    assert(!zf_probe(read_sample, &f, f.bytes, NULL));
    assert(!zf_probe(read_sample, &f, f.bytes - 1, &p) && !f.reads);
    f.bad_ecc = 0;
    assert(zf_probe(read_sample, &f, f.bytes, &p) && p.ecc_error &&
           !p.have_header && !p.have_smc && !p.boot_count);
    setup(&f, 16, 1);
    f.bad_ecc = Smc / 512 + 1;
    assert(zf_probe(read_sample, &f, f.bytes, &p) && p.ecc_error &&
           p.have_header && !p.have_smc && p.boot_count == 4);
    setup(&f, 16, 1);
    f.marked = Entry / 512;
    assert(zf_probe(read_sample, &f, f.bytes, &p) && !p.boot_count && p.have_smc);
    setup(&f, 16, 1);
    f.ambiguous = true;
    assert(zf_probe(read_sample, &f, f.bytes, &p) && !p.have_layout && !p.ecc_error);
    setup(&f, 16, 1);
    for(unsigned i = 4; i < 8; ++i)
        memcpy(f.payload + Entry + i * 32, f.payload + Entry, 32);
    assert(zf_probe(read_sample, &f, f.bytes, &p) && p.boot_count == 6);
    setup(&f, 48, 3);
    be32(f.payload + 0x7c, UINT32_MAX - 1);
    be32(f.payload + 8, 48u * 1024 * 1024 - 8);
    assert(zf_probe(read_sample, &f, f.bytes, &p) && f.reads == 1 &&
           p.have_header && !p.have_smc && !p.boot_count);
    setup(&f, 48, 3);
    memset(f.payload + Smc, 0, 0x103);
    be32(f.payload + Entry + 12, UINT32_MAX);
    assert(zf_probe(read_sample, &f, f.bytes, &p) && !p.have_smc && !p.boot_count);
    setup(&f, 48, 3);
    f.payload[0] = 0;
    assert(zf_probe(read_sample, &f, f.bytes, &p) && !p.have_header && !p.boot_count);
    puts("Offline probe passed for raw, stripped and eMMC images, bounded I/O and metadata faults");
    return 0;
}
