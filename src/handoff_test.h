// Included by the ABI host. Run with the 003 fixture from update_test.py.
// Compare the staged getter's real writes against uninterrupted playback.
static _Alignas(8) uint8_t players[4][sizeof wp];
static FILE *reference;
static void step(unsigned who,unsigned len,unsigned total,unsigned next,
                 unsigned end,unsigned tick,bool expect) {
    setup(1,len);
    put(wp+0xdc,total,4);put(source+0x54,next,4);
    put(wp+0xac,end,4);put(wp+0xaa,0xabcd,2);put(ag+0x1548,tick,4);
    memcpy(players[who],wp,sizeof wp);
    for(int j=0;j<256;j++) slots[1][j]=.125f;
    unsigned before=writes;
    Getter method=(Getter)pending;
    assert(method((uintptr_t)players[who])==0xabcd);
    if(writes!=before+expect)
        fprintf(stderr,"handoff: player=%u len=%u total=%u origin=%u end=%u tick=%u expected write=%d got=%u\n",
                who,len,total,next,end,tick,expect,writes-before);
    assert(writes==before+expect);
    if(expect) {
        int16_t pcm[256];
        assert(!fseek(reference,2L*(end-256),SEEK_SET));
        assert(fread(pcm,2,256,reference)==256);
        for(int j=0;j<256;j++) assert(lrintf(slots[1][j]*32767)==pcm[j]);
    } else for(int j=0;j<256;j++) assert(slots[1][j]==.125f);
    assert(method((uintptr_t)players[who])==0xabcd && writes==before+expect);
}
static void handoff_test(void) {
    reference=fopen("mixed1.s16","rb");assert(reference);
    setting(1,2,1.5);
    // The following game block is queued before the previous audio has ended.
    for(unsigned i=1;i<=128;i++) step(0,3077,900001,0,i*256,i,true);
    step(1,1024,900001,40000,33024,129,true);
    step(0,3077,900001,0,32768,128,false); // duplicate on the previous player
    for(unsigned i=130;i<=192;i++) step(1,1024,900001,40000,i*256,i,true);
    // Another switch within one tick, including a change on the same player.
    step(2,1040,900001,54000,49408,192,true);
    step(2,1048,900001,58000,49664,193,true);
    // No fresh source should inherit an arbitrary matching duration.
    step(0,1024,900002,56000,49920,194,false);
    step(0,1024,900001,0,49920,194,false);
    step(0,1024,900001,49000,49920,194,false);
    step(0,1024,900001,58000,49920,210,false); // 17 ticks old
    step(0,1024,900001,58000,44544,195,false); // too far backwards
    step(0,1024,900001,350000,300032,195,false); // too far forwards
    step(0,1024,900001,58000,49664,193,false); // same tick, no progress
    step(2,1048,900001,58000,50176,211,false); // stale inherited identity
    step(0,3077,900003,0,256,220,true);
    step(1,3077,900003,0,256,220,true);
    step(3,1024,900003,4096,512,221,false); // ambiguous
    step(0,3077,900004,0,256,230,true);
    step(3,16391,900004,4096,512,231,false); // known, wrong channel layout
    step(3,1024,900004,4096,512,246,true);  // inclusive tick window
    step(1,3077,0,0,256,250,true);
    step(2,1024,0,4096,512,251,false);
    // Sequential decode avoids depending on libopus convergence after a long seek.
    for(unsigned pos=256;pos<=771584;pos+=256)
        step(0,3077,900005,0,pos,260+pos/256,true);
    step(1,1024,900005,773000,771840,261+771584/256,false); // <2400 frames left
    // No donor. The third PREV link alone covers this block.
    step(1,1032,900006,4096,256,3400,true);
    step(1,1032,900006,4096,512,3401,true);
    // A donor can finish later in the same tick. The missed block stays
    // untouched even on a repeated getter; resume at the next block, not zero.
    step(3,1024,900008,4096,512,3510,false);
    step(0,3077,900008,0,256,3510,true);
    step(3,1024,900008,4096,512,3510,false);
    step(3,1024,900008,4096,768,3511,true);
    step(0,3077,900008,0,256,3511,false);
    step(3,1024,900008,4096,1024,3512,true);
    // Re-check all guards on retries, even after multiple missed blocks.
    step(3,1024,900009,4096,512,3520,false);
    step(3,1024,900009,4096,768,3521,false);
    step(0,3077,900009,0,256,3521,true);
    step(1,3077,900009,0,256,3521,true);
    step(3,1024,900009,4096,1024,3522,false); // ambiguous
    step(3,1024,900010,512,512,3530,false);
    step(0,3077,900010,0,256,3530,true);
    step(3,1024,900010,512,768,3531,false); // no longer reading ahead
    assert(!fclose(reference));
    puts("ABI handoff: PCM matches uninterrupted 003, late donor retry, PREV x3 and rejection checks passed");
}
