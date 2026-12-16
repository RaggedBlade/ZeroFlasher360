/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_files.h"
#include "../zf_import.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Sparse, read-only flash image and one independently mutable receipt. */
enum { Raw = 32768 * 528, Emmc = 48 << 20 };
static enum {
    Good, ImageOpen, Seek, ShortImage, ImageStatus, ImageResize, ImageClose,
    Stat, ReceiptOpen, ShortReceipt, ReceiptStatus, ReceiptSize, ReceiptClose,
    ShortWrite, Sync, WriteClose, ReadbackMismatch,
} fault;
static Storage storage;
static File handle;
static FuriString sidecar;
static FS_Error status;
static ZfReceipt disk;
static bool exists, allocated, saving, candidate = true;
static unsigned bytes = Raw, opens, writes, imports;
static bool metadata, mismatch, pending_capture;
static int raw_layout = -1;

FS_Error storage_common_rename_safe(Storage* s, const char* from, const char* to) {
    (void)s; (void)from; (void)to;
    assert(false);
    return FSE_ERROR;
}
FS_Error storage_common_remove(Storage* s, const char* path) {
    (void)s; (void)path;
    assert(false);
    return FSE_ERROR;
}

FuriString* furi_string_alloc_printf(const char* format, ...) {
    va_list args;
    va_start(args, format);
    int n = vsnprintf(sidecar.text, sizeof(sidecar.text), format, args);
    va_end(args);
    assert(n > 0 && (size_t)n < sizeof(sidecar.text));
    return &sidecar;
}
const char* furi_string_get_cstr(const FuriString* s) { return s->text; }
void furi_string_free(FuriString* s) { assert(s == &sidecar); }
File* storage_file_alloc(Storage* s) {
    assert(s == &storage && !allocated);
    allocated = true;
    return &handle;
}
void storage_file_free(File* f) { assert(!f->open && allocated); allocated = false; }
FS_Error storage_common_stat(Storage* s, const char* path, void* info) {
    assert(s == &storage && !info);
    if(strstr(path,".part"))return pending_capture?FSE_OK:FSE_NOT_EXIST;
    assert(strstr(path,".verified"));
    return fault == Stat ? FSE_ERROR : exists ? FSE_OK : FSE_NOT_EXIST;
}
FS_Error storage_file_get_error(File* f) { assert(f == &handle); return status; }
bool storage_file_open(File* f, const char* path, int mode, int how) {
    ++opens;
    status = FSE_OK;
    *f = (File){.sidecar = strstr(path, ".verified") != NULL, .converted = mode == FSAM_WRITE};
    if(f->converted) {
        assert(saving && f->sidecar && how == FSOM_CREATE_NEW);
        if(exists) return false;
        exists = true;
    } else {
        assert(mode == FSAM_READ && how == FSOM_OPEN_EXISTING);
        if(f->sidecar ? !exists || fault == ReceiptOpen : fault == ImageOpen) return false;
    }
    f->open = true;
    return true;
}
bool storage_file_close(File* f) {
    f->open = false;
    return fault != (f->converted ? WriteClose : f->sidecar ? ReceiptClose : ImageClose);
}
uint64_t storage_file_size(File* f) {
    assert(f->open);
    if(f->sidecar) return sizeof(disk) - (fault == ReceiptSize);
    return bytes + (fault == ImageResize && f->position);
}
bool storage_file_seek(File* f, uint32_t off, bool absolute) {
    assert(f->open && !f->sidecar && absolute);
    f->position = off;
    return fault != Seek;
}
size_t storage_file_read(File* f, void* out, size_t n) {
    assert(f->open && !f->converted);
    if(f->sidecar) {
        assert(n == sizeof(disk));
        memcpy(out, &disk, n);
        if(fault == ReadbackMismatch) ((uint8_t*)out)[n-1] ^= 1;
        if(fault == ReceiptStatus) status = FSE_ERROR;
        return n - (fault == ShortReceipt);
    }
    assert(f->position + n <= bytes && n <= 528);
    memset(out, 0xff, n);
    if(raw_layout >= 0) {
        assert(n == 528 && !(f->position % 528));
        uint8_t* p = out;
        unsigned page = f->position / 528;
        unsigned block = page / (raw_layout == 2 ? 256 : 32);
        unsigned at = raw_layout ? 513 : 512;
        p[at] = block;
        p[at + 1] = block >> 8;
        memset(p, 0, 512);
        if(!page) {
            p[0] = 0xff; p[1] = 0x4f;
            p[0x7a] = 2; p[0x7e] = 0x10;
        } else if(page == 8) {
            p[0x100] = 0x12; p[0x101] = 0x18; p[0x102] = 0xec;
        }
        nand_ecc_update(p);
    } else if(metadata) {
        uint8_t* p = out;
        memset(p, 0, n);
        if(!f->position) {
            assert(n == 128);
            p[0] = 0xff; p[1] = 0x4f;
            p[0x65] = 7; p[0x69] = 2;
            p[0x7a] = 2; p[0x7e] = 0x10;
        } else if(f->position == 0x1000) {
            assert(n == 0x103);
            p[0x100] = 0x12; p[0x101] = 0x18; p[0x102] = 0xec;
        } else {
            assert(n == 16);
            bool cg = (f->position & 0xffff) == 0x400;
            p[0] = 'C'; p[1] = cg ? 'G' : 'F';
            p[2] = 0x44; p[3] = f->position < 0x80000 ? 0x97 : 0x67;
            if(mismatch && cg) ++p[3];
            p[14] = 4;
        }
    }
    f->position += n;
    if(fault == ImageStatus) status = FSE_ERROR;
    return n - (fault == ShortImage);
}
size_t storage_file_write(File* f, const void* in, size_t n) {
    assert(saving && f->open && f->converted && f->sidecar && n == sizeof(disk));
    ++writes;
    memcpy(&disk, in, n);
    return n - (fault == ShortWrite);
}
bool storage_file_sync(File* f) { assert(f->open && f->converted); return fault != Sync; }

/* Deliberately permissive import stubs expose any accidental fallback. */
bool zf_import_candidate(const ZfProbe* p) { assert(p); return candidate; }
const char* zf_import_check(const ZfProbe* p, const NandProgramIo* io, uint32_t config, uint64_t n) {
    assert(p->image.file_bytes == n && io && config);
    ++imports;
    return NULL;
}

static ZfFile view;
static void inspect(const char* path, ZfFileAction action) {
    assert(!zf_file_open(&storage, path, &view) && view.action == action);
    assert(!allocated && !writes && view.path == path && view.count > ZfVisibleRows && !view.first);
    if(action == ZfRestore) assert(!strcmp(view.lines[1], "Verified at backup"));
    else if(action == ZfImport) assert(!strcmp(view.lines[1], "BIN: verify to write"));
    else assert(!strncmp(view.lines[1], "View only", 9));
    zf_scroll(&view, -1); assert(!view.first);
    zf_scroll(&view, 1); assert(view.first == 1);
    zf_scroll(&view, 100); assert(view.first + ZfVisibleRows == view.count);
    zf_scroll(&view, -100); assert(!view.first);
    const char* reason = zf_file_block_reason(&view);
    assert((reason == NULL) == (action == ZfRestore || action == ZfImport));
    if(reason) {
        unsigned first = strcspn(reason, "\n");
        bool visible = false;
        for(unsigned i = 0; i < view.count; ++i)
            if(!strncmp(view.lines[i], reason, first)) visible = true;
        assert(visible);
        unsigned lines = 0;
        while(*reason) {
            size_t n = strcspn(reason, "\n");
            assert(n && n <= 20 && ++lines <= 3);
            reason += n;
            if(*reason) ++reason;
        }
    }
}

static void usb_geometry(void) {
    static const struct { unsigned mib, layout, early, late; } cases[] = {
        {16, 0, 0x01198010, 0x01198010}, {16, 1, 0x00023010, 0x00043000},
        {64, 0, 0x01198030, 0x01198030}, {64, 1, 0, 0}, {64, 2, 0, 0},
        {256, 2, 0x008a3020, 0x008c3020}, {512, 2, 0x00aa3020, 0x00ac3020},
    };
    const char* path = "/ext/Trinity.nand";
    assert(!zf_file_usb_config(NULL));
    assert(!zf_file_usb_config(&(ZfFile){0}));
    for(unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        bytes = cases[i].mib * 2048 * 528;
        raw_layout = cases[i].layout;
        inspect(path, ZfCompare);
        assert(view.probe.have_smc && view.probe.smc.family == 5);
        assert(view.probe.have_layout && view.probe.layout == raw_layout);
        unsigned before = opens;
        assert(zf_file_usb_config(&view) == cases[i].early);
        /* J-Runner variables.cs lists seven SMC families. The reader uses
         * the family only to choose between equivalent flash configurations. */
        for(unsigned family = 1; family <= 7; ++family) {
            view.probe.smc.family = family;
            unsigned config = family >= 6 ? cases[i].late : cases[i].early;
            assert(zf_file_usb_config(&view) == config);
            if(!config) continue;
            NandProgramPlan plan;
            assert(nand_program_plan(config, bytes, 0, &plan));
            assert(plan.pages == plan.total_pages && plan.pages == cases[i].mib * 2048u);
            assert(plan.sector == 528 && plan.layout == cases[i].layout && !plan.emmc);
        }
        assert(opens == before && !writes && !imports && view.action == ZfCompare && !view.receipt.config);
        if(cases[i].mib == 64 && raw_layout == 2)
            assert(strstr(zf_file_block_reason(&view), "Partial NAND"));
    }
    bytes = Raw;
    raw_layout = 1;
    exists = true;
    disk = (ZfReceipt){.config = 0x00043000, .evidence = {Raw, {1}}};
    inspect(path, ZfRestore);
    assert(zf_file_usb_config(&view) == 0x00043000); /* receipt overrides family hint */
    disk.config = 0x01198010;
    inspect(path, ZfRestore);
    assert(!zf_file_usb_config(&view)); /* config conflicts with observed spare layout */
    fault = ReceiptClose;
    inspect(path, ZfCompare);
    assert(zf_file_usb_config(&view) == 0x00023010); /* ignore unfinished receipt read */
    assert(strstr(zf_file_block_reason(&view), "Invalid"));
    fault = Good;
    exists = false;
    candidate = false;
    inspect("/ext/other.BIN", ZfCompare);
    assert(zf_file_usb_config(&view) == 0x00023010);
    assert(strstr(zf_file_block_reason(&view), "BIN"));
    candidate = true;
    raw_layout = -1;
}

int main(void) {
    assert(zf_image_candidate("a.BIN", Raw) && zf_image_candidate("b.nand", Raw));
    assert(zf_image_candidate("c.emmc", Emmc) && zf_image_candidate("c.bin", Emmc));
    assert(zf_image_candidate("view.bin", 16u << 20));
    assert(!zf_image_candidate("registers.bin", 544) && !zf_image_candidate("a.emmc", Raw));
    assert(!zf_image_candidate("._dump.bin", Raw) && !zf_image_candidate("x.nand.verified", Raw));
    assert(!zf_image_candidate("wrong.bin", Raw + 1) && !zf_image_candidate("partial.part", Raw));
    const char* bad[] = {NULL, "", "x.nand", "/int/x.bin", "/ext/../x.bin", "/ext/a\\b.nand",
                         "/ext/bad.nand.part", "/ext/a.bin.verified", "/ext/test", "/ext/dir.bin/x"};
    for(unsigned i = 0; i < sizeof(bad)/sizeof(*bad); ++i)
        assert(zf_file_open(&storage, bad[i], &view) && !view.path && !opens);
    const char* bin = "/ext/dumps/long-image-name-for-scroll-test.BIN";
    assert(!strcmp(ZF_ROOT, "/ext/apps_data/zeroflasher360"));
    const char* nand = ZF_ROOT "/mini_original_0001.nand";
    const char* emmc = "/ext/dump.emmc";
    ZfReceipt original = {.config = 0x01198010, .evidence = {Raw, {0x23, 0x42}}};
    const uint8_t* hash = original.evidence.sha256;
    NandProgramIo io = {0};
    for(fault = ImageOpen; fault <= ImageClose; ++fault)
        assert(zf_file_open(&storage, bin, &view) && !allocated && !view.path);
    fault = Good;
    bytes = 1024;
    assert(zf_file_open(&storage, bin, &view) && !allocated);
    usb_geometry();
    bytes = 16 << 20;
    inspect(bin, ZfInspect);
    assert(!zf_file_usb_config(&view) && strstr(zf_file_block_reason(&view), "spare bytes"));
    bytes = Raw;
    inspect(emmc, ZfInspect);
    assert(!zf_file_usb_config(&view) && strstr(zf_file_block_reason(&view), "Wrong file type"));
    inspect(nand, ZfCompare);
    assert(!zf_file_usb_config(&view) && strstr(zf_file_block_reason(&view), "Missing .verified"));
    assert(zf_file_check(&storage, &view, &io, original.config, bytes, hash));
    candidate = false;
    inspect(bin, ZfCompare);
    candidate = true;
    inspect(bin, ZfImport);
    assert(!zf_file_check(&storage, &view, &io, original.config, bytes, hash) && imports == 1);
    exists = true;
    disk = original;
    assert(zf_file_check(&storage, &view, &io, original.config, bytes, hash));
    for(fault = Stat; fault <= ReceiptClose; ++fault) inspect(bin, ZfCompare);
    fault = Good;
    disk.config = 0;
    inspect(bin, ZfCompare);
    disk = original;
    disk.evidence.bytes--;
    inspect(bin, ZfCompare);
    disk = original;
    // Browsing an old console folder still reads its original receipt in place.
    inspect("/ext/nand360/Xbox-0123456789ab/Original.nand", ZfRestore);
    assert(!strcmp(sidecar.text, "/ext/nand360/Xbox-0123456789ab/Original.nand.verified"));
    assert(!zf_file_check(&storage, &view, &io, original.config, bytes, hash));
    assert(!writes && !memcmp(&disk, &original, sizeof(disk)));
    inspect(nand, ZfRestore);
    assert(zf_file_usb_config(&view) == original.config);
    inspect(bin, ZfRestore);
    assert(!zf_file_check(&storage, &view, &io, original.config, bytes, hash));
    assert(zf_file_check(&storage, &view, &io, original.config ^ 1, bytes, hash));
    assert(zf_file_check(&storage, &view, &io, original.config, bytes-1, hash));
    assert(zf_file_check(&storage, &view, &io, original.config, bytes, (uint8_t[32]){0}));
    disk.evidence.sha256[31] ^= 1;
    assert(zf_file_check(&storage, &view, &io, original.config, bytes, disk.evidence.sha256));
    exists = false;
    assert(zf_file_check(&storage, &view, &io, original.config, bytes, hash) && imports == 1);
    bytes = Emmc;
    inspect(nand, ZfInspect);
    assert(!zf_file_usb_config(&view));
    inspect(emmc, ZfCompare);
    assert(zf_file_usb_config(&view) == 0xc0462002);
    assert(!strcmp(view.lines[3], "Kernel unknown"));
    assert(!zf_backup_label(&storage, "test.part", bytes));
    metadata = true;
    assert(!strcmp(zf_backup_label(&storage, "test.part", bytes), "Trinity"));
    assert(!zf_backup_label(&storage, "test.part", bytes - 1));
    inspect(emmc, ZfCompare);
    assert(!strcmp(view.lines[3], "Slot 1 kernel 17559"));
    assert(!strcmp(view.lines[4], "Slot 2 kernel 17511"));
    assert(!strcmp(view.lines[5], "Active slot unknown"));
    mismatch = true;
    inspect(emmc, ZfCompare);
    assert(!strcmp(view.lines[3], "Slot 1  CF 17559"));
    assert(!strcmp(view.lines[4], "Slot 1  CG 17560"));
    metadata = false;
    inspect(bin, ZfImport);
    assert(zf_file_usb_config(&view) == 0xc0462002);
    exists = true;
    disk = (ZfReceipt){.config = 0xc0462002u, .evidence = {Emmc, {1}}};
    inspect(emmc, ZfRestore);
    inspect(bin, ZfRestore);
    saving = true;
    assert(!zf_save_receipt(&storage, nand, &original) && !writes);
    for(fault = Stat; fault <= ReadbackMismatch; ++fault) {
        exists = false;
        assert(!zf_save_receipt(&storage, nand, &original) && !allocated);
    }
    fault = Good;
    exists = false;
    assert(zf_save_receipt(&storage, nand, &original) && !allocated);
    assert(!memcmp(&disk, &original, sizeof(disk)) && !strcmp(sidecar.text, ZF_ROOT "/mini_original_0001.nand.verified"));
    saving=false;exists=false;bytes=Emmc;
    pending_capture=true;
    assert(!zf_file_open(&storage,bin,&view) && view.verification_failed);
    assert(zf_file_block_reason(&view));
    assert(zf_file_check(&storage,&view,NULL,0xc0462002,Emmc,original.evidence.sha256));
    pending_capture=false;
    assert(!zf_file_open(&storage,bin,&view) && !view.verification_failed);
    puts("SD browsing, scrolling, receipt checks, read-only USB geometry and import isolation passed");
    return 0;
}
