/* SPDX-License-Identifier: GPL-2.0-only */
#include "nand_publish.h"
#include "nand_sha256.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "optional_alloc_mock.c"
#ifndef CAP
#define CAP 2048
#endif
static struct {bool exists;size_t size;uint8_t data[CAP];} blobs[2];
static uint8_t input[CAP],expected[32];
static unsigned calls,fail_at,polls,cancel_at,live,removes;
static bool corrupt,change_stage,race,remove_after,low_space;
static FS_Error status;
static bool fail(void) {status=FSE_OK;return ++calls==fail_at;}
static unsigned which(File* f) {return f->converted?1:0;}
File* storage_file_alloc(Storage* s) {(void)s;if(fail())return NULL;File* f=calloc(1,sizeof *f);assert(f);++live;return f;}
void storage_file_free(File* f) {assert(!f->open && live);--live;free(f);}
FS_Error storage_file_get_error(File* f) {(void)f;return fail()?FSE_ERROR:status;}
bool storage_file_open(File* f,const char* path,int access,int mode) {
    bool bad=fail();unsigned i=!strcmp(path,"final");f->converted=i;f->position=0;f->source=access==FSAM_READ;
    assert(!strcmp(path,"stage.part") || i);
    if(mode==FSOM_CREATE_NEW) {
        assert(i);if(race) {blobs[i].exists=true;blobs[i].size=4;memcpy(blobs[i].data,"KEEP",4);}
        if(bad || blobs[i].exists)return false;
        blobs[i].exists=true;blobs[i].size=0;
    } else if(bad || !blobs[i].exists)return false;
    return f->open=true;
}
bool storage_file_close(File* f) {assert(f->open);f->open=false;bool bad=fail();if(change_stage && f->converted && f->source)blobs[0].data[0]^=1;return !bad;}
size_t storage_file_read(File* f,void* out,size_t n) {
    assert(f->open && f->source);unsigned i=which(f);bool bad=fail();
    if(bad)return 0;
    if(f->position+n>blobs[i].size)n=blobs[i].size-f->position;memcpy(out,blobs[i].data+f->position,n);f->position+=(uint32_t)n;return n;
}
size_t storage_file_write(File* f,const void* in,size_t n) {
    assert(f->open && !f->source);unsigned i=which(f);if(fail())n/=2;
    assert(f->position+n<=CAP);memcpy(blobs[i].data+f->position,in,n);f->position+=(uint32_t)n;blobs[i].size=f->position;
    if(corrupt && n)blobs[i].data[f->position-1]^=1;
    return n;
}
uint64_t storage_file_size(File* f) {assert(f->open);return blobs[which(f)].size+(fail()?1u:0u);}
bool storage_file_sync(File* f) {assert(f->open);return !fail();}
bool storage_file_seek(File* f,uint32_t p,bool absolute) {assert(absolute && f->open);f->position=p;return !fail();}
FS_Error storage_common_fs_info(Storage* s,const char* p,uint64_t* total,uint64_t* available) {(void)s;(void)p;*total=CAP+1048576;*available=low_space?0:*total;return fail()?FSE_ERROR:FSE_OK;}
FS_Error storage_common_stat(Storage* s,const char* p,void* info) {(void)s;(void)info;if(fail())return FSE_ERROR;return blobs[!strcmp(p,"final")].exists?FSE_OK:FSE_NOT_EXIST;}
FS_Error storage_common_remove(Storage* s,const char* path) {
    (void)s;assert(!strcmp(path,"stage.part") && blobs[0].exists && blobs[1].exists);
    assert(blobs[1].size==blobs[0].size && !memcmp(blobs[1].data,blobs[0].data,blobs[0].size));
    ++removes;if(fail())return FSE_ERROR;
    blobs[0].exists=false;return remove_after?FSE_ERROR:FSE_OK;
}
static bool progress(void* ctx,uint32_t d,uint32_t n) {(void)ctx;assert(d<=n);return ++polls!=cancel_at;}
static void reset(size_t size) {
    memset(blobs,0,sizeof blobs);blobs[0].exists=true;blobs[0].size=size;memcpy(blobs[0].data,input,size);
    calls=polls=removes=fail_at=cancel_at=0;corrupt=change_stage=race=remove_after=low_space=false;status=FSE_OK;assert(!live);
    NandSha256 hash;nand_sha256_init(&hash);nand_sha256_update(&hash,input,size);nand_sha256_final(&hash,expected);
}
static bool run(Storage* s,bool file,size_t size) {return file?nand_publish_file(s,"stage.part","final",expected,progress,NULL):nand_publish_bytes(s,"final",input,size,progress,NULL);}
int main(void) {
    for(unsigned i=0;i<CAP;++i)input[i]=(uint8_t)(i*29+i/7);
    Storage s={0};unsigned faults=0,cancels=0,positives=0;
    const size_t sizes[]={0,1,33,352,511,512,513,640,1537,2048};
    for(unsigned mode=0;mode<2;++mode)for(unsigned z=0;z<sizeof sizes/sizeof *sizes;++z) {
        size_t size=sizes[z];reset(size);assert(run(&s,mode,size) && !live);++positives;
        assert(blobs[1].exists && blobs[1].size==size && !memcmp(blobs[1].data,input,size));
        assert(blobs[0].exists==!mode && removes==mode);
        unsigned operations=calls,checkpoints=polls;
        for(unsigned point=1;point<=operations;++point) {
            reset(size);fail_at=point;assert(!run(&s,mode,size) && !live);++faults;
            /* Stage can disappear only after an exact final copy was verified. */
            assert(!memcmp(blobs[0].data,input,size));
            if(!blobs[0].exists)assert(blobs[1].size==size && !memcmp(blobs[1].data,input,size));
        }
        for(unsigned point=1;point<=checkpoints;++point) {
            reset(size);cancel_at=point;assert(!run(&s,mode,size) && !live && !removes && blobs[0].exists);++cancels;
        }
        reset(size);blobs[1].exists=true;blobs[1].size=4;memcpy(blobs[1].data,"KEEP",4);
        assert(!run(&s,mode,size) && !memcmp(blobs[1].data,"KEEP",4) && !live);
        reset(size);race=true;assert(!run(&s,mode,size) && !memcmp(blobs[1].data,"KEEP",4) && !live);
        if(size) {
            reset(size);corrupt=true;assert(!run(&s,mode,size) && !removes && blobs[0].exists && !live);
            reset(size);if(mode) {change_stage=true;assert(!run(&s,true,size) && !removes && !live);}
        }
        if(mode) {
            reset(size);low_space=true;assert(!run(&s,true,size) && !blobs[1].exists && !live);
            reset(size);expected[0]^=1;assert(!run(&s,true,size) && !removes && !live);
            reset(size);remove_after=true;assert(!run(&s,true,size) && !blobs[0].exists && blobs[1].exists && !live);
        }
    }
    reset(33);uint8_t digest[32];uint32_t count;
    assert(nand_publish_hash(&s,"stage.part",digest,&count,NULL,NULL) && count==33 && !memcmp(digest,expected,32));
    reset(33);fail_at=1;memset(digest,0xa5,32);count=99;
    assert(!nand_publish_hash(&s,"stage.part",digest,&count,NULL,NULL) && !count);for(unsigned i=0;i<32;++i)assert(!digest[i]);
    assert(!nand_publish_file(&s,"stage.part","stage.part",NULL,NULL,NULL));
    assert(!nand_publish_bytes(NULL,"final",input,33,NULL,NULL));
    printf("{\"positive_cases\":%u,\"operation_fault_cases\":%u,\"cancellation_cases\":%u,\"sizes\":10,\"modes\":2,\"rename_calls\":0,\"final_overwrites\":0}\n",positives,faults,cancels);
    return 0;
}
