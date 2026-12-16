/* SPDX-License-Identifier: GPL-2.0-only */
#include "optional_alloc_mock.c"
#include "../app/nand_optional_alloc.h"
#include <stdio.h>
#include <string.h>

static uint8_t memory[32768];
static unsigned allocation_calls;
static bool return_null;
static void* allocate(size_t size) {
    ++allocation_calls;assert(nand_optional_mock.state==1 && size<=sizeof memory);
    /* WB55 heap header is8 bytes, with8-byte alignment. A failed SDK call
     * would panic instead of returning NULL: forbid entering that case. */
    size_t required=(size+8u+7u)&~(size_t)7u;
    assert(nand_optional_mock.max_block>=required);
    if(return_null)return NULL;
    memset(memory,0,size);return memory;
}
static void reset(void) {
    nand_optional_mock_reset();allocation_calls=0;return_null=false;
}
int main(void) {
    unsigned cases=0;
    const size_t sizes[]={1,513,1130,4096,4224},reserves[]={0,8192,16384};
    for(size_t r=0;r<3;++r)for(int32_t previous=0;previous<=1;++previous)
        for(size_t s=0;s<5;++s)for(int delta=-1;delta<=1;++delta) {
            reset();nand_optional_mock.state=previous;nand_optional_mock.competing=true;
            nand_optional_mock.max_block=(size_t)((int64_t)(sizes[s]+reserves[r]+32u)+delta);
            void* result=nand_optional_alloc_reserved(sizes[s],allocate,reserves[r]);
            assert((result!=NULL)==(delta>=0) && allocation_calls==(unsigned)(delta>=0));
            assert(nand_optional_mock.state==previous && nand_optional_mock.locks==1);
            assert(nand_optional_mock.queries==1 && nand_optional_mock.blocked==1);
            assert(nand_optional_mock.unlocks==(unsigned)(previous==0));++cases;
        }
    for(unsigned kind=0;kind<5;++kind) {
        reset();size_t size=1,reserve=8192;NandOptionalAllocate callback=allocate;
        if(kind==0)size=0;
        if(kind==1)callback=NULL;
        if(kind==2){size=SIZE_MAX;reserve=0;}
        if(kind==3)reserve=SIZE_MAX;
        if(kind==4){size=SIZE_MAX-16;reserve=32;}
        assert(!nand_optional_alloc_reserved(size,callback,reserve));
        assert(!allocation_calls && !nand_optional_mock.locks && !nand_optional_mock.queries);++cases;
    }
    reset();nand_optional_mock.irq=true;
    assert(!nand_optional_alloc(4224,allocate) && !nand_optional_mock.locks && !allocation_calls);++cases;
    reset();nand_optional_mock.state=-1;
    assert(!nand_optional_alloc(4224,allocate) && nand_optional_mock.locks==1);
    assert(!nand_optional_mock.queries && !nand_optional_mock.unlocks && !allocation_calls);++cases;
    reset();return_null=true;
    assert(!nand_optional_alloc(4224,allocate) && allocation_calls==1);
    assert(!nand_optional_mock.state && nand_optional_mock.unlocks==1);++cases;
    for(unsigned enough=0;enough<2;++enough) {
        reset();nand_optional_mock.max_block=4224u+8192u+32u-(enough?0u:1u);
        assert((nand_optional_alloc(4224,allocate)!=NULL)==(bool)enough);
        assert(allocation_calls==enough && !nand_optional_mock.state && nand_optional_mock.unlocks==1);++cases;
    }
    assert(cases==100);
    printf("Optional allocation guard: %u threshold/fragmentation/lock/context cases passed\n",cases);
    return 0;
}
