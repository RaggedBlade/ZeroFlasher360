/* SPDX-License-Identifier: GPL-2.0-only */
/* Reuse the production adapter's storage model, not a second backup algorithm. */
#define main adapter_fixture_main
#define storage_file_read fixture_read
#define storage_file_write fixture_write
#define storage_file_open fixture_open
#define storage_common_stat fixture_stat
#define nand_bus_read_page fixture_bus_read
#include "../../tests/test_program_adapter.c"
#undef main
#undef storage_file_read
#undef storage_file_write
#undef storage_file_open
#undef storage_common_stat
#undef nand_bus_read_page

static unsigned stage_reads,stage_writes,bus_attempts,allocation_attempts,peak_bytes;
static unsigned total_reads,total_writes;
static unsigned fail_stage_read,fail_stage_write,fail_bus_read,corrupt_at;
static unsigned cancel_page;static const char* cancel_stage;
static bool force_oom,limit_to_eight;
#ifdef TEST_BASELINE_EIGHT
static const bool baseline_eight=true;
#else
static const bool baseline_eight=false;
#endif
static void* live_buffer;
static File* stage_handle;
static const char* const* occupied;
static const char* stat_error;

FS_Error storage_common_stat(Storage* storage,const char* path,void* info) {
    if(stat_error && !strcmp(path,stat_error))return FSE_ERROR;
    for(unsigned i=0;occupied && occupied[i];++i)
        if(!strcmp(path,occupied[i]))return FSE_OK;
    return fixture_stat(storage,path,info);
}

void* nand_test_buffer_alloc(size_t size) {
    ++allocation_attempts;assert(!live_buffer && size>=1024 && size<=16896);
    if(force_oom)return NULL;
    live_buffer=malloc(size);assert(live_buffer);peak_bytes=(unsigned)size;
    return live_buffer;
}
void nand_test_buffer_free(void* buffer) {
    assert(buffer==live_buffer);free(buffer);live_buffer=NULL;
}
bool storage_file_open(File* file,const char* path,int mode,int how) {
    if(how==FSOM_CREATE_NEW && !strstr(path,".part"))assert(!live_buffer);
    if(how==FSOM_CREATE_NEW && strstr(path,".part"))stage_handle=file;
    return fixture_open(file,path,mode,how);
}
size_t storage_file_write(File* file,const void* data,size_t size) {
    ++total_writes;
    if(file->handle==staged) {
        ++stage_writes;
        if(stage_writes==fail_stage_write)return fixture_write(file,data,size-1);
    }
    return fixture_write(file,data,size);
}
size_t storage_file_read(File* file,void* data,size_t size) {
    ++total_reads;
    if(file->handle==staged && !final_exists) {
        ++stage_reads;
        if(stage_reads==fail_stage_read)return fixture_read(file,data,size-1);
        size_t start=file->position,n=fixture_read(file,data,size);
        if(corrupt_at>=start && corrupt_at-start<n)((uint8_t*)data)[corrupt_at-start]^=1;
        return n;
    }
    return fixture_read(file,data,size);
}
bool nand_bus_read_page(NandBus* bus,uint32_t page,uint8_t data[528]) {
    if(++bus_attempts==fail_bus_read)return false;
    return fixture_bus_read(bus,page,data);
}
static bool batch_progress(void* context,const char* stage,uint32_t done,uint32_t total) {
    (void)context;assert(done<=total);
    return !cancel_stage || strcmp(stage,cancel_stage) || done!=cancel_page;
}
static void reset_batch(unsigned sector) {
    assert(!live_buffer);
    nand_optional_mock_reset();
    if(limit_to_eight)nand_optional_mock.max_block=4224u+8192u+32u;
    fault=Good;file_error=FSE_OK;space_budget=UINT64_MAX;
    confirms=hw_reads=erases=writes=opened_bus=0;
    final_backup_phase=checking_backup=request_check=false;
    part_exists=final_exists=pending_exists=archived=archive_exists=false;
    staged_size=saved_size=source_size=0;part[0]=final[0]=0;
    emmc_mode=sector==512;
    stage_reads=stage_writes=bus_attempts=allocation_attempts=peak_bytes=0;
    total_reads=total_writes=0;
    fail_stage_read=fail_stage_write=fail_bus_read=0;corrupt_at=UINT32_MAX;
    cancel_stage=NULL;cancel_page=0;
    stage_handle=NULL;occupied=NULL;stat_error=NULL;
}
static bool run_batch(unsigned sector,unsigned pages,NandBackupEvidence* evidence) {
    Storage storage={0};NandBus bus={.active=true,.emmc=sector==512};
    FuriString* path=furi_string_alloc();
    bool ok=nand_backup_create_evidence(&storage,&bus,pages,sector,"dump",path,batch_progress,NULL,evidence);
    assert(!live_buffer && !erases && !writes);
    if(!ok) {
        const uint8_t* bytes=(const uint8_t*)evidence;
        for(size_t i=0;i<sizeof *evidence;++i)assert(!bytes[i]);
    }
    furi_string_free(path);return ok;
}
static void healthy_cases(bool baseline) {
    const unsigned counts[]={1,7,8,9,31,32,33,63,64,65};
    for(unsigned sector=512;sector<=528;sector+=16)for(unsigned oom=0;oom<3;++oom)
        for(size_t n=0;n<sizeof counts/sizeof *counts;++n) {
            unsigned pages=counts[n];limit_to_eight=oom==2;reset_batch(sector);force_oom=oom==1;
            NandBackupEvidence evidence;assert(run_batch(sector,pages,&evidence));
            unsigned capacity=baseline || oom==1?1u:(baseline_eight || oom==2?8u:32u);
            unsigned expected=(pages+capacity-1)/capacity;
            assert(stage_reads==expected && stage_writes==expected && hw_reads==2*pages);
            assert(bus_attempts==2*pages && evidence.bytes==pages*sector && saved_size==pages*sector);
            assert(final_exists && !part_exists);
            unsigned attempts=baseline?0u:(baseline_eight?1u:(pages==1?0u:(oom==1 && pages>8?2u:1u)));
            unsigned expected_peak=baseline || oom==1?0u:(baseline_eight?4224u:(pages==1?0u:(pages<capacity?pages:capacity)*sector+528u-sector));
            assert(allocation_attempts==attempts && peak_bytes==expected_peak);
            for(unsigned p=0;p<pages;++p)assert(!memcmp(saved+p*sector,target+p*528,sector));
            printf("Backup batch sector=%u pages=%u oom=%u writes=%u reads=%u console=%u peak=%u sha=",
                   sector,pages,oom,stage_writes,stage_reads,hw_reads,peak_bytes);
            for(unsigned i=0;i<32;++i)printf("%02x",evidence.sha256[i]);
            printf(" total_reads=%u total_writes=%u\n",total_reads,total_writes);
        }
}
static void fault_cases(void) {
    unsigned checked=0;
    for(unsigned sector=512;sector<=528;sector+=16)for(unsigned oom=0;oom<3;++oom) {
        limit_to_eight=oom==2;
        unsigned requests=oom==1?65u:(baseline_eight || oom==2?9u:3u);
        for(unsigned phase=0;phase<3;++phase)for(unsigned at=1;at<=(phase==2?130:requests);++at) {
            reset_batch(sector);force_oom=oom==1;
            if(phase==0)fail_stage_write=at;
            if(phase==1)fail_stage_read=at;
            if(phase==2)fail_bus_read=at;
            NandBackupEvidence evidence;assert(!run_batch(sector,65,&evidence));
            assert(!final_exists && part_exists);++checked;
        }
        for(unsigned phase=0;phase<2;++phase) {
            reset_batch(sector);force_oom=oom==1;
            cancel_stage=phase?"Second backup read":"Save full backup";cancel_page=32;
            NandBackupEvidence evidence;assert(!run_batch(sector,65,&evidence));
            assert(!final_exists && part_exists && hw_reads==(phase?97u:32u));++checked;
        }
        const unsigned offsets[]={0,sector-1,sector,8*sector-1,8*sector,32*sector-1,32*sector,65*sector-1};
        for(size_t i=0;i<sizeof offsets/sizeof *offsets;++i) {
            reset_batch(sector);force_oom=oom==1;corrupt_at=offsets[i];
            NandBackupEvidence evidence;assert(!run_batch(sector,65,&evidence));
            assert(!final_exists && part_exists);++checked;
        }
    }
    limit_to_eight=false;
    for(unsigned sector=512;sector<=528;sector+=16) {
        reset_batch(sector);force_oom=false;nand_optional_mock.max_block=0;
        NandBackupEvidence evidence;assert(run_batch(sector,65,&evidence));
        assert(!allocation_attempts && stage_reads==65 && stage_writes==65 && hw_reads==130);
        nand_optional_mock_reset();
    }
    printf("Backup guarded-memory fallback: 2 cases passed\n");
    assert(checked==(baseline_eight?1172u:1148u));
    printf("Backup batch faults: %u interrupted/corrupt/cancelled cases passed\n",checked);
}
static const char* family;
static unsigned labels;
static const char* probe_label(Storage* storage,const char* stage,uint64_t bytes) {
    assert(storage && !strcmp(stage,part) && part_exists && !final_exists);
    assert(bytes==staged_size && hw_reads==4 && !live_buffer);
    assert(stage_handle && !storage_file_is_open(stage_handle));
    ++labels;
    return family;
}
static void check_label(const char* prefix,const char* label,const char* expected,unsigned calls) {
    Storage s={0};NandBus bus={.active=true,.emmc=emmc_mode};
    FuriString* path=furi_string_alloc();
    NandBackupEvidence evidence;memset(&evidence,0xff,sizeof evidence);
    family=label;labels=0;
    bool ok=nand_backup_create_labeled(&s,&bus,2,emmc_mode?512:528,prefix,path,
                                        batch_progress,NULL,&evidence,probe_label);
    assert(ok==(expected!=NULL) && labels==calls && !live_buffer && !erases && !writes);
    if(ok) {
        assert(!strcmp(furi_string_get_cstr(path),expected) && !strcmp(final,expected));
        assert(final_exists && !part_exists && evidence.bytes==saved_size);
    } else {
        assert(!final_exists && (!part_exists || !strcmp(furi_string_get_cstr(path),part)));
        for(unsigned i=0;i<sizeof evidence;++i)assert(!((uint8_t*)&evidence)[i]);
    }
    furi_string_free(path);
}
static bool grouped_path(Storage* s,const char* stage,uint64_t bytes,bool emmc,FuriString* dest) {
    (void)probe_label(s,stage,bytes);
    furi_string_printf(dest,"/ext/apps_data/zeroflasher360/Xbox-0123456789ab/Original.%s",emmc?"emmc":"nand");
    return true;
}
static void labeled_cases(void) {
    reset_batch(528);
    Storage s={0};NandBus bus={.active=true};NandBackupEvidence evidence={0};
    FuriString* path=furi_string_alloc();
    labels=0;
    assert(nand_backup_grouped(&s,&bus,2,528,"NAND",path,batch_progress,NULL,&evidence,grouped_path));
    assert(labels==1 && evidence.bytes==1056 && !part_exists && final_exists);
    assert(!strcmp(furi_string_get_cstr(path),"/ext/apps_data/zeroflasher360/Xbox-0123456789ab/Original.nand"));
    furi_string_free(path);
    static const char* const taken[]={
        "/ext/apps_data/zeroflasher360/dump_0001.part","/ext/apps_data/zeroflasher360/Trinity_0001.part",
        "/ext/apps_data/zeroflasher360/Trinity_0002.nand","/ext/apps_data/zeroflasher360/Trinity_0003.emmc",
        "/ext/apps_data/zeroflasher360/Trinity_0004.bin","/ext/apps_data/zeroflasher360/Trinity_0005.nand.verified",
        "/ext/apps_data/zeroflasher360/Trinity_0006.emmc.sha256","/ext/apps_data/zeroflasher360/Trinity_0007.bin.verified",
        "/ext/apps_data/zeroflasher360/Trinity_0008.sha256","/ext/apps_data/zeroflasher360/Trinity_0009.verified",
        "/ext/apps_data/zeroflasher360/Trinity_0010.nand.write-verified","/ext/apps_data/zeroflasher360/Trinity_0011.emmc.write-reviewed",NULL};
    reset_batch(528);occupied=taken;
    check_label("dump","Trinity","/ext/apps_data/zeroflasher360/Trinity_0012.nand",1);
    assert(!strcmp(part,"/ext/apps_data/zeroflasher360/dump_0002.part"));
    reset_batch(512);check_label("dump","Corona","/ext/apps_data/zeroflasher360/Corona_0001.emmc",1);
    reset_batch(528);check_label("mini_original",NULL,"/ext/apps_data/zeroflasher360/mini_original_0001.nand",1);
    reset_batch(528);check_label("dump","../outside","/ext/apps_data/zeroflasher360/dump_0001.nand",1);
    reset_batch(528);check_label("dump","LongLabel12345","/ext/apps_data/zeroflasher360/dump_0001.nand",1);
    reset_batch(528);check_label("../dump","Trinity",NULL,0);
    reset_batch(528);stat_error="/ext/apps_data/zeroflasher360/dump_0001.part";
    check_label("dump","Trinity",NULL,0);assert(!hw_reads && !part_exists);
    reset_batch(528);stat_error="/ext/apps_data/zeroflasher360/Trinity_0001.nand.sha256";
    check_label("dump","Trinity",NULL,1);assert(part_exists);
    reset_batch(528);fault=StageCloseStatus;
    check_label("dump","Trinity",NULL,0);assert(part_exists);
}
int main(int argc,char** argv) {
    bool baseline=argc==2 && !strcmp(argv[1],"--baseline");
    assert(argc==1 || baseline);
    target=malloc(65*528);saved=malloc(65*528);staged=malloc(65*528);
    assert(target && saved && staged);
    for(unsigned p=0;p<65;++p)for(unsigned i=0;i<528;++i)target[p*528+i]=(uint8_t)(p*17+i*3);
    healthy_cases(baseline);
    if(!baseline) {fault_cases();labeled_cases();}
    free(target);free(saved);free(staged);return 0;
}
