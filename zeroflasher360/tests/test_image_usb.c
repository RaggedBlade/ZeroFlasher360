/* SPDX-License-Identifier: GPL-2.0-only */
/* Exercise complete SD reads via the PicoFlasher protocol. Generate the
 * contents of a sparse image so the test needs neither dumps nor GPIO. */
#define main imported_host_fixture
#define storage_file_read mock_read
#include "test_host.c"
#undef storage_file_read
#undef main

static uint32_t sector, pages;
static unsigned full_stream_count, command_rejections;

static void put32(uint8_t* p, uint32_t v) {
    for(unsigned j=0; j<4; j++) p[j]=(uint8_t)(v>>(j*8));
}
static void expected_page(uint8_t* out, uint32_t page) {
    uint32_t x = (page + 1) * 0x9e3779b9u + sector;
    for(unsigned i=0; i<sector; i++) {
        x = x*1664525u + 1013904223u;
        out[i] = x >> 24;
    }
    put32(out,page);
    put32(out+sector-4,~page);
}
uint16_t storage_file_read(File* f, void* out, uint16_t n) {
    assert(n && n % sector == 0 && n <= sector * ZfImageBatchMax);
    assert(f->offset % sector == 0 && f->offset+n <= f->image->length);
    for(unsigned i=0; i<n; i+=sector)
        expected_page((uint8_t*)out+i, (f->offset+i)/sector);
    f->offset += n;
    ++model.sd_reads;
    return n;
}
enum Response { Silent, Word, Detect, Zeros, Pages };
typedef struct {
    ZfHost* host;
    uint8_t request[533];
    size_t length, consumed;
    enum Response response;
    uint32_t want, replies;
    bool checked_status;
} Wire;
static bool receive(void* ctx, void* out, size_t n) {
    Wire* w=ctx;
    assert(w->consumed+n<=w->length);
    memcpy(out,w->request+w->consumed,n);
    w->consumed+=n;
    return true;
}
static bool transmit(void* ctx, const void* buffer, size_t n) {
    Wire* w=ctx;
    const uint8_t* data=buffer;
    uint8_t expected[532]={0};
    switch(w->response) {
    case Word: assert(n==4); put32(expected,w->want); break;
    case Detect: assert(n==1); expected[0]=w->want; break;
    case Zeros: assert(n==w->want); break;
    case Pages:
        assert(n==sector+4 && w->want+w->replies<pages);
        expected_page(expected+4,w->want+w->replies);
        break;
    default: assert(0);
    }
    assert(!memcmp(data,expected,n)); /* includes the 4-byte zero status on every page */
    w->replies++;
    return true;
}
static uint32_t command(void* ctx,unsigned op,uint32_t arg,uint8_t* data) {
    Wire* w=ctx;
    uint32_t rc=zf_host_command(w->host,op,arg,data);
    if(op==3 || op==5 || op==0x57 || (op>=0x24 && op<=0x26) || (op>=0x51 && op<=0x54)) {
        assert(rc==ZfProtocolError);
        command_rejections++;
        w->checked_status=true;
    }
    return rc;
}
/* Simulate the USB worker's host API only. The wire protocol and host API
 * implementations are the unmodified dev sources. No actual USB transport. */
static bool stream(void* ctx,unsigned op,uint32_t n) {
    Wire* w=ctx;
    assert(!command(w,op==0x56 ? ZfReadEmmcBegin : ZfReadNandBegin,n,NULL));
    uint8_t frames[ZfImageBatchMax*ZfImageFrameMax];
    for(uint32_t i=0;i<n;i+=ZfImageBatchMax) {
        unsigned count=n-i<ZfImageBatchMax?n-i:ZfImageBatchMax;
        memset(frames,0xa5,sizeof frames);
        assert(!zf_host_image_frames(w->host,frames,sizeof frames,count));
        for(unsigned j=0;j<count;++j)
            assert(transmit(w,frames+j*(sector+4),sector+4));
    }
    assert(!command(w,ZfReadEnd,0,NULL));
    return true;
}
static void step(ZfHost* host, unsigned op,uint32_t arg,size_t extra,enum Response response,
                 uint32_t want,unsigned count,bool use_stream,bool ok) {
    Wire w={.host=host,.length=5+extra,.response=response,.want=want};
    w.request[0]=op; put32(w.request+1,arg);
    assert(w.length<=sizeof(w.request));
    memset(w.request+5,0x55,extra);
    ZfProtocolIo io={.context=&w,.read=receive,.write=transmit,.command=command,
                     .read_stream=use_stream?stream:NULL};
    assert(zf_protocol_step(&io)==ok);
    assert(w.consumed==w.length && w.replies==count);
    if(op==3 || op==5 || op==6 || op==0x57 || op==0x58 ||
       (op>=0x24 && op<=0x26) || (op>=0x51 && op<=0x54)) assert(w.checked_status);
}
static void exercise(bool emmc) {
    setup(emmc);
    model.offline=true;
    model.config=emmc ? 0xc0462002 : 0x00023010;
    pages=emmc ? 98304 : 32768;
    sector=emmc ? 512 : 528;
    unsigned one=emmc?0x55:2, bulk=emmc?0x56:4;
    images[0].length=pages*sector;
    strcpy(images[0].name,"synthetic");
    File file={0};
    assert(storage_file_open(&file,"synthetic",FSAM_READ,FSOM_OPEN_EXISTING));
    ZfHost* h=zf_host_alloc(&storage,&keys,false);
    assert(zf_host_bind_image(h,&file,model.config,pages,sector));
    step(h,0,0,0,Word,5,1,false,true);
    step(h,0x20,0,0,Silent,0,0,false,true);
    step(h,0x21,0,0,Silent,0,0,false,true);
    step(h,1,0,0,Word,model.config,1,false,true);
    step(h,0x50,0,0,Detect,emmc,1,false,true);
    if(emmc) step(h,0x51,0,0,Word,ZfProtocolError,1,false,true);
    step(h,0x22,0,0,Silent,0,0,false,true);
    assert(!zf_host_command(h,0x102,0,NULL));
    step(h,one,pages-1,0,Pages,pages-1,1,false,true);
    step(h,one,pages,0,Word,ZfProtocolError,1,false,true);
    step(h,one,UINT32_MAX,0,Word,ZfProtocolError,1,false,true);
    step(h,bulk,pages+1,0,Word,ZfProtocolError,1,true,true);
    step(h,emmc?4:0x56,1,0,Word,ZfProtocolError,1,true,true);
    step(h,0x23,1,0,Silent,0,0,false,true);
    step(h,0x24,1,0,Word,0,1,false,true);
    step(h,0x25,1,4,Silent,0,0,false,true);
    step(h,0x26,0x10110,1,Word,ZfProtocolError,1,false,true);
    step(h,0x27,8000,0,Word,0,1,false,true);
    for(unsigned k=0x52;k<=0x54;k++)
        step(h,k,0,0,Zeros,k==0x54?512:16,1,false,true);
    step(h,3,0,528,Word,ZfProtocolError,1,false,true);
    step(h,0x57,0,512,Word,ZfProtocolError,1,false,true);
    step(h,5,0,0,Word,ZfProtocolError,1,false,true);
    step(h,emmc?0x58:6,1,sector,Word,ZfProtocolError,1,false,false);
    assert(model.sd_reads==1 && model.sd_seeks==1);
    /* J-Runner closes and reopens the port between detection and reads. */
    step(h,0,0,0,Word,5,1,false,true);
    step(h,0x20,0,0,Silent,0,0,false,true);
    step(h,0x21,0,0,Silent,0,0,false,true);
    step(h,1,0,0,Word,model.config,1,false,true);
    for(unsigned pass=0;pass<2;pass++) {
        unsigned seeks=model.sd_seeks, reads=model.sd_reads;
        /* Pass 1 tests protocol fallback, pass 2 the worker-style API. */
        step(h,bulk,pages,0,Pages,0,pages,pass!=0,true);
        unsigned calls=pass?pages/ZfImageBatchMax:pages;
        assert(model.sd_seeks==seeks+1 && model.sd_reads==reads+calls);
        printf("SD calls %u, ",calls);
        printf("PASS %s %s %u pages, %u data + %u status bytes, 1 seek\n",
               emmc?"eMMC":"NAND",pass?"stream callback":"protocol loop",pages,pages*sector,pages*4);
        full_stream_count++;
    }
    step(h,bulk,19,0,Pages,0,19,true,true);
    step(h,one,0,0,Pages,0,1,false,true);
    step(h,0x22,0,0,Silent,0,0,false,true);
    step(h,0xfe,0,0,Silent,0,0,false,false);
    assert(zf_host_cancelled(h) && !zf_host_error(h));
    zf_host_free(h);
    assert(!model.sd_writes && !model.sd_syncs && !model.create_attempts);
    assert(!model.reads && !model.writes && !model.erases && !model.stops && !model.init_calls);
    assert(storage_file_close(&file) && !live_file_handles);
}
int main(void) {
    exercise(false);
    exercise(true);
    assert(full_stream_count==4);
    printf("PASS %u rejected mutating, register, INIT and SMBus commands. Hardware mocks guarded through free.\n",command_rejections);
    return 0;
}
