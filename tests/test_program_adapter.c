/* SPDX-License-Identifier: GPL-2.0-only */
#include "nand_program_action.h"
#include "nand_bus.h"
#include "nand_backup.h"
#include "nand_image.h"
#include "nand_write_record.h"
#include "nand_sha256.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "optional_alloc_mock.c"
#define BYTES 17301504u
#define PAGES 32768u
static uint8_t source[BYTES],*target,*saved,*staged;
static size_t source_size;
static size_t saved_size,staged_size;
static bool emmc_mode,final_backup_phase,checking_backup,request_check;
typedef enum {CheckGood,CheckAlloc,CheckOpen,CheckRead,CheckClose,CheckSize,CheckFinalSize,
    CheckOpenStatus,CheckReadStatus,CheckSizeStatus,CheckFinalSizeStatus,CheckCloseStatus,
    CheckCancel,CheckFinalCancel} CheckFault;
static CheckFault check_fault;static unsigned check_sizes;
typedef enum {Good,InitialCancel,FinalCancel,ShortWrite,CorruptBackup,HardwareMismatch,
    SyncFail,CloseFail,RenameFail,LowSpace,CancelBackup,SourceEcc,InvalidRange,PartSource,FullMismatch,GoodFull,ChangedSource,SizeFailure,FinalBackupCancel,SourceSizeChanged,
    RecordShort,RecordSync,RecordClose,RecordRead,ArchiveOpen,EraseFailure,PageFailure,
    CancelAfterWrite,CancelVerify,InputCloseFailure,PendingWrite,CorruptRecord,RecordStatFailure,RecordOpen,RecordReopen,RecordSize,ArchiveCollision,RecordAlloc,BackupTargetChanged,BackupChangedAfterWrite,CancelBackupVerify,
    BackupFinalReadFailure,BackupInputCloseFailure,BackupSizeAfterWrite,EvidenceMismatch,BackupHandleAlloc,PublishedOpen,PublishedSize,PublishedRead,PublishedShort,
    PublishedCorrupt,PublishedFinalSize,PublishedClose,PublishedCancel,PublishedMidCancel,
    PublishedOpenStatus,PublishedReadStatus,PublishedSizeStatus,PublishedCloseStatus,
    StageOpenStatus,StageWriteStatus,StageReadStatus,StageSyncStatus,StageSeekStatus,StageCloseStatus,
    RenamePartial,Identical,SkippedChanged,SpareOnly,MissingLink,LinkFailed,MissingGuard,RefusedGuard,
    TransientPair,CancelPreview} Fault;
static Fault fault;
typedef enum {PGood,POpen,PWrite,PSize,PSync,PClose,PRead,PReadSize,PReadClose} PendingStatus;
static PendingStatus pending_status;
typedef enum {AOk,AAlloc,ACreate,ARace,AOpenStatus,AWriteShort,AWriteStatus,ASize,ASizeStatus,
    ASync,ASyncStatus,AClose,ACloseStatus,AReopen,AReadOpenStatus,AReadSize,AReadShort,
    AReadStatus,AReadSizeStatus,ACorrupt,AForeign,AFinalSize,AFinalSizeStatus,AReadClose,AReadCloseStatus,
    APendingChanged,APendingRead,AReadAlloc,ARecheckAlloc,ARemove,ARemoveAfter,AStatAfter,ACollision,AStat} ArchiveFault;
static ArchiveFault archive_fault;
static bool archive_testing,archive_exists;
static uint8_t archive_data[NAND_WRITE_RECORD_BYTES];
static size_t archive_size;
static unsigned archive_allocs,archive_sizes,archive_removes;
static bool is_archive(File* f) {return f->handle==archive_data;}
static FS_Error file_error;
static uint64_t space_budget=UINT64_MAX;
static unsigned published_sizes,published_reads;
FS_Error storage_file_get_error(File* f) {(void)f;return file_error;}
static unsigned confirms,hw_reads,erases,writes,opened_bus,guard_calls;
static bool part_exists,final_exists,pending_exists,archived;
static uint8_t record_data[NAND_WRITE_RECORD_BYTES];static size_t record_size;
bool storage_file_is_open(File* f) {return f->open;}
static char part[256],final[256],title[64];
static DialogMessageButton review_button=DialogMessageButtonRight,archive_button=DialogMessageButtonRight;
static const char *prompt_title,*prompt_text,*selected_source="/ext/source.nand";
static char report[512];
static bool archive_checked;
File* storage_file_alloc(Storage* s) {(void)s;if(archive_testing) {++archive_allocs;if((archive_allocs==2 && archive_fault==AAlloc) || (archive_allocs==3 && archive_fault==AReadAlloc) || (archive_allocs==4 && archive_fault==ARecheckAlloc))return NULL;}if(checking_backup && check_fault==CheckAlloc)return NULL;if(fault==BackupHandleAlloc && confirms==1)return NULL;return fault==RecordAlloc && confirms==2?NULL:calloc(1,sizeof(File));}
void storage_file_free(File* f) {assert(!f->open);free(f);}
bool storage_file_open(File* f,const char* path,int mode,int how) {
    file_error=FSE_OK;
    f->source=!strcmp(path,selected_source);f->position=0;f->handle=NULL;
    if(strstr(path,".write-")) {
        f->handle=archive_data;f->converted=true;f->sidecar=mode!=FSAM_READ;
        if(how==FSOM_CREATE_NEW) {
            if(fault==ArchiveOpen || (archive_testing && archive_fault==ACreate))return false;
            if(archive_testing && archive_fault==ARace) {archive_exists=true;archive_size=7;memset(archive_data,0x5a,7);return false;}
            assert(!archive_exists);archive_exists=true;archive_size=0;
            if(archive_testing && archive_fault==AOpenStatus)file_error=FSE_ERROR;
        } else {
            if(!archive_exists || (archive_testing && archive_fault==AReopen))return false;
            archive_sizes=0;
            if(archive_testing && archive_fault==AReadOpenStatus)file_error=FSE_ERROR;
        }
        return f->open=true;
    }
    if(how==FSOM_OPEN_EXISTING && !strcmp(path,final) && final_exists && !writes) {
        published_sizes=published_reads=0;
        if(fault==PublishedOpen)return false;
        if(fault==PublishedOpenStatus)file_error=FSE_ERROR;
    }
    if(checking_backup && check_fault==CheckOpen)return false;
    if(checking_backup && check_fault==CheckOpenStatus)file_error=FSE_ERROR;
    f->converted=!strcmp(path,NAND_WRITE_PENDING);
    if(f->converted) {
        f->sidecar=mode!=FSAM_READ;
        if(archive_testing && archive_exists && archive_fault==APendingRead)return false;
        if(fault==RecordOpen || (fault==RecordReopen && how!=FSOM_CREATE_NEW))return false;
        if(how==FSOM_CREATE_NEW) {assert(!pending_exists);pending_exists=true;record_size=0;}
        else if(!pending_exists)return false;
        if(pending_status==POpen)file_error=FSE_ERROR;
        return f->open=true;
    }
    bool stage=strstr(path,".part")!=NULL;
    f->handle=stage?staged:saved;
    if(how==FSOM_CREATE_NEW && !stage) {
        if(fault==RenameFail)return false;
        final_exists=true;snprintf(final,sizeof final,"%s",path);saved_size=0;
        f->sidecar=true;return f->open=true;
    }
    if(how==FSOM_CREATE_NEW && fault==StageOpenStatus)file_error=FSE_ERROR;
    if(how==FSOM_CREATE_NEW) {assert(!part_exists);part_exists=true;snprintf(part,sizeof part,"%s",path);staged_size=0;}
    else if(!f->source && !(stage?part_exists:final_exists))return false;
    f->sidecar=mode!=FSAM_READ;return f->open=true;
}
bool storage_file_close(File* f) {
    if(!f->open)return false;f->open=false;file_error=FSE_OK;
    if(is_archive(f)) {
        if(archive_testing) {
            if((f->sidecar && archive_fault==ACloseStatus) || (!f->sidecar && archive_fault==AReadCloseStatus))file_error=FSE_ERROR;
            if(!f->sidecar && archive_fault==APendingChanged) {
                NandWriteRecord changed;assert(nand_write_decode(record_data,record_size,&changed));
                changed.source_sha256[0]^=1;assert(nand_write_encode(&changed,record_data));
            }
            if((f->sidecar && archive_fault==AClose) || (!f->sidecar && archive_fault==AReadClose))return false;
        }
        return true;
    }
    if(!f->source && !f->converted && !writes) {
        if((final_exists && fault==PublishedCloseStatus) || (!final_exists && fault==StageCloseStatus))file_error=FSE_ERROR;
        if(final_exists && fault==PublishedClose)return false;
    }
    if(f->converted) {if((f->sidecar && pending_status==PClose) || (!f->sidecar && pending_status==PReadClose))file_error=FSE_ERROR;return fault!=RecordClose;}
    if(checking_backup && check_fault==CheckCloseStatus)file_error=FSE_ERROR;
    if(checking_backup && check_fault==CheckClose)return false;
    return !(fault==CloseFail && !f->source && f->sidecar) && !(fault==InputCloseFailure && f->source && writes) &&
        !(fault==BackupInputCloseFailure && !f->source && !f->sidecar && writes);
}
bool storage_file_seek(File* f,uint32_t off,bool absolute) {
    assert(absolute && f->open);f->position=off;
    file_error=fault==StageSeekStatus?FSE_ERROR:FSE_OK;return true;
}
size_t storage_file_read(File* f,void* out,size_t n) {
    assert(f->open);file_error=FSE_OK;
    if(is_archive(f)) {
        if(archive_testing && archive_fault==AReadShort)return 0;
        if(f->position+n>archive_size)return 0;
        memcpy(out,archive_data+f->position,n);f->position+=(uint32_t)n;
        if(archive_testing && archive_fault==AReadStatus)file_error=FSE_ERROR;
        return n;
    }
    if(!f->source && !f->converted && !writes && !checking_backup) {
        if(final_exists) {
            ++published_reads;
            if(fault==PublishedRead)return 0;
            if(fault==PublishedShort)n/=2;
            if(fault==PublishedReadStatus)file_error=FSE_ERROR;
        } else if(fault==StageReadStatus)file_error=FSE_ERROR;
    }
    if(f->converted) {
        if(pending_status==PRead)file_error=FSE_ERROR;
        if(fault==RecordRead || f->position+n>record_size)return 0;
        memcpy(out,record_data+f->position,n);f->position+=(uint32_t)n;return n;
    }
    if(checking_backup && check_fault==CheckRead)return 0;
    if(checking_backup && check_fault==CheckReadStatus)file_error=FSE_ERROR;
    if(fault==BackupFinalReadFailure && final_backup_phase && !f->source)return 0;
    size_t size=f->source?source_size:f->handle==staged?staged_size:saved_size;
    if(f->position>size || n>size-f->position)return 0;
    memcpy(out,(f->source?source:f->handle==staged?staged:saved)+f->position,n);f->position+=(uint32_t)n;
    if(!f->source && fault==CorruptBackup && n)((uint8_t*)out)[0]^=1;return n;
}
size_t storage_file_write(File* f,const void* in,size_t n) {
    assert(f->open && !f->source && n<=98304u*528-f->position);
    file_error=fault==StageWriteStatus?FSE_ERROR:FSE_OK;
    if(is_archive(f)) {
        if(archive_testing && archive_fault==AWriteShort)n/=2;
        assert(n<=sizeof archive_data);memcpy(archive_data,in,n);archive_size=n;
        if(archive_testing && archive_fault==AWriteStatus)file_error=FSE_ERROR;
        if(archive_testing && archive_fault==ACorrupt)archive_data[n-1]^=1;
        if(archive_testing && archive_fault==AForeign) {
            NandWriteRecord other;assert(nand_write_decode(archive_data,n,&other));
            other.source_sha256[0]^=1;assert(nand_write_encode(&other,archive_data));
        }
        return n;
    }
    if(f->converted) {
        if(pending_status==PWrite)file_error=FSE_ERROR;
        if(fault==RecordShort)n/=2;
        assert(n<=sizeof record_data);memcpy(record_data,in,n);record_size=n;return n;
    }
    if(fault==ShortWrite)n/=2;
    if(f->handle==saved && fault==RenamePartial)n/=2;
    memcpy((f->handle==staged?staged:saved)+f->position,in,n);f->position+=(uint32_t)n;
    if(f->handle==staged)staged_size=f->position;else saved_size=f->position;
    if(f->handle==saved && fault==PublishedCorrupt && n)saved[f->position-1]^=1;
    return n;
}
uint64_t storage_file_size(File* f) {
    file_error=FSE_OK;
    if(is_archive(f)) {
        ++archive_sizes;
        if(archive_testing && ((f->sidecar && archive_fault==ASizeStatus) || (!f->sidecar && ((archive_fault==AFinalSizeStatus && archive_sizes==2) || archive_fault==AReadSizeStatus))))file_error=FSE_ERROR;
        return archive_size+(archive_testing && ((f->sidecar && archive_fault==ASize) || (!f->sidecar && (archive_fault==AReadSize || (archive_fault==AFinalSize && archive_sizes==2)))));
    }
    if(!f->source && !f->converted && final_exists && !writes && !checking_backup) {
        ++published_sizes;
        if(fault==PublishedSizeStatus)file_error=FSE_ERROR;
        if(fault==PublishedSize || (fault==PublishedFinalSize && published_sizes==2))return saved_size+1;
    }
if(f->converted) {if((f->sidecar && pending_status==PSize) || (!f->sidecar && pending_status==PReadSize))file_error=FSE_ERROR;return record_size+(fault==RecordSize);}if(checking_backup) {++check_sizes;if(check_fault==CheckSizeStatus || (check_fault==CheckFinalSizeStatus && check_sizes==2))file_error=FSE_ERROR;return saved_size+(check_fault==CheckSize || (check_fault==CheckFinalSize && check_sizes==2));}return f->source?source_size+(fault==SourceSizeChanged && hw_reads>PAGES):(f->handle==staged?staged_size:saved_size)+(fault==SizeFailure || (fault==BackupSizeAfterWrite && writes));}
bool storage_file_sync(File* f) {
    if(is_archive(f)) {file_error=archive_testing && archive_fault==ASyncStatus?FSE_ERROR:FSE_OK;return !archive_testing || archive_fault!=ASync;}
    file_error=fault==StageSyncStatus || (f->converted && pending_status==PSync)?FSE_ERROR:FSE_OK;return f->converted?fault!=RecordSync:fault!=SyncFail;}
FS_Error storage_common_stat(Storage* s,const char* path,void* info) {
    (void)s;(void)info;
    if(!strcmp(path,NAND_WRITE_PENDING) && archive_testing && archive_removes && archive_fault==AStatAfter)return FSE_ERROR;
    if(!strcmp(path,NAND_WRITE_PENDING))return fault==RecordStatFailure?FSE_ERROR:pending_exists?FSE_OK:FSE_NOT_EXIST;
    if(strstr(path,".write-")) {
        if(archive_testing && archive_fault==AStat)return FSE_ERROR;
        return (archive_exists || archived || fault==ArchiveCollision || (archive_testing && archive_fault==ACollision))?FSE_OK:FSE_NOT_EXIST;
    }
    return (part_exists && !strcmp(path,part)) || (final_exists && !strcmp(path,final))?FSE_OK:FSE_NOT_EXIST;
}
FS_Error storage_common_fs_info(Storage* s,const char* p,uint64_t* total,uint64_t* avail) {
    (void)s;(void)p;*total=UINT64_C(1)<<32;*avail=fault==LowSpace?0:*total;
    if(space_budget!=UINT64_MAX) {
        uint64_t used=(uint64_t)staged_size+saved_size;
        *avail=space_budget>used?space_budget-used:0;
    }
    return FSE_OK;
}
FS_Error storage_common_rename(Storage* s,const char* a,const char* b) {
    (void)s;
    assert(strcmp(a,NAND_WRITE_PENDING)); /* Never rename uncertainty away. */
    assert(part_exists && !strcmp(a,part));if(fault==RenameFail)return FSE_ERROR;
    final_exists=true;snprintf(final,sizeof final,"%s",b);
    /* Model SDK copy/remove: a reported error can leave both paths, while a
     * reported success can still require destination-content verification. */
    if(fault==RenamePartial) {saved_size/=2;return FSE_ERROR;}
    part_exists=false;
    if(fault==PublishedCorrupt)saved[saved_size-1]^=1;
    return FSE_OK;
}
FS_Error storage_common_remove(Storage* storage,const char* path) {
    (void)storage;
    if(!strcmp(path,part)) {assert(part_exists && final_exists);part_exists=false;return FSE_OK;}
    assert(!strcmp(path,NAND_WRITE_PENDING) && pending_exists && archive_exists);
    NandWriteRecord pending,copy;
    assert(nand_write_decode(record_data,record_size,&pending));
    assert(nand_write_decode(archive_data,archive_size,&copy));
    assert(!memcmp(record_data,archive_data,NAND_WRITE_RECORD_BYTES));
    ++archive_removes;
    if(archive_testing && archive_fault==ARemove)return FSE_ERROR;
    pending_exists=false;archived=true;
    return archive_testing && archive_fault==ARemoveAfter?FSE_ERROR:FSE_OK;
}
void storage_simply_mkdir(Storage* s,const char* p) {(void)s;(void)p;}
FuriString* furi_string_alloc(void) {return calloc(1,sizeof(FuriString));}
FuriString* furi_string_alloc_set_str(const char* v) {FuriString* s=furi_string_alloc();snprintf(s->text,sizeof s->text,"%s",v);return s;}
void furi_string_free(FuriString* s) {free(s);}
const char* furi_string_get_cstr(const FuriString* s) {return s->text;}
void furi_string_set(FuriString* a,const FuriString* b) {*a=*b;}
bool furi_string_empty(const FuriString* s) {return !*s->text;}
void furi_string_printf(FuriString* s,const char* fmt,...) {va_list a;va_start(a,fmt);vsnprintf(s->text,sizeof s->text,fmt,a);va_end(a);}
void furi_string_cat_printf(FuriString* s,const char* fmt,...) {size_t n=strlen(s->text);va_list a;va_start(a,fmt);vsnprintf(s->text+n,sizeof s->text-n,fmt,a);va_end(a);}
void furi_string_cat_str(FuriString* s,const char* t) {size_t n=strlen(s->text);snprintf(s->text+n,sizeof s->text-n,"%s",t);}
bool furi_string_end_withi(const FuriString* s,const char* suffix) {size_t a=strlen(s->text),b=strlen(suffix);return a>=b && !strcmp(s->text+a-b,suffix);}
DialogMessage* dialog_message_alloc(void) {return calloc(1,sizeof(DialogMessage));}
void dialog_message_free(DialogMessage* m) {free(m);}
void dialog_message_set_header(DialogMessage* m,const char* s,int x,int y,int h,int v) {
    (void)m;(void)h;(void)v;assert(x==64 && y==0 && strlen(s)<=16);prompt_title=s;
}
void dialog_message_set_text(DialogMessage* m,const char* s,int x,int y,int h,int v) {
    (void)m;(void)h;(void)v;assert(x==64 && y==31);prompt_text=s;
    unsigned lines=1;
    while(*s) {
        size_t n=strcspn(s,"\n");assert(n && n<=20);s+=n;
        if(*s) {++s;++lines;}
    }
    assert(lines==3);
}
void dialog_message_set_buttons(DialogMessage* m,const char* left,const char* center,const char* right) {
    (void)m;
    if(!strcmp(prompt_title,"Check SD write")) {
        assert(!strcmp(left,"Keep") && !strcmp(right,"More"));
        assert(strstr(prompt_text,"Leave console off.") && strstr(prompt_text,"MiB"));
        if(strstr(prompt_text,"No saved hash"))assert(!center);
        else assert(center && !strcmp(center,"Check") &&
                    (strstr(prompt_text,"Check backup first.") || strstr(prompt_text,"More to archive")));
        return;
    }
    assert(!strcmp(left,"Cancel") && !center);
    if(!strcmp(prompt_title,"Archive review?")) {
        assert(!strcmp(right,"Archive") && strstr(prompt_text,"No data restored."));
        assert(strstr(prompt_text,archive_checked?"Keep the backup.":"Backup unverified."));
    } else if(!strcmp(prompt_title,"Experimental")) {
        assert(!strcmp(right,"Check") && strstr(prompt_text,"Same console only"));
        assert(strstr(prompt_text,"Standby, leads set") && strstr(prompt_text,"Check file & back up"));
    } else {
        if(fault==Identical)assert(!strcmp(prompt_title,"No changes") && !strcmp(right,"Verify"));
        else assert(!strcmp(prompt_title,emmc_mode?"Write eMMC?":"Write NAND?") && !strcmp(right,"Write"));
        assert(final_exists && !part_exists && !writes && !erases && !pending_exists);
        assert(strstr(prompt_text,emmc_mode?"1 sector":fault==Identical?"0 blocks":"1 block"));
        assert(strstr(prompt_text,fault==FinalCancel?"...":"source.nand"));
        assert(strstr(prompt_text,emmc_mode?"00000000..000001FF":
                      source_size==BYTES?"16 MiB full NAND":source_size==33792?"00000000..00007FFF":"00000000..00003FFF"));
    }
}
DialogMessageButton dialog_message_show(DialogsApp* d,DialogMessage* m) {
    (void)d;(void)m;++confirms;
    if(!strcmp(prompt_title,"Check SD write")) {
        if(request_check) {request_check=false;return DialogMessageButtonCenter;}
        return review_button;
    }
    if(!strcmp(prompt_title,"Archive review?"))return archive_button;
    if(fault==BackupTargetChanged && confirms==2) {saved[0]^=1;target[0]^=1;}
    if((fault==InitialCancel && confirms==1) || (fault==FinalCancel && confirms==2))return DialogMessageButtonLeft;
    return DialogMessageButtonRight;
}
void nand_notice(DialogsApp* d,const char* header,const char* text) {
    (void)d;assert(*text);snprintf(title,sizeof title,"%s",header);
    snprintf(report,sizeof report,"%s",text);
}
bool nand_bus_open(NandBus* b,uint32_t* config) {++opened_bus;b->active=true;*config=emmc_mode?0xc0462002:0x01198010;b->emmc=emmc_mode;return true;}
void nand_bus_close(NandBus* b) {b->active=false;}
bool nand_bus_read_page(NandBus* b,uint32_t p,uint8_t raw[528]) {
    assert(b->active && p<(emmc_mode?98304:PAGES));memcpy(raw,target+p*528,528);++hw_reads;
    if(fault==HardwareMismatch && hw_reads==PAGES+1)raw[0]^=1;return true;
}
bool nand_bus_erase_block(NandBus* b,uint32_t p) {
    assert(b->active && p%32==0 && p<source_size/528 && final_exists && confirms==2);assert(pending_exists && record_size==NAND_WRITE_RECORD_BYTES);
    NandWriteRecord r;assert(nand_write_decode(record_data,record_size,&r));
    assert(r.backup_bound);
    assert(r.source_bytes==source_size && !strcmp(r.backup,final));
    ++erases;if(fault==EraseFailure)return false;memset(target+p*528,255,16896);return true;
}
bool nand_bus_write_page(NandBus* b,uint32_t p,const uint8_t raw[528]) {
    assert(b->active && p<source_size/(emmc_mode?512:528) && (emmc_mode || erases));
    assert(pending_exists && !archived);NandWriteRecord r;assert(nand_write_decode(record_data,record_size,&r));
    assert(r.config==(emmc_mode?0xc0462002u:0x01198010u));
    ++writes;if(fault==PageFailure)return false;memcpy(target+p*528,raw,emmc_mode?512:528);return true;
}
static bool prepare_link(void* ctx) {
    assert(ctx==&fault && confirms==1 && !opened_bus && !hw_reads && !writes && !erases);
    return fault!=LinkFailed;
}
static const char* adapter_guard(void* ctx,const NandProgramIo* io,uint32_t config,
    uint64_t bytes,const uint8_t digest[32]) {
    assert(ctx==&fault && io && io->read && config==(emmc_mode?0xc0462002u:0x01198010u));
    assert(bytes==source_size && confirms==1 && opened_bus==1 && guard_calls==0);
    assert(!hw_reads && !part_exists && !final_exists && !pending_exists && !writes && !erases);
    ++guard_calls;
    /* Hash the fixture in one pass, independently of the adapter's paged reader. */
    NandSha256 sha;uint8_t expected[32];nand_sha256_init(&sha);
    nand_sha256_update(&sha,source,source_size);nand_sha256_final(&sha,expected);
    assert(!memcmp(digest,expected,sizeof expected));
    return fault==RefusedGuard?"Refused by source guard":NULL;
}
static bool review_preview(void* ctx,const NandProgramPlan* plan,uint32_t changed) {
    assert(ctx==&fault && confirms==1 && final_exists && !part_exists);
    assert(!erases && !writes && !pending_exists && plan->pages==source_size/528);
    if(fault==Identical)assert(!changed);
    if(fault==GoodFull || fault==SpareOnly || fault==CancelPreview)assert(changed==1);
    return fault!=CancelPreview;
}
static bool progress(void* ctx,const char* text,uint32_t n,uint32_t total) {
    (void)ctx;assert(n<=total);
    if(!strcmp(text,"Verify recovery backup")) {
        final_backup_phase=true;
        if(fault==BackupChangedAfterWrite && !n)saved[0]^=1;
        if(fault==CancelBackupVerify)return false;
    }
    if(fault==EvidenceMismatch && !strcmp(text,"Second backup read") && !n) {staged[0]^=1;target[0]^=1;}
    if(fault==ChangedSource && !strcmp(text,"Second backup read") && n==0) {
        source[0]^=1;nand_ecc_update(source);
    }
    if(fault==CancelAfterWrite && !strcmp(text,"Program console image") && n)return false;
    if(fault==SkippedChanged && !strcmp(text,"Verify entire target") && !n)target[40*528]^=1;
    /* Simulate a wrong live byte and an SD read returning that same wrong
     * byte during comparison. A later source rehash alone cannot catch it. */
    if(fault==TransientPair && !strcmp(text,"Verify entire target")) {
        if(!n) {source[0]^=1;target[0]^=1;}
        if(n==32)source[0]^=1;
    }
    if(fault==CancelVerify && !strcmp(text,"Verify entire target"))return false;
    if((fault==PublishedCancel && !strcmp(text,"Verify published file") && !n) ||
       (fault==PublishedMidCancel && !strcmp(text,"Verify published file") && n==16384))return false;
    if(fault==FinalBackupCancel && !strcmp(text,"Backup complete"))return false;
    return !(fault==CancelBackup && !strcmp(text,"Save full backup") && n==32);
}
static bool check_progress(void* ctx,uint32_t done,uint32_t total) {
    assert(ctx && done<=total);
    return !(total && ((check_fault==CheckCancel && !done) || (check_fault==CheckFinalCancel && done==total)));
}
static void check_backup_tests(Storage* storage,DialogsApp* dialogs) {
    NandWriteRecord r;assert(nand_write_decode(record_data,sizeof record_data,&r) && r.backup_bound);
    unsigned bus_reads=hw_reads,bus_writes=writes,bus_opens=opened_bus;
    checking_backup=true;
    for(check_fault=CheckGood;check_fault<=CheckFinalCancel;++check_fault) {
        check_sizes=0;NandWriteBackupResult result=nand_write_check_backup(storage,&r,check_progress,&r);
        NandWriteBackupResult expected=check_fault==CheckGood?NandWriteBackupOk:check_fault==CheckAlloc?NandWriteBackupNoMemory:
            check_fault==CheckSize || check_fault==CheckFinalSize || check_fault==CheckSizeStatus || check_fault==CheckFinalSizeStatus?NandWriteBackupChanged:
            check_fault==CheckCancel || check_fault==CheckFinalCancel?NandWriteBackupCancelled:NandWriteBackupIoError;
        assert(result==expected);
    }
    check_fault=CheckGood;check_sizes=0;saved[0]^=1;
    assert(nand_write_check_backup(storage,&r,check_progress,&r)==NandWriteBackupChanged);saved[0]^=1;
    r.backup_sha256[0]^=1;assert(nand_write_check_backup(storage,&r,NULL,NULL)==NandWriteBackupChanged);r.backup_sha256[0]^=1;
    r.backup_bound=false;assert(nand_write_check_backup(storage,&r,NULL,NULL)==NandWriteBackupLegacy);r.backup_bound=true;
    pending_exists=true;archived=false;request_check=true;review_button=DialogMessageButtonLeft;
    nand_write_review_action(storage,dialogs,check_progress,&r);
    assert(pending_exists && !archived && !strcmp(title,"Backup matches") && strstr(report,"Console not checked."));
    assert(strstr(report,"Compare to console."));
    request_check=true;archive_checked=true;review_button=DialogMessageButtonRight;archive_button=DialogMessageButtonLeft;
    nand_write_review_action(storage,dialogs,check_progress,&r);
    assert(pending_exists && !archived && !strcmp(title,"Recorded backup") && !strcmp(report,r.backup));
    archive_checked=false;review_button=DialogMessageButtonLeft;archive_button=DialogMessageButtonRight;
    saved[0]^=1;request_check=true;nand_write_review_action(storage,dialogs,check_progress,&r);
    assert(pending_exists && !archived && !strcmp(title,"Check failed"));saved[0]^=1;
    review_button=DialogMessageButtonRight;request_check=true;check_fault=CheckCancel;
    unsigned before=confirms;nand_write_review_action(storage,dialogs,check_progress,&r);
    assert(confirms==before+1 && !strcmp(title,"Check cancelled") && pending_exists && !archived);
    check_fault=CheckGood;pending_exists=false;archived=true;checking_backup=false;
    assert(hw_reads==bus_reads && writes==bus_writes && opened_bus==bus_opens);
}
static bool resume_destination(Storage* storage,const char* path,uint64_t bytes,bool emmc,FuriString* out) {
    assert(storage && !strcmp(path,part) && bytes==staged_size);
    furi_string_printf(out,"/ext/apps_data/zeroflasher360/resumed.%s",emmc?"emmc":"nand");
    return true;
}
static void resume_tests(Storage* storage) {
    for(unsigned mode=0;mode<2;++mode) {
        unsigned sector=mode?512:528;
        NandBus bus={.active=true,.emmc=mode,.config=mode?0xc0462002:0x23010};
        NandReadJob job;
        FuriString path={0};
        NandBackupEvidence evidence;
        fault=CancelBackup;part_exists=final_exists=false;writes=erases=0;
        for(unsigned p=0;p<512;++p)memset(target+p*528,(int)p,528);
        assert(nand_read_prepare(storage,&bus,512,sector,&job) && !job.resume);
        assert(!nand_read_continue(storage,&bus,512,sector,&path,progress,NULL,&evidence,resume_destination,&job));
        assert(part_exists && staged_size==32*sector && !evidence.bytes && !final_exists);
        fault=Good;
        target[40*528]^=1;
        assert(nand_read_prepare(storage,&bus,512,sector,&job) && !job.resume && strcmp(job.stage,part));
        target[40*528]^=1;
        assert(nand_read_prepare(storage,&bus,512,sector,&job) && job.resume && !strcmp(job.stage,part));
        target[40*528]^=1;
        assert(!nand_read_continue(storage,&bus,512,sector,&path,progress,NULL,&evidence,resume_destination,&job));
        assert(job.state==NandReadChanged && !evidence.bytes);
        target[40*528]^=1;
        staged[0]^=1;
        assert(!nand_read_continue(storage,&bus,512,sector,&path,progress,NULL,&evidence,resume_destination,&job));
        assert(job.state==NandReadChanged && staged_size==32*sector && !evidence.bytes);
        staged[0]^=1;
        staged_size+=7; /* torn sector */
        assert(nand_read_prepare(storage,&bus,512,sector,&job) && job.resume);
        hw_reads=0;
        assert(nand_read_continue(storage,&bus,512,sector,&path,progress,NULL,&evidence,resume_destination,&job));
        assert(hw_reads==64+1024 && part_exists && final_exists && evidence.bytes==512*sector);
        assert(!writes && !erases && job.state==NandReadComplete);
        for(unsigned p=0;p<512;++p)assert(!memcmp(saved+p*sector,target+p*528,sector));
    }
    puts("Resume: NAND and eMMC, cancelled stage, different console, corrupt prefix and torn sector passed");
}
static void backup_failure_tests(Storage* storage) {
    const Fault failures[]={SyncFail,CloseFail,RenameFail,ShortWrite,CorruptBackup,CancelBackup,FinalBackupCancel,EvidenceMismatch,BackupHandleAlloc,PublishedOpen,PublishedSize,PublishedRead,PublishedShort,
        PublishedCorrupt,PublishedFinalSize,PublishedClose,PublishedCancel,PublishedMidCancel,
        PublishedOpenStatus,PublishedReadStatus,PublishedSizeStatus,PublishedCloseStatus,
        StageOpenStatus,StageWriteStatus,StageReadStatus,StageSyncStatus,StageSeekStatus,StageCloseStatus,RenamePartial};
    for(unsigned i=0;i<sizeof failures/sizeof *failures;++i) {
        fault=failures[i];file_error=FSE_OK;confirms=1;hw_reads=erases=writes=0;part_exists=final_exists=false;
        for(unsigned p=0;p<64;++p)memset(target+p*528,(int)p,528);
        NandBus bus={.active=true,.emmc=true};FuriString* path=furi_string_alloc();NandBackupEvidence e;memset(&e,0xa5,sizeof e);
        assert(!nand_backup_create_evidence(storage,&bus,64,512,"dump",path,progress,NULL,&e) && !erases && !writes);
        if(((fault>=PublishedOpen && fault<=PublishedCloseStatus) && fault!=PublishedCancel) || fault==FinalBackupCancel) {
            assert(final_exists && (fault==FinalBackupCancel?!part_exists:part_exists));
        } else if(fault==RenamePartial)assert(final_exists && part_exists);
        else assert(!final_exists);
        assert(hw_reads<=128);
        if(fault==FinalBackupCancel)assert(e.bytes==64*512);
        else {const uint8_t* bytes=(const uint8_t*)&e;for(unsigned b=0;b<sizeof e;++b)assert(!bytes[b]);}
        furi_string_free(path);
    }
    fault=Good;
}
static void backup_space_tests(Storage* storage) {
    for(unsigned sector=512;sector<=528;sector+=16)for(unsigned enough=0;enough<2;++enough) {
        fault=Good;confirms=hw_reads=erases=writes=0;
        part_exists=final_exists=false;staged_size=saved_size=0;
        space_budget=2u*64u*sector+1048576u-(enough?0u:1u);
        NandBus bus={.active=true,.emmc=sector==512};
        FuriString* path=furi_string_alloc();NandBackupEvidence evidence;
        bool ok=nand_backup_create_evidence(storage,&bus,64,sector,"dump",path,progress,NULL,&evidence);
        assert(ok==(bool)enough && !erases && !writes);
        if(enough)assert(hw_reads==128 && final_exists && !part_exists && evidence.bytes==64u*sector);
        else assert(!hw_reads && !part_exists && !final_exists && !evidence.bytes);
        furi_string_free(path);
    }
    space_budget=UINT64_MAX;
    puts("Backup space: NAND/eMMC reject one byte below two copies plus reserve; exact capacity publishes");
}
static void pending_status_tests(void) {
    Storage storage={0};fault=Good;
    NandWriteRecord r={.config=0x01198010,.source_bytes=16896,.backup_bound=true};
    strcpy(r.source,"/ext/source.nand");strcpy(r.backup,"/ext/apps_data/zeroflasher360/backup.nand");
    const char* outside[]={"/ext/nand360/backup.nand", "/ext/apps_data/zeroflasher360-old/backup.nand"};
    for(unsigned i=0;i<2;++i) {
        NandWriteRecord old=r;
        strcpy(old.backup,outside[i]);
        pending_exists=archive_exists=false;
        assert(!nand_write_begin(&storage,&old) && !pending_exists);
        assert(nand_write_encode(&old,record_data));
        pending_exists=true;record_size=sizeof record_data;
        NandWriteRecord copy;
        assert(nand_write_load(&storage,&copy)==NandWritePending);
        assert(!nand_write_archive(&storage,&copy,false) && pending_exists && !archive_exists);
    }
    for(pending_status=POpen;pending_status<=PReadClose;++pending_status) {
        pending_exists=archived=archive_exists=false;record_size=0;
        assert(!nand_write_begin(&storage,&r) && pending_exists);
    }
    pending_status=PGood;pending_exists=false;assert(nand_write_begin(&storage,&r));
    pending_exists=false;
    puts("Prewrite record: eight successful-I/O error-status refusals retained pending state");
}
static void archive_tests(void) {
    Storage storage={0};fault=Good;archive_testing=true;
    for(unsigned legacy=0;legacy<2;++legacy)for(unsigned verified=0;verified<2;++verified) {
        for(archive_fault=AOk;archive_fault<=AStat;++archive_fault) {
            NandWriteRecord r={.config=0x01198010,.source_bytes=16896,.backup_bound=!legacy};
            strcpy(r.source,"/ext/source.nand");strcpy(r.backup,"/ext/apps_data/zeroflasher360/prewrite_backup_0001.nand");
            assert(nand_write_encode(&r,record_data));record_size=sizeof record_data;
            uint8_t before[NAND_WRITE_RECORD_BYTES];memcpy(before,record_data,sizeof before);
            pending_exists=true;archived=archive_exists=false;archive_allocs=archive_removes=archive_sizes=0;
            archive_size=0;memset(archive_data,0xa5,sizeof archive_data);
            if(archive_fault==ACollision) {archive_exists=true;archive_size=7;memset(archive_data,0x5a,7);}
            bool ok=nand_write_archive(&storage,&r,verified);
            assert(ok==(archive_fault==AOk && !(legacy && verified)));
            if(legacy && verified) {assert(pending_exists && archive_exists==(archive_fault==ACollision) && !archive_removes);continue;}
            if(archive_fault==AOk || archive_fault==ARemoveAfter || archive_fault==AStatAfter) {
                assert(!pending_exists && archived && archive_exists && archive_removes==1);
                assert(archive_size==sizeof before && !memcmp(before,archive_data,sizeof before));
                if(archive_fault==AOk) {
                    NandWriteRecord found;
                    assert(nand_write_find_backup(&storage,r.backup,&found)==!legacy);
                    assert(!nand_write_find_backup(&storage,"/ext/apps_data/zeroflasher360/other.nand",&found));
                }
            } else {
                assert(pending_exists && !archived);
                assert(archive_removes==(archive_fault==ARemove?1u:0u));
                if(archive_fault!=APendingChanged)assert(!memcmp(before,record_data,sizeof before));
                if(archive_fault==ARace || archive_fault==ACollision)assert(archive_size==7 && archive_data[0]==0x5a);
            }
            if(archive_exists && pending_exists) {
                uint8_t retained[NAND_WRITE_RECORD_BYTES];memcpy(retained,archive_data,sizeof retained);
                ArchiveFault original=archive_fault;archive_fault=AOk;
                NandWriteRecord saved_record;
                bool identical = archive_size==NAND_WRITE_RECORD_BYTES &&
                    nand_write_decode(archive_data,archive_size,&saved_record) &&
                    !memcmp(record_data,archive_data,NAND_WRITE_RECORD_BYTES) && !(legacy && verified);
                assert(nand_write_archive(&storage,&r,verified)==identical);
                assert(pending_exists==!identical && !memcmp(retained,archive_data,sizeof retained));
                /* Continue the original fault loop, not the retry's setting. */
                archive_fault=original;
            }
        }
    }
    archive_testing=false;archive_fault=AOk;pending_exists=archived=archive_exists=false;
    puts("Archive protocol: 3 allowed legacy/bound review/verified modes, 33 faults each, retained collisions and no SDK rename passed");
}
static void sign_record(uint8_t* data) {
    NandSha256 sha;nand_sha256_init(&sha);nand_sha256_update(&sha,data,608);nand_sha256_final(&sha,data+608);
}
static void record_tests(void) {
    NandWriteRecord r={.config=0x01198010,.source_bytes=16896,.data_offset=16384},out;
    strcpy(r.source,"/ext/apps_data/zeroflasher360/source.nand");strcpy(r.backup,"/ext/apps_data/zeroflasher360/prewrite_backup_0001.nand");
    for(unsigned i=0;i<32;++i)r.source_sha256[i]=(uint8_t)i;
    uint8_t data[NAND_WRITE_RECORD_BYTES],bad[NAND_WRITE_RECORD_BYTES];assert(nand_write_encode(&r,data));
    assert(nand_write_decode(data,sizeof data,&out) && !memcmp(&r,&out,sizeof r));
    for(unsigned i=0;i<sizeof data;++i) {
        memcpy(bad,data,sizeof bad);bad[i]^=1;assert(!nand_write_decode(bad,sizeof bad,&out));
        for(unsigned j=0;j<sizeof out;++j)assert(!((uint8_t*)&out)[j]);
    }
    for(unsigned n=0;n<sizeof data;++n)assert(!nand_write_decode(data,n,&out));
    const unsigned invalid[]={0,8,12,16,20,56,63,64,65,100,319,320,400,575,576,607};
    for(unsigned i=0;i<sizeof invalid/sizeof *invalid;++i) {
        memcpy(bad,data,sizeof bad);bad[invalid[i]]^=0x80;sign_record(bad);assert(!nand_write_decode(bad,sizeof bad,&out));
    }
    const uint32_t configs[]={0x01198010,0x01198030,0x00023010,0x00043000,0x008A3020,0x008C3020,0x00AA3020,0x00AC3020,0xc0462002};
    for(unsigned i=0;i<sizeof configs/sizeof *configs;++i) {
        NandGeometry g;r.config=configs[i];r.data_offset=0;
        if(r.config==0xc0462002)r.source_bytes=512;
        else {assert(nand_geometry_from_config(r.config,&g));r.source_bytes=g.pages_per_block*528;}
        assert(nand_write_encode(&r,data) && nand_write_decode(data,sizeof data,&out));
    }
    r.config=1;assert(!nand_write_encode(&r,data));r.config=0xc0462002;r.source_bytes=513;assert(!nand_write_encode(&r,data));
    r.source_bytes=512;memset(r.source,'a',sizeof r.source);assert(!nand_write_encode(&r,data));
    strcpy(r.source,"/ext/../source.nand");assert(!nand_write_encode(&r,data));
    strcpy(r.source,r.backup);assert(!nand_write_encode(&r,data));
    Storage storage={0};fault=Good;pending_exists=archived=archive_exists=false;
    strcpy(r.source,"/ext/source.nand");assert(!nand_write_begin(&storage,&r));assert(!nand_write_archive(&storage,&r,true));r.backup_bound=true;assert(nand_write_begin(&storage,&r));
    assert(!nand_write_begin(&storage,&r)); /* never overwrite pending */
    NandWriteRecord foreign=r;foreign.source_sha256[0]^=1;
    assert(!nand_write_archive(&storage,&foreign,true) && pending_exists);
    DialogsApp dialogs={0};review_button=DialogMessageButtonLeft;
    nand_write_review_action(&storage,&dialogs,NULL,NULL);assert(pending_exists && !archived);
    review_button=DialogMessageButtonBack;nand_write_review_action(&storage,&dialogs,NULL,NULL);assert(pending_exists && !archived);
    review_button=DialogMessageButtonRight;
    for(archive_button=DialogMessageButtonBack;archive_button<=DialogMessageButtonLeft;++archive_button) {
        unsigned before=confirms;nand_write_review_action(&storage,&dialogs,NULL,NULL);
        assert(confirms==before+2 && pending_exists && !archived && !archive_exists);
    }
    archive_button=DialogMessageButtonRight;
    nand_write_review_action(&storage,&dialogs,NULL,NULL);
    assert(!pending_exists && archived && !strcmp(title,"Review archived") && strstr(report,"No data restored."));
    /* v2 digest bytes are canonical and protected by the whole-record hash. */
    for(unsigned i=0;i<32;++i)r.backup_sha256[i]=(uint8_t)(128+i);
    assert(nand_write_encode(&r,data) && nand_write_decode(data,sizeof data,&out) && out.backup_bound && !memcmp(out.backup_sha256,r.backup_sha256,32));
    for(unsigned i=0;i<sizeof data;++i) {memcpy(bad,data,sizeof bad);bad[i]^=1;assert(!nand_write_decode(bad,sizeof bad,&out));}
    /* Path limits leave room for immutable archive suffixes. */
    memset(r.source,'s',255);memcpy(r.source,"/ext/",5);r.source[255]=0;
    memset(r.backup,'b',240);memcpy(r.backup,"/ext/",5);r.backup[240]=0;
    assert(nand_write_encode(&r,data) && nand_write_decode(data,sizeof data,&out));
    r.backup[240]='b';r.backup[241]=0;assert(!nand_write_encode(&r,data));
}
int main(int argc,char** argv) {
    int shard=-1;
    if(argc==2 && !strncmp(argv[1],"--shard=",8)) {
        assert(strlen(argv[1])==9 && argv[1][8]>='0' && argv[1][8]<='3');
        shard=argv[1][8]-'0';argc=1;
    }
    (void)argv;
    if(argc==2 && !strcmp(argv[1],"--backup-evidence")) {
        target=malloc(64*528);saved=malloc(64*528);staged=malloc(64*528);assert(target && saved && staged);
        for(unsigned p=0;p<64;++p)memset(target+p*528,(int)p,528);
        Storage storage={0};NandBus bus={.active=true,.emmc=true};FuriString* path=furi_string_alloc();NandBackupEvidence e;
        assert(nand_backup_create_evidence(&storage,&bus,64,512,"dump",path,progress,NULL,&e));
        uint8_t header[4];for(unsigned i=0;i<4;++i)header[i]=(uint8_t)(e.bytes>>(8*i));
        assert(fwrite(header,1,4,stdout)==4 && fwrite(e.sha256,1,32,stdout)==32);
        furi_string_free(path);free(target);free(saved);free(staged);return 0;
    }
    if(argc==2) {
        NandWriteRecord r={.config=0x01198010,.source_bytes=16896,.data_offset=16384};uint8_t data[NAND_WRITE_RECORD_BYTES];
        strcpy(r.source,"/ext/apps_data/zeroflasher360/source.nand");strcpy(r.backup,"/ext/apps_data/zeroflasher360/prewrite_backup_0001.nand");
        for(unsigned i=0;i<32;++i)r.source_sha256[i]=(uint8_t)i;
        if(!strcmp(argv[1],"--record-v2")) {r.backup_bound=true;for(unsigned i=0;i<32;++i)r.backup_sha256[i]=(uint8_t)(128+i);}
        assert(nand_write_encode(&r,data));assert(fwrite(data,1,sizeof data,stdout)==sizeof data);return 0;
    }
    if(shard<0 || shard==0){record_tests();archive_tests();pending_status_tests();}
    target=malloc(98304*528);saved=malloc(98304*528);staged=malloc(98304*528);assert(target && saved && staged);Storage s={0};DialogsApp d={0};
    for(fault=Good;fault<=CancelPreview;++fault) {
        if(shard>=0 && (int)fault%4!=shard)continue;
        confirms=hw_reads=erases=writes=opened_bus=0;final_backup_phase=false;part_exists=final_exists=pending_exists=archived=archive_exists=false;record_size=0;title[0]=0;
        guard_calls=0;
        bool full=fault==GoodFull || fault==Identical || fault==SkippedChanged || fault==MissingGuard || fault==RefusedGuard || fault==TransientPair;
        source_size=full?BYTES:fault==CancelAfterWrite?33792:16896;
        memset(target,255,BYTES);memset(source,255,sizeof source);
        for(unsigned p=0;p<32;++p) {memset(source+p*528,0x5a,512);nand_ecc_update(source+p*528);}
        if(fault==Identical || fault==SpareOnly)memset(source,255,source_size);
        if(fault==SpareOnly) {source[31*528+513]=5;nand_ecc_update(source+31*528);}
        if(fault==SourceEcc)source[17]^=1;
        if(fault==PendingWrite || fault==CorruptRecord) {
            NandWriteRecord r={.config=0x01198010,.source_bytes=16896};
            strcpy(r.source,"/ext/source.nand");strcpy(r.backup,"/ext/apps_data/zeroflasher360/prewrite_backup_0001.nand");
            assert(nand_write_encode(&r,record_data));record_size=sizeof record_data;pending_exists=true;
            if(fault==CorruptRecord)record_data[100]^=1;
        }
        selected_source=fault==FinalCancel?"/ext/very_long_backup_for_console_0043.nand":"/ext/source.nand";
        bool passed=nand_program_action_previewed(&s,&d,fault==PartSource?"/ext/source.part":selected_source,
            fault==InvalidRange?512:0,full || fault==FullMismatch,progress,&fault,
            fault==MissingGuard?NULL:adapter_guard,fault==MissingLink?NULL:prepare_link,review_preview);
        if(fault==CancelPreview)assert(confirms==1 && !passed && strstr(report,"Preview cancelled."));
        assert(passed==(fault==Good || fault==GoodFull || fault==Identical || fault==SpareOnly));
        if(passed)assert(strstr(report,"Full NAND checked") && strstr(report,"Backup checked") && strstr(report,"source.nand"));
        if(fault==MissingLink || fault==LinkFailed) {
            assert(!opened_bus && !guard_calls && confirms==(fault==LinkFailed));
            assert(!hw_reads && !part_exists && !final_exists && !pending_exists);
        }
        if(fault==MissingGuard || fault==RefusedGuard) {
            assert(guard_calls==(fault==RefusedGuard) && opened_bus==guard_calls && confirms==guard_calls);
            assert(!hw_reads && !part_exists && !final_exists && !pending_exists && !archive_exists);
        }
        if(fault==SourceEcc || fault==PendingWrite || fault==CorruptRecord)assert(!guard_calls);
        if(fault==Identical) {
            assert(!writes && !erases && !pending_exists && !archived && !archive_exists);
            assert(final_exists && strstr(report,"Already identical") && !strcmp(title,"Image verified"));
        } else if(fault==Good || fault==GoodFull || fault==SpareOnly) {
            assert(guard_calls==1);
            assert(erases==1 && writes==32 && final_exists && !strcmp(title,"Write verified"));
            assert(strstr(report,"Readback passed.") && strstr(report,final));
            assert(archived && !pending_exists);
            if(fault==Good)check_backup_tests(&s,&d);
            assert(!memcmp(target,source,source_size));
            for(unsigned i=(unsigned)source_size;i<BYTES;++i)assert(target[i]==255);
            for(unsigned i=0;i<BYTES;++i)assert(saved[i]==255);
        } else if(fault==TransientPair || fault==SkippedChanged || fault==ArchiveOpen || fault==EraseFailure || fault==PageFailure ||
                  fault==CancelAfterWrite || fault==CancelVerify || fault==InputCloseFailure ||
                  fault==BackupChangedAfterWrite || fault==CancelBackupVerify || fault==BackupFinalReadFailure ||
                  fault==BackupInputCloseFailure || fault==BackupSizeAfterWrite) {
            assert(erases && pending_exists && !archived && !strcmp(title,"Write uncertain"));
            assert(strstr(report,"Leave console off.") && strstr(report,"Settings\n> Recovery\n> Check SD write"));
            if(fault==TransientPair)assert(strstr(report,"Readback hash differs."));
            if(fault==SkippedChanged)assert(strstr(report,"Console mismatch\nPage 40"));
            if(fault==PageFailure)assert(strstr(report,"Write\nPage 0"));
            if(fault==EraseFailure)assert(strstr(report,"Erase\nPage 0"));
            NandWriteRecord r;assert(nand_write_load(&s,&r)==NandWritePending);
            unsigned old=erases,opened=opened_bus;
            nand_program_action(&s,&d,"/ext/source.nand",0,false,progress,&fault,adapter_guard,prepare_link);
            assert(erases==old && opened_bus==opened); /* review cannot continue a write */
        } else {
            if(erases || writes)fprintf(stderr,"unexpected write fault=%u\n",(unsigned)fault);
            assert(!erases && !writes);
            if(fault==InitialCancel || fault==FinalCancel || fault==CancelBackup) {
                assert(!strcmp(title,"No write started"));
                assert(strstr(report,fault==CancelBackup?"Backup cancelled.":"Cancelled."));
            }
            if(fault==ShortWrite || fault==CancelBackup || fault==PublishedShort) {
                assert(strstr(report,"Attempted path:") && !strstr(report,"Keep SD backup:"));
            }
            for(unsigned i=0;i<BYTES;++i)assert(target[i]==(i==0 && (fault==BackupTargetChanged || fault==EvidenceMismatch)?254:255));
        }
        if(fault==InitialCancel || fault==PartSource)assert(!opened_bus);
    }
    if(shard>=0 && shard!=3){free(target);free(saved);free(staged);puts("Console adapter shard passed");return 0;}
    fault=Good;confirms=hw_reads=erases=writes=0;part_exists=final_exists=pending_exists=archived=archive_exists=false;
    NandBus bus={.active=true,.emmc=true};FuriString* path=furi_string_alloc();
    for(unsigned p=0;p<64;++p)memset(target+p*528,(int)p,528);
    assert(nand_backup_create(&s,&bus,64,512,"dump",path,progress,NULL));
    assert(saved_size==64*512 && strstr(furi_string_get_cstr(path),".emmc"));
    for(unsigned p=0;p<64;++p)for(unsigned i=0;i<512;++i)assert(saved[p*512+i]==p);
    assert(hw_reads==128 && published_reads>=64 && published_sizes>=2 && !erases && !writes);furi_string_free(path);
    backup_failure_tests(&s);
    backup_space_tests(&s);
    resume_tests(&s);
    emmc_mode=true;
    for(unsigned attempt=0;attempt<2;++attempt) {
        fault=attempt?PageFailure:Good;confirms=hw_reads=erases=writes=opened_bus=0;final_backup_phase=false;
        part_exists=final_exists=pending_exists=archived=archive_exists=false;source_size=512;
        memset(source,0x5a,512);memset(target,255,98304*528);
        guard_calls=0;
        nand_program_action(&s,&d,"/ext/source.nand",0,false,progress,&fault,adapter_guard,prepare_link);
        assert(guard_calls==1);
        assert(!erases && writes==1 && final_exists);
        assert(attempt?(pending_exists && !archived):(!pending_exists && archived));
        if(!attempt)assert(!memcmp(target,source,512) && !strcmp(title,"Write verified") && strstr(report,"48 MiB area checked"));
        else assert(!strcmp(title,"Write uncertain"));
    }
    free(target);free(saved);free(staged);puts("Production console adapter: write/record faults plus eMMC backup passed; full/range modes, source rehash, complete backup, final confirmation, untouched bytes and no-erase failure gates retained");return 0;
}
