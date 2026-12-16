/* SPDX-License-Identifier: GPL-2.0-only */
/* Production journal tests. The Python runner independently constructs the
 * journal bytes. Operation counts include durable checkpoints and witnesses. */
#define main legacy_host_checks_main
#define storage_file_read fixture_host_read
#define storage_file_seek fixture_host_seek
#include "test_host.c"
#undef main
#undef storage_file_read
#undef storage_file_seek

static unsigned seeks;
static int short_at=-1,seek_fail=-1;
static uint16_t short_bytes,read_sizes[16];
static bool trace_reads;
static FILE* replay_trace;
static void begin_trace(const char* directory,const char* leaf) {
    char path[2048];snprintf(path,sizeof path,"%s/%s",directory,leaf);
    replay_trace=fopen(path,"w");assert(replay_trace);
}
static void end_trace(void) {assert(replay_trace && !fclose(replay_trace));replay_trace=NULL;}
static unsigned poll_calls,poll_target,cancelled_reads,cancelled_writes,cancelled_erases;
static bool cancel_on_poll(void* unused) {
    (void)unused;
    if(poll_calls>=poll_target)return true;
    if(++poll_calls<poll_target)return false;
    cancelled_reads=model.reads;cancelled_writes=model.writes;cancelled_erases=model.erases;return true;
}
uint16_t storage_file_read(File* f,void* data,uint16_t size) {
    unsigned call=model.sd_reads;
    if(replay_trace && f->image==&images[0])assert(fprintf(replay_trace,"R,%zu,%u\n",f->offset,(unsigned)size)>0);
    if(trace_reads && call<COUNT_OF(read_sizes))read_sizes[call]=size;
    if((int)call==short_at)size=short_bytes<size?short_bytes:(size?size-1:0);
    return fixture_host_read(f,data,size);
}
bool storage_file_seek(File* f,uint32_t offset,bool absolute) {
    unsigned call=seeks++;
    if(replay_trace && f->image==&images[0])assert(fprintf(replay_trace,"S,%u\n",offset)>0);
    return (int)call!=seek_fail && fixture_host_seek(f,offset,absolute);
}
static void reset_io(void) {
    model.sd_reads=0;model.sd_read_bytes=0;seeks=0;
    short_at=seek_fail=model.read_fail=-1;trace_reads=false;keys.cancelled=false;
}
static uint32_t emmc_page(unsigned ordinal) {
    const uint32_t pages[]={0,1,255,256,0x18000};
    return ordinal%6==5?model.capacity-1:pages[ordinal%6];
}
static void payload(uint8_t data[528],unsigned ordinal) {
    for(unsigned i=0;i<528;++i)data[i]=(uint8_t)(ordinal*37u+i*11u+(i>>4));
}
static void prepare(unsigned count,char path[64],uint8_t original[256][528]) {
    setup(true);reset_io();
    if(original)memcpy(original,model.flash,sizeof model.flash);
    ZfHost* h=start(true);uint8_t data[528];
    for(unsigned i=0;i<count;++i) {
        payload(data,i);assert(!zf_host_command(h,0x57,emmc_page(i),data));
    }
    snprintf(path,64,"%s",zf_host_journal(h));zf_host_free(h);
}
static void dump_image(const char* directory,const char* leaf) {
    char path[2048];int n=snprintf(path,sizeof path,"%s/%s",directory,leaf);
    assert(n>0 && (size_t)n<sizeof path);
    FILE* f=fopen(path,"wb");assert(f);
    assert(fwrite(images[0].bytes,1,images[0].length,f)==images[0].length && !fclose(f));
}
static void undo_healthy(const char* directory,bool emmc,unsigned pages,unsigned count,uint32_t config) {
    uint8_t original[256][528],higher[258][528],data[528];char path[64],leaf[64];
    setup(emmc);reset_io();if(!emmc) {model.config=config;model.erase_pages=pages;model.capacity=pages==32?32768:524288;}
    memcpy(original,model.flash,sizeof original);memcpy(higher,model.higher,sizeof higher);
    ZfHost* h=start(true);
    for(unsigned i=0;i<count;++i) {
        if(emmc)payload(data,i);else memset(data,0x5a,sizeof data);
        assert(!zf_host_command(h,emmc?0x57:3,emmc?emmc_page(i):i*pages,data));
    }
    snprintf(path,sizeof path,"%s",zf_host_journal(h));zf_host_free(h);
    unsigned save_reads=model.sd_reads,save_seeks=seeks,console=model.reads,writes=model.writes,erases=model.erases;
    uint64_t save_bytes=model.sd_read_bytes;
    reset_io();assert(recover(path));
    assert(!memcmp(original,model.flash,sizeof original) && !memcmp(higher,model.higher,sizeof higher));
    assert(model.writes-writes==(emmc?count:pages*count) && model.erases-erases==(emmc?0:count));
    if(emmc)snprintf(leaf,sizeof leaf,"emmc_%u.undo",count);
    else snprintf(leaf,sizeof leaf,"nand_%u.undo",pages);
    dump_image(directory,leaf);
    printf("UNDO,%s,%u,%u,%zu,%u,%llu,%u,%u,%llu,%u,%u,%u,%u,%u,%u,%s\n",emmc?"eMMC":"NAND",pages,count,
        images[0].length,save_reads,(unsigned long long)save_bytes,save_seeks,
        model.sd_reads,(unsigned long long)model.sd_read_bytes,seeks,console,model.reads-console,
        model.writes-writes,model.sd_writes,model.sd_syncs,leaf);
}
static void faults(void) {
    char path[64];uint8_t data[528];payload(data,0);
    setup(true);reset_io();trace_reads=true;
    ZfHost* h=start(true);assert(!zf_host_command(h,0x57,0,data));
    unsigned saving=model.sd_reads;assert(saving<=COUNT_OF(read_sizes));zf_host_free(h);
    for(unsigned call=0;call<saving;++call)for(unsigned kind=0;kind<3;++kind) {
        setup(true);reset_io();h=start(true);
        if(!kind)model.read_fail=(int)call;
        else {short_at=(int)call;short_bytes=kind==1?0:read_sizes[call]-1;}
        assert(zf_host_command(h,0x57,0,data) && !model.writes && !model.erases);
        zf_host_free(h);
    }
    prepare(3,path,NULL);reset_io();assert(recover(path));unsigned reads=model.sd_reads,positions=seeks;
    for(unsigned kind=0;kind<2;++kind)for(unsigned call=0;call<(kind?positions:reads);++call) {
        prepare(3,path,NULL);unsigned before=model.writes;reset_io();
        if(kind)seek_fail=(int)call;else model.read_fail=(int)call;
        bool ok=recover(path);
        /* Reading the absent second slot on a one-slot log may fail safely,
         * but all slots exist for this three-record case. */
        assert(model.writes-before<=3 && !model.erases);
        if(ok)assert(model.writes-before==3); /* The redundant older slot may be unreadable. */
    }
    prepare(2,path,NULL);unsigned length=images[0].length;
    for(unsigned byte=0;byte<length;++byte) {
        reset_io();images[0].bytes[byte]^=1;unsigned before=model.writes;
        assert(!recover(path) && model.writes==before && !model.erases);
        images[0].bytes[byte]^=1;
    }
    recovery_integrity_tests();
    printf("Undo faults: save=%u recovery_read=%u recovery_seek=%u corrupt=%u\n",saving*3,reads,positions,length);
}
static void nand_replay_faults(void) {
    const uint32_t configs[]={0x1198010,0x8a3020,0x8a3030};
    const unsigned page_counts[]={32,256,512};
    unsigned read_cases=0,seek_cases=0,corrupt_cases=0;
    for(unsigned geometry=0;geometry<3;++geometry) {
        unsigned pages=page_counts[geometry],reads=0,positions=0;
        for(unsigned kind=0;kind<3;++kind) {
            unsigned count=kind==0?1:kind==1?reads:positions;
            for(unsigned call=0;call<count;++call) {
                setup(false);reset_io();model.config=configs[geometry];model.erase_pages=pages;model.capacity=pages==32?32768:524288;
                uint8_t original[256][528],higher[258][528],data[528];
                memcpy(original,model.flash,sizeof original);memcpy(higher,model.higher,sizeof higher);
                memset(data,0x5a,sizeof data);ZfHost* h=start(true);
                assert(!zf_host_command(h,3,0,data));char path[64];snprintf(path,sizeof path,"%s",zf_host_journal(h));zf_host_free(h);
                unsigned writes=model.writes,erases=model.erases;reset_io();
                if(kind==1) {model.read_fail=(int)call;++read_cases;}
                if(kind==2) {seek_fail=(int)call;++seek_cases;}
                bool ok=recover(path);
                assert(model.writes-writes<=pages && model.erases-erases<=1);
                if(ok)assert(!memcmp(original,model.flash,sizeof original) && !memcmp(higher,model.higher,sizeof higher));
                if(!kind) {assert(ok);reads=model.sd_reads;positions=seeks;}
            }
        }
        /* Corrupt each payload batch and every digest byte before replay. */
        for(unsigned i=0;i<pages/8+32;++i) {
            setup(false);reset_io();model.config=configs[geometry];model.erase_pages=pages;model.capacity=pages==32?32768:524288;
            uint8_t data[528];memset(data,0x5a,sizeof data);ZfHost* h=start(true);
            assert(!zf_host_command(h,3,0,data));char path[64];snprintf(path,sizeof path,"%s",zf_host_journal(h));zf_host_free(h);
            unsigned byte=i<pages/8?28+i*8*528:(unsigned)images[0].length-32+i-pages/8;
            images[0].bytes[byte]^=1;unsigned writes=model.writes,erases=model.erases;reset_io();
            assert(!recover(path) && model.writes==writes && model.erases==erases);++corrupt_cases;
        }
    }
    printf("NAND faults: recovery_read=%u recovery_seek=%u corrupt=%u\n",read_cases,seek_cases,corrupt_cases);
}
#ifndef ZF_UNDO_MAIN
#define ZF_UNDO_MAIN main
#endif
int ZF_UNDO_MAIN(int argc,char** argv) {
    assert(argc==2);
    puts("UNDO,media,block_pages,records,journal_bytes,save_reads,save_read_bytes,save_seeks,recover_reads,recover_read_bytes,recover_seeks,save_console,recover_console,recover_writes,sd_writes,syncs,journal_file");
    const unsigned counts[]={1,2,8,32,65,129};
    for(unsigned i=0;i<COUNT_OF(counts);++i)undo_healthy(argv[1],true,1,counts[i],0);
    undo_healthy(argv[1],false,32,1,0x1198010);undo_healthy(argv[1],false,256,1,0x8a3020);undo_healthy(argv[1],false,512,1,0x8a3030);
    /* Exercise trace and cancellation adapters independently of the counters. */
    begin_trace(argv[1],"adapter.trace");end_trace();
    poll_calls=poll_target=0;assert(cancel_on_poll(NULL));
    faults();nand_replay_faults();return 0;
}
