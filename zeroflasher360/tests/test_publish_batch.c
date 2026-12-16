/* SPDX-License-Identifier: GPL-2.0-only */
#define CAP 65537
#define main publisher_fixture_main
#define storage_file_read fixture_read
#define storage_file_write fixture_write
#include "../../tests/test_publication.c"
#undef main
#undef storage_file_read
#undef storage_file_write

static unsigned reads[2],writes[2],attempts,allocation_policy,phases,peak;
#ifdef TEST_BASELINE_4K
static const bool baseline_4k=true;
#else
static const bool baseline_4k=false;
#endif
static size_t read_bytes[2],write_bytes[2];
static uint8_t* allocated_buffer;
static size_t allocated_capacity;
void* nand_pub_test_alloc(size_t size) {
    assert(size>512 && size<=16384 && !allocated_buffer && attempts<6 && phases<3);++attempts;
    unsigned tier=(allocation_policy>>(2u*phases))&3u;assert(tier<3);
    if(tier==2 || (tier==1 && size>4096))return NULL;
    allocated_buffer=malloc(size);assert(allocated_buffer);memset(allocated_buffer,0xa5,size);
    allocated_capacity=size;if(size>peak)peak=(unsigned)size;return allocated_buffer;
}
void nand_pub_test_free(void* buffer) {
    assert(buffer==allocated_buffer);
    if(buffer)for(size_t i=0;i<allocated_capacity;++i)assert(!allocated_buffer[i]);
    free(buffer);allocated_buffer=NULL;allocated_capacity=0;++phases;
}
size_t storage_file_read(File* file,void* data,size_t size) {
    unsigned i=which(file);++reads[i];size_t n=fixture_read(file,data,size);read_bytes[i]+=n;return n;
}
size_t storage_file_write(File* file,const void* data,size_t size) {
    unsigned i=which(file);++writes[i];size_t n=fixture_write(file,data,size);write_bytes[i]+=n;return n;
}
static void start_case(size_t size,unsigned mask) {
    assert(!allocated_buffer && !live);reset(size);
    memset(reads,0,sizeof reads);memset(writes,0,sizeof writes);
    memset(read_bytes,0,sizeof read_bytes);memset(write_bytes,0,sizeof write_bytes);
    attempts=phases=peak=0;allocation_policy=mask;nand_optional_mock_reset();
}
static bool execute(Storage* storage,bool file,size_t size) {
    bool ok=run(storage,file,size);assert(!allocated_buffer && !live);return ok;
}
static unsigned expected_requests(size_t size,unsigned policy,unsigned phase) {
    unsigned tier=(policy>>(2u*phase))&3u;
    size_t chunk=size<=512 || tier==2?512u:(baseline_4k || tier==1?4096u:16384u);
    return (unsigned)((size+chunk-1u)/chunk);
}
static void healthy(bool baseline) {
    const size_t sizes[]={0,1,511,512,513,2048,4095,4096,4097,8191,8192,8193,16383,16384,16385,32767,32768,32769,65535,65536,65537};
    Storage storage={0};
    for(unsigned mode=0;mode<2;++mode)for(unsigned oom=0;oom<3;++oom)
        for(size_t j=0;j<sizeof sizes/sizeof *sizes;++j) {
            size_t size=sizes[j];start_case(size,oom==1?42u:oom==2?21u:0u);assert(execute(&storage,mode,size));
            size_t chunk=baseline || oom==1 || size<=512?512u:(baseline_4k || oom==2?4096u:16384u);
            unsigned count=(unsigned)((size+chunk-1)/chunk);
            assert(writes[0]==0 && writes[1]==count && reads[0]==(mode?2*count:0) && reads[1]==count);
            assert(write_bytes[1]==size && read_bytes[0]==(mode?2*size:0) && read_bytes[1]==size);
            assert(blobs[1].size==size && !memcmp(blobs[1].data,input,size) && removes==mode);
            unsigned passes=mode?3u:2u;
            unsigned tries=baseline || size<=512?0u:passes*(!baseline_4k && size>4096 && oom!=0?2u:1u);
            assert(attempts==tries && phases==(baseline?0u:passes));
            assert(peak==(baseline || oom==1 || size<=512?0u:size<chunk?(unsigned)size:(unsigned)chunk));
            printf("Publish batch file=%u bytes=%zu oom=%u reads=%u writes=%u read_bytes=%zu peak=%u sha=",
                   mode,size,oom,reads[0]+reads[1],writes[1],read_bytes[0]+read_bytes[1],peak);
            for(unsigned i=0;i<32;++i)printf("%02x",expected[i]);putchar('\n');
        }
}
static void matrix(void) {
    Storage storage={0};unsigned operations=0,cancellations=0,positives=0;
    const size_t sizes[]={0,513,4097,16385,32769};
    for(unsigned mode=0;mode<2;++mode)for(unsigned schedule=0;schedule<(mode?27u:9u);++schedule) {
        unsigned mask=0,value=schedule;
        for(unsigned phase=0;phase<(mode?3u:2u);++phase) {
            mask|=(value%3u)<<(2u*phase);value/=3u;
        }
        for(size_t j=0;j<sizeof sizes/sizeof *sizes;++j) {
            size_t size=sizes[j];start_case(size,mask);assert(execute(&storage,mode,size));++positives;
            unsigned count=calls,checkpoints=polls;
            unsigned a=expected_requests(size,mask,0),b=expected_requests(size,mask,1),c=expected_requests(size,mask,2);
            assert(count==(mode?40u+4u*a+2u*b+2u*c:19u+2u*a+2u*b));
            assert(checkpoints==(mode?3u+a+b+c:2u+a+b));
            for(unsigned point=1;point<=count;++point) {
                start_case(size,mask);fail_at=point;assert(!execute(&storage,mode,size));++operations;
                assert(!memcmp(blobs[0].data,input,size));
                if(!blobs[0].exists)assert(blobs[1].size==size && !memcmp(blobs[1].data,input,size));
            }
            for(unsigned point=1;point<=checkpoints;++point) {
                start_case(size,mask);cancel_at=point;
                assert(!execute(&storage,mode,size) && !removes && blobs[0].exists);++cancellations;
            }
            start_case(size,mask);race=true;assert(!execute(&storage,mode,size));
            assert(!memcmp(blobs[1].data,"KEEP",4));
            if(size) {
                start_case(size,mask);corrupt=true;assert(!execute(&storage,mode,size) && !removes);
                if(mode) {start_case(size,mask);change_stage=true;assert(!execute(&storage,true,size) && !removes);}
            }
        }
    }
    for(unsigned mode=0;mode<2;++mode)for(unsigned middle=0;middle<2;++middle) {
        start_case(CAP,0);nand_optional_mock.max_block=middle?4096u+8192u+32u:0u;
        assert(execute(&storage,mode,CAP));
        unsigned count=(CAP+(middle?4096u:512u)-1u)/(middle?4096u:512u);
        assert(attempts==(middle?(mode?3u:2u):0u) && peak==(middle?4096u:0u));
        assert(writes[1]==count && reads[1]==count && reads[0]==(mode?2u*count:0u));
        nand_optional_mock_reset();
    }
    puts("Publication guarded-memory fallback: 4 cases passed");
    for(unsigned mask=0;mask<3;++mask) {
        start_case(CAP,mask);uint8_t digest[32];uint32_t bytes;
        assert(nand_publish_hash(&storage,"stage.part",digest,&bytes,NULL,NULL));
        assert(bytes==CAP && !memcmp(digest,expected,32) && !allocated_buffer && !live);
        assert(reads[0]==expected_requests(CAP,mask,0) && !reads[1] && !writes[1] && phases==1);
    }
#if SIZE_MAX > UINT32_MAX
    start_case(0,0);blobs[0].size=(size_t)UINT32_MAX+1u;
    uint8_t digest[32];uint32_t bytes=99;
    assert(!nand_publish_hash(&storage,"stage.part",digest,&bytes,NULL,NULL));
    assert(!attempts && !reads[0] && !reads[1] && !allocated_buffer && !live && !bytes);
    for(unsigned i=0;i<32;++i)assert(!digest[i]);
    start_case(0,0);assert(!nand_publish_bytes(&storage,"final",input,(size_t)UINT32_MAX+1u,NULL,NULL));
    assert(!attempts && !calls && !blobs[1].exists && !live);
    puts("Publication oversize guard: 2 cases passed");
#endif
    assert(positives==180 && operations==(baseline_4k?18267u:17427u) && cancellations==(baseline_4k?5214u:4884u));
    printf("Publish batch faults: positive=%u operations=%u cancellations=%u\n",positives,operations,cancellations);
}
int main(int argc,char** argv) {
    bool baseline=argc==2 && !strcmp(argv[1],"--baseline");assert(argc==1 || baseline);
    for(unsigned i=0;i<CAP;++i)input[i]=(uint8_t)(i*29+i/7);
    healthy(baseline);if(!baseline)matrix();return 0;
}
