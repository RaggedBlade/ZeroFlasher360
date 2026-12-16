/* SPDX-License-Identifier: GPL-2.0-only */
#ifdef malloc
#undef malloc
#endif
#ifdef free
#undef free
#endif
#include "../zf_compare.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../tests/optional_alloc_mock.c"

static uint8_t flash[65][528], image[65*528];
static File file;
static NandBus bus;
static unsigned pages, sector, reads, console_reads, polls, size_calls, allocations, peak;
static unsigned short_at, status_at, console_fail_at, cancel_page;
static int initial_delta, final_delta;
static bool oom, initial_status, final_status, limit_to_eight;
#ifdef TEST_BASELINE_EIGHT
static const bool baseline_eight=true;
#else
static const bool baseline_eight=false;
#endif
static FS_Error error;
static void* pool;

void* zf_compare_test_malloc(size_t size) {
    assert(!pool && (size==4224 || (size>=2u*sector && size<=32u*sector+528u-sector && !((size-528u+sector)%sector))));++allocations;
    if(oom)return NULL;
    pool=malloc(size);assert(pool);peak=(unsigned)size;return pool;
}
void zf_compare_test_free(void* buffer) {assert(buffer==pool);free(buffer);pool=NULL;}
bool storage_file_is_open(File* f) {assert(f==&file);return f->open;}
uint64_t storage_file_size(File* f) {
    assert(f==&file && f->open);++size_calls;
    error=(size_calls==1?initial_status:final_status)?FSE_ERROR:FSE_OK;
    return (uint64_t)((int64_t)pages*sector+(size_calls==1?initial_delta:final_delta));
}
FS_Error storage_file_get_error(File* f) {assert(f==&file);return error;}
size_t storage_file_read(File* f,void* data,size_t size) {
    assert(f==&file && f->open && f->source && f->position+size<=pages*sector);
    ++reads;error=reads==status_at?FSE_ERROR:FSE_OK;
    if(reads==short_at)--size;
    memcpy(data,image+f->position,size);f->position+=(uint32_t)size;return size;
}
bool nand_bus_read_page(NandBus* b,uint32_t page,uint8_t data[528]) {
    assert(b==&bus && b->active && page==console_reads && page<pages);++console_reads;
    if(console_reads==console_fail_at)return false;
    memcpy(data,flash[page],528);return true;
}
bool storage_file_close(File* f) {(void)f;abort();}
size_t storage_file_write(File* f,const void* data,size_t n) {(void)f;(void)data;(void)n;abort();}
bool nand_bus_write_page(NandBus* b,uint32_t p,const uint8_t data[528]) {(void)b;(void)p;(void)data;abort();}
bool nand_bus_erase_block(NandBus* b,uint32_t p) {(void)b;(void)p;abort();}
void nand_bus_close(NandBus* b) {(void)b;abort();}
static bool progress(void* context,const char* stage,uint32_t done,uint32_t total) {
    assert(context==&file && !strcmp(stage,"Compare flash bytes") && total==pages);
    assert(done==polls*32 && done<total);++polls;return done!=cancel_page;
}
static void setup(unsigned bytes,unsigned count,bool low_memory) {
    assert(!pool);sector=bytes;pages=count;oom=low_memory;
    nand_optional_mock_reset();
    if(limit_to_eight)nand_optional_mock.max_block=4224u+8192u+32u;
    file=(File){.open=true,.source=true};bus=(NandBus){.active=true,.emmc=bytes==512};
    reads=console_reads=polls=size_calls=allocations=peak=0;
    short_at=status_at=console_fail_at=0;cancel_page=UINT32_MAX;
    initial_delta=final_delta=0;initial_status=final_status=false;error=FSE_OK;
    for(unsigned p=0;p<pages;++p)memcpy(image+p*sector,flash[p],sector);
}
static bool run(void) {
    bool result=zf_compare_pages(&file,&bus,pages,progress,&file);
    assert(!pool && file.open && bus.active);return result;
}
int main(void) {
    for(unsigned p=0;p<65;++p)for(unsigned i=0;i<528;++i)flash[p][i]=(uint8_t)(p*17+i*3);
    const unsigned counts[]={1,7,8,9,31,32,33,63,64,65};
    for(unsigned bytes=512;bytes<=528;bytes+=16)for(unsigned low=0;low<3;++low)
        for(size_t j=0;j<sizeof counts/sizeof *counts;++j) {
            limit_to_eight=low==2;setup(bytes,counts[j],low==1);assert(run());
            unsigned capacity=low==1?1u:(baseline_eight || low==2?8u:32u);
            unsigned attempts=baseline_eight?1u:(pages==1?0u:(low==1 && pages>8?2u:1u));
            unsigned expected_peak=low==1?0u:(baseline_eight?4224u:(pages==1?0u:(pages<capacity?pages:capacity)*bytes+528u-bytes));
            assert(reads==(pages+capacity-1)/capacity && console_reads==pages && polls==(pages+31)/32);
            assert(size_calls==2 && allocations==attempts && peak==expected_peak);
            printf("Local compare sector=%u pages=%u oom=%u reads=%u console=%u peak=%u\n",
                   sector,pages,low,reads,console_reads,peak);
        }
    unsigned faults=0;
    for(unsigned bytes=512;bytes<=528;bytes+=16)for(unsigned low=0;low<3;++low) {
        limit_to_eight=low==2;
        unsigned requests=low==1?65u:(baseline_eight || low==2?9u:3u);
        for(unsigned kind=0;kind<2;++kind)for(unsigned at=1;at<=requests;++at) {
            setup(bytes,65,low==1);if(kind)status_at=at;else short_at=at;
            assert(!run() && reads==at);++faults;
        }
        for(unsigned at=1;at<=65;++at) {
            setup(bytes,65,low==1);console_fail_at=at;assert(!run() && console_reads==at);++faults;
        }
        for(unsigned at=0;at<=64;at+=32) {
            setup(bytes,65,low==1);cancel_page=at;assert(!run() && console_reads==at);++faults;
        }
        for(unsigned kind=0;kind<6;++kind) {
            setup(bytes,65,low==1);
            if(kind<2)initial_delta=kind?-1:1;
            if(kind==2)initial_status=true;
            if(kind==3)final_delta=1;
            if(kind==4)final_delta=-1;
            if(kind==5)final_status=true;
            assert(!run());if(kind<3)assert(!reads && !console_reads && !allocations);++faults;
        }
        for(unsigned direction=0;direction<2;++direction)for(unsigned byte=0;byte<bytes;++byte) {
            setup(bytes,1,low==1);
            if(direction)flash[0][byte]^=1;else image[byte]^=1;
            assert(!run());if(direction)flash[0][byte]^=1;++faults;
        }
        for(unsigned p=0;p<65;++p)for(unsigned end=0;end<2;++end) {
            setup(bytes,65,low==1);image[p*bytes+(end?bytes-1:0)]^=1;
            assert(!run() && console_reads==p+1);++faults;
        }
    }
    limit_to_eight=false;
    setup(512,1,false);assert(!zf_compare_pages(NULL,&bus,1,progress,&file));
    assert(!zf_compare_pages(&file,NULL,1,progress,&file));
    bus.active=false;assert(!zf_compare_pages(&file,&bus,1,progress,&file));bus.active=true;
    file.open=false;assert(!zf_compare_pages(&file,&bus,1,progress,&file));file.open=true;
    assert(!zf_compare_pages(&file,&bus,0,progress,&file));assert(!reads && !console_reads && !allocations);
    for(unsigned bytes=512;bytes<=528;bytes+=16) {
        setup(bytes,8,false);assert(zf_compare_pages(&file,&bus,pages,NULL,NULL));
        assert(!pool && reads==1 && console_reads==8 && !polls);
    }
    for(unsigned bytes=512;bytes<=528;bytes+=16) {
        setup(bytes,8,false);nand_optional_mock.max_block=0;
        assert(run() && reads==8 && console_reads==8 && !allocations);
        nand_optional_mock_reset();
    }
    puts("Local compare guarded-memory fallback: 2 cases passed");
    assert(faults==(baseline_eight?7796u:7772u));
    printf("Local compare faults: %u plus 5 invalid inputs and 2 optional-callback cases passed\n",faults);
    return 0;
}
