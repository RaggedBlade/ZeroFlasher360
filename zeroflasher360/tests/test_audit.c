/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_audit.h"
#include "../../app/nand_publish.h"
#include "../../tests/optional_alloc_mock.c"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
static Storage storage;
static bool fail_dir, cancel;
static unsigned issues;
static const char* root[] = {"Original.nand", "bad.emmc", "junk.part", "lost.nand",
    "Xbox-123456789abc", "Xbox-no", "small.nand", "mini_emmc_card_0001.bin", "modified.bin", NULL};
static const char* sub[] = {"Original.nand", "edited.bin", "bad.nand.verified", NULL};

File* storage_file_alloc(Storage* s) {assert(s==&storage);return calloc(1,sizeof(File));}
void storage_file_free(File* f) {assert(!f->open);free(f);}
bool storage_dir_open(File* f,const char* path) {
    f->source=!strcmp(path,ZF_ROOT);
    assert(f->source || !strcmp(path,ZF_ROOT "/Xbox-123456789abc"));
    return f->open=true;
}
bool storage_dir_read(File* f,FileInfo* info,char* name,uint16_t n) {
    const char* s=(f->source?root:sub)[f->position++];
    if(!s)return false;
    assert(strlen(s)<n);strcpy(name,s);
    info->flags=!strncmp(s,"Xbox-",5)?FSF_DIRECTORY:0;
    info->size=!strncmp(s,"mini",4)?544:1234;
    return true;
}
FS_Error storage_file_get_error(File* f) {assert(f->open);return fail_dir?FSE_ERROR:FSE_NOT_EXIST;}
bool storage_dir_close(File* f) {f->open=false;return true;}
bool nand_session_source_valid(const char* s) {return !strncmp(s,"/ext/",5);}
bool zf_folder_path(const char* s) {return !strcmp(s,ZF_ROOT "/Xbox-123456789abc");}
const char* zf_file_open(Storage* s,const char* p,ZfFile* f) {
    assert(s==&storage && !strstr(p,".part") && !strstr(p,".verified") && !strstr(p,"mini"));
    *f=(ZfFile){.path=p,.action=strstr(p,"modified")?ZfImport:ZfRestore,
        .invalid_receipt=strstr(p,"lost")!=NULL};
    f->probe.image.file_bytes=1234;
    return strstr(p,"small")?"Size error":NULL;
}
bool zf_receipt_matches(Storage* s,const ZfFile* f,const uint8_t hash[32]) {
    return s==&storage && hash[0] && !strstr(f->path,"bad");
}
bool nand_publish_hash(Storage* s,const char* p,uint8_t hash[32],uint32_t* size,
                       NandPublishProgress cb,void* ctx) {
    assert(s==&storage);
    memset(hash,0,32);
    hash[0]=strrchr(p,'/')[1];
    *size=1234;
    return cb(ctx,1234,1234);
}
static bool issue(void* ctx,const char* name,const char* why,const char* same) {
    assert(!ctx && *name && *why);
    if(same) assert(!strcmp(same,"Original.nand") && !strcmp(name,"9abc/Original.nand"));
    ++issues;
    return true;
}
static bool advance(void* ctx,const char* title,uint32_t done,uint32_t total) {
    assert(!ctx && *title && done<=total);
    return !(cancel && done);
}
int main(void) {
    ZfAudit a;
    ZfFile scratch;
    assert(!zf_audit(&storage,&scratch,&a,advance,issue,NULL));
    assert(a.files==7 && a.matched==3 && a.damaged==3 && a.missing==1 && a.duplicates==1);
    assert(issues==5 && !a.limited && !scratch.path);
    nand_optional_mock.max_block=0;
    assert(!zf_audit(&storage,&scratch,&a,advance,issue,NULL));
    assert(a.files==7 && a.limited && !a.duplicates && a.damaged==3);
    cancel=true;
    assert(zf_audit(&storage,&scratch,&a,advance,issue,NULL) && a.files==1);
    cancel=false;fail_dir=true;
    assert(zf_audit(&storage,&scratch,&a,advance,issue,NULL));
    puts("Library audit: groups, digest mismatch, duplicate, missing/invalid receipts, "
         "truncation, low RAM, cancellation and directory errors passed");
}
