/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_capture.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Storage storage;
static unsigned size, capacity, opens;
static bool stage, final, short_write, sync_fail, close_fail, corrupt, cancel;
static uint8_t *bytes;
static bool marker, orphan_marker, receipt = true;
static File* guard;

File* storage_file_alloc(Storage* s) {assert(s==&storage); return calloc(1,sizeof(File));}
void storage_file_free(File* f) {assert(!f->open);free(f);}
bool storage_file_open(File* f,const char* path,int access,int mode) {
    if(strstr(path,".bin.part")) {
        assert(access==FSAM_WRITE && mode==FSOM_CREATE_NEW && !marker);
        guard=f;marker=true;f->open=true;return true;
    }
    if(access==FSAM_WRITE) {
        assert(mode==FSOM_CREATE_NEW && !stage && strstr(path,"0002.part"));
        stage=true;
        size=0;
    } else {
        assert(access==FSAM_READ && mode==FSOM_OPEN_EXISTING && (stage || final));
        ++opens;
    }
    f->open=true;
    return true;
}
bool storage_file_is_open(File* f) {return f->open;}
bool storage_file_close(File* f) {f->open=false;if(f==guard)guard=NULL;return !close_fail;}
bool storage_file_sync(File* f) {assert(f->open);return !sync_fail;}
FS_Error storage_file_get_error(File* f) {(void)f;return FSE_OK;}
uint64_t storage_file_size(File* f) {assert(f->open);return size;}
bool storage_file_seek(File* f,uint32_t offset,bool abs) {(void)f;(void)offset;(void)abs;abort();}
size_t storage_file_write(File* f,const void* in,size_t n) {
    assert(f->open && size+n<=capacity && stage);
    if(short_write) return 0;
    memcpy(bytes+size,in,n);
    size+=n;
    return n;
}
size_t storage_file_read(File* f,void* out,size_t n) {
    assert(f->open && f->position+n<=size);
    memcpy(out,bytes+f->position,n);
    if(corrupt && !f->position)((uint8_t*)out)[0]^=1;
    f->position+=n;
    return n;
}
FS_Error storage_common_stat(Storage* s,const char* p,void* unused) {
    assert(s==&storage && !unused);
    if(strstr(p,"0001.bin.part"))return orphan_marker?FSE_OK:FSE_NOT_EXIST;
    if(strstr(p,"0002.bin.part"))return marker?FSE_OK:FSE_NOT_EXIST;
    if(strstr(p,"0001.bin.verified"))return receipt?FSE_OK:FSE_NOT_EXIST;
    if(strstr(p,"0002.part") && stage)return FSE_OK;
    if(strstr(p,"0002.bin") && final)return FSE_OK;
    return FSE_NOT_EXIST;
}
FS_Error storage_common_fs_info(Storage* s,const char* p,uint64_t* t,uint64_t* f) {
    (void)s;(void)p;(void)t;(void)f;abort();
}
FS_Error storage_common_remove(Storage* s,const char* p) {
    assert(s==&storage);
    if(strstr(p,".bin.part")) {assert(marker);marker=false;}
    else {assert(strstr(p,"0002.part") && stage && !size);stage=false;}
    return FSE_OK;
}
FS_Error storage_common_rename_safe(Storage* s,const char* a,const char* b) {
    assert(s==&storage && stage && !final && opens==1 && strstr(a,".part") && strstr(b,".bin"));
    stage=false;final=true;
    return FSE_OK;
}
static bool progress(void* ctx,uint32_t n,uint32_t total) {
    assert(!ctx && n<=total && total==size);
    return !cancel;
}

int main(void) {
    const uint32_t expected_configs[]={0x01198010,0x01198030,0x00023010,0x00043000,0x008a3020,0x00aa3020,0x008c3020,0x00ac3020,0xc0462002};
    const unsigned expected_mib[]={16,64,16,16,256,512,256,512,48};
    for(unsigned i=0;i<9;++i) {
        const ZfCaptureTarget* t=zf_capture_target(i);
        assert(t && t->name && t->config==expected_configs[i] && t->mib==expected_mib[i]);
    }
    assert(!zf_capture_target(9) && !zf_capture_target(UINT32_MAX));
    /* A marker left without its BIN or stage must reserve that capture number. */
    orphan_marker=true;receipt=false;
    ZfCapture orphan={.pages=8,.sector=528};
    char orphan_part[48],orphan_bin[48];
    assert(!zf_capture_start(&storage,&orphan,orphan_part,orphan_bin));
    assert(!strcmp(orphan_part,"/ext/apps_data/zeroflasher360/JRunner-0002.part"));
    assert(!strcmp(orphan_bin,"/ext/apps_data/zeroflasher360/JRunner-0002.bin"));
    assert(storage_file_close(orphan.output));
    storage_file_free(orphan.output);
    assert(storage_common_remove(&storage,orphan_part)==FSE_OK);
    orphan_marker=false;receipt=true;
    enum {FullNand,FullEmmc,Partial,Short,Sync,Close,Corrupt,Cancel,LostAck,Collision};
    for(unsigned scenario=FullNand;scenario<=Collision;++scenario) {
        bool emmc=scenario==FullEmmc;
        ZfCapture c={.pages=emmc?98304:scenario==FullNand?32768:8,.sector=emmc?512:528};
        char part[48],bin[48];
        capacity=c.pages*c.sector;
        bytes=malloc(capacity);
        assert(bytes);
        final=stage=marker=false;guard=NULL;
        opens=0;
        short_write=scenario==Short;sync_fail=scenario==Sync;close_fail=scenario==Close;
        corrupt=scenario==Corrupt;cancel=scenario==Cancel;
        assert(!zf_capture_start(&storage,&c,part,bin));
        uint8_t data[528];
        unsigned op=emmc?0x57:3;
        memset(data,0x55,sizeof(data));
        assert(!zf_capture_page(&c,op,1,data) && !zf_capture_page(&c,emmc?3:0x57,0,data));
        for(uint32_t i=0;i<c.pages-(scenario==Partial);++i) {
            memcpy(data,&i,sizeof(i));
            if(short_write) {assert(!zf_capture_page(&c,op,i,data));break;}
            assert(zf_capture_page(&c,op,i,data));
            assert(!memcmp(bytes+i*c.sector,data,c.sector));
            assert(!zf_capture_page(&c,op,i,data));
        }
        if(scenario==Collision)final=true;
        const char* error=zf_capture_finish(&storage,&c,part,bin,scenario==LostAck?"USB failure":NULL,
                                            progress,NULL);
        if(scenario<=FullEmmc) assert(!error && final && !stage && opens==2 && size==capacity);
        else assert(error && stage==(scenario!=Short) && final==(scenario==Collision));
        free(bytes);
    }
    puts("SD capture: full NAND and eMMC, ordering, corruption, cancellation, short writes, "
         "sync, close, lost ACK and name collisions passed");
}
