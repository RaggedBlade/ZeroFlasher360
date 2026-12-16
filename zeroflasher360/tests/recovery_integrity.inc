/* SPDX-License-Identifier: GPL-2.0-only */
static bool recovery_cancel_writes(void* context) {return model.writes>=*(unsigned*)context;}
static void recovery_integrity_tests(void) {
    for(unsigned fault=0; fault<7; ++fault) {
        setup(false);
        uint8_t original[64][528], data[528];
        memcpy(original,model.flash,sizeof original);
        memset(data,0x55,sizeof data);
        ZfHost* h=start(true);
        assert(!zf_host_command(h,3,0,data));
        assert(!zf_host_command(h,3,32,data));
        char path[64];snprintf(path,sizeof path,"%s",zf_host_journal(h));
        zf_host_free(h);
        assert(model.erases==2 && model.writes==2);
        if(fault==1)--images[0].length;
        if(fault==2)images[0].length-=4+32*528+32;
        if(fault==3)model.flip_replay=true;
        if(fault==4)model.other_console=true;
        if(fault==5)images[2].name[0]=0;
        if(fault==6) {
            images[2].bytes[127]^=1;
            images[2].bytes[255]^=1;
        }
        bool ok=recover(path);
        if(!fault)assert(ok && !memcmp(original,model.flash,sizeof original));
        else {
            assert(!ok);
            if(fault!=3)assert(model.erases==2 && model.writes==2);
            else assert(model.flipped && model.writes==2);
        }
    }
    /* A surviving slot must describe the latest accepted write. Losing the
     * other slot and a full record must never look like a shorter session. */
    for(unsigned slot=0;slot<2;++slot) {
        setup(true);
        uint8_t original[2][528],data[528];
        memcpy(original,model.flash,sizeof original);
        memset(data,0x55,sizeof data);
        ZfHost* h=start(true);
        assert(!zf_host_command(h,0x57,0,data) && !zf_host_command(h,0x57,1,data));
        char path[64];snprintf(path,sizeof path,"%s",zf_host_journal(h));
        zf_host_free(h);
        assert(images[2].length==256);
        images[2].bytes[slot*128+127]^=1;
        for(unsigned lost=1;lost<=548;++lost) {
            images[0].length-=lost;
            assert(!recover(path) && model.writes==2 && !model.erases);
            images[0].length+=lost;
        }
        assert(recover(path) && !memcmp(original,model.flash,sizeof original));
    }
    /* The second snapshot samples page zero. Revisiting that block must
     * refresh the sample without appending a second copy of the block. */
    for(unsigned fail=0;fail<2;++fail) {
        setup(false);
        uint8_t original[64][528],data[528];
        memcpy(original,model.flash,sizeof original);
        memset(data,0x55,sizeof data);
        ZfHost* h=start(true);
        assert(!zf_host_command(h,3,0,data) && !zf_host_command(h,3,32,data));
        size_t length=images[0].length;
        if(fail)model.write_fail=(int)model.sd_writes;
        memset(data,0x33,sizeof data);
        assert((zf_host_command(h,3,0,data)!=0)==(bool)fail);
        assert(images[0].length==length && model.erases==3-fail && model.writes==3-fail);
        char path[64];snprintf(path,sizeof path,"%s",zf_host_journal(h));
        zf_host_free(h);
        model.write_fail=-1;
        assert(recover(path) && !memcmp(original,model.flash,sizeof original));
    }
    /* Retry both the newest block and a partially restored oldest block. */
    for(unsigned pass=0;pass<2;++pass) {
        setup(false);uint8_t original[64][528],data[528];
        memcpy(original,model.flash,sizeof original);memset(data,0x55,sizeof data);
        ZfHost* h=start(true);assert(!zf_host_command(h,3,0,data) && !zf_host_command(h,3,32,data));
        char path[64];snprintf(path,sizeof path,"%s",zf_host_journal(h));zf_host_free(h);
        h=zf_host_alloc(&storage,&keys,true);unsigned stop=pass?35:3;
        zf_host_set_cancel_check(h,recovery_cancel_writes,&stop);
        assert(!zf_host_recover(h,path));zf_host_free(h);
        assert(recover(path) && !memcmp(original,model.flash,sizeof original));
    }
    /* Removing an older image cannot reuse its number or change replay order. */
    setup(true);uint8_t data[528];memset(data,0x55,sizeof data);
    ZfHost* h=start(true);assert(!zf_host_command(h,0x57,0,data));
    char first[64],second[64],third[64];snprintf(first,sizeof first,"%s",zf_host_journal(h));zf_host_free(h);
    h=start(true);memset(data,0xaa,512);assert(!zf_host_command(h,0x57,0,data));
    snprintf(second,sizeof second,"%s",zf_host_journal(h));zf_host_free(h);
    unsigned writes=model.writes;assert(!recover(first) && model.writes==writes);
    images[0].name[0]=0;
    h=start(true);assert(!zf_host_command(h,0x57,1,data));
    snprintf(third,sizeof third,"%s",zf_host_journal(h));zf_host_free(h);
    assert(strstr(third,"0003.undo"));writes=model.writes;
    char latest[64];model.offline=true;
    assert(zf_host_latest_undo(&storage,latest) && !strcmp(latest,third));
    model.offline=false;
    assert(!recover(second) && model.writes==writes);
    assert(recover(third) && recover(second));
    setup(true);h=start(true);assert(!zf_host_command(h,0x57,0,data));
    snprintf(first,sizeof first,"%s",zf_host_journal(h));zf_host_free(h);
    model.other_card=true;writes=model.writes;
    assert(!recover(first) && model.writes==writes); /* Same contents, different physical CID. */
    puts("Recovery rejects truncated records, changed replay bytes, different target evidence and missing/torn checkpoints");
}
