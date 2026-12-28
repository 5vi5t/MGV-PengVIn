// Exercise the real mixer with a prefilled decoder ring; no game data required.
#include "mgv.c"
#include <assert.h>

static float out[256];
static unsigned writes;
static bool read_slot(uintptr_t addr,uint8_t *dst,size_t n) {
    assert(addr==(uintptr_t)out && n==sizeof out);
    memcpy(dst,out,n);
    return true;
}
static bool write_slot(uintptr_t addr,const uint8_t *src,size_t n) {
    assert(addr>=(uintptr_t)out && addr+n<=(uintptr_t)(out+256));
    memcpy((void *)addr,src,n);
    writes++;
    return true;
}

// A linear ramp makes the interpolated source position directly observable.
static void check(unsigned hz,unsigned prev,unsigned cursor,unsigned tick,float frac,
                  double first,unsigned count,unsigned offset) {
    static Stream stream;
    static Track t={.stream=&stream};
    static const Entry e={.channels=1,.samples=4096};
    Identity id={.data=1,.channels=1};
    t.play=(Playback){.id=id,.cursor=prev,.tick=10,.entry=&e,.frac=frac};
    stream.entry=&e;
    stream.end=e.samples;
    for(unsigned i=0;i<e.samples;i++) stream.pcm[i]=i;
    for(unsigned j=0;j<256;j++) out[j]=-1;
    uintptr_t slots[2]={(uintptr_t)out,0};
    writes=0;
    mix(&t,id,cursor,tick,hz/48000.f,0,false,slots);
    assert(writes==1);
    for(unsigned j=0;j<256;j++) {
        double expected=j>=offset && j<offset+count ? first+(j-offset)*hz/48000. : -32768;
        double got=out[j]*32768.;
        if(fabs(got-expected)>.001 || !isfinite(got)) {
            fprintf(stderr,"%u Hz, cursor %u, slot %u: expected source %.4f, got %.4f\n",
                    hz,cursor,j,expected,got);
            abort();
        }
    }
    mix(&t,id,cursor,tick,hz/48000.f,0,false,slots);
    assert(writes==1);
}
static void check_direct(void) {
    static Stream s;
    static Entry e={.samples=20000,.skip=312};
    s.entry=&e;
    for(int i=0;i<4*RING;i++) s.pcm[i]=(int16_t)(i*12347);
    for(e.channels=1;e.channels<=2;e.channels++) {
        for(int k=0;k<=10;k++) {
            float en=k/10.f,ru=(10-k)*.3f;
            unsigned first=RING-e.skip-71;
            float got[256],ref[256];
            for(int j=0;j<256;j++) {
                got[j]=j%3?(j-123)/128.f:-0.f;
                float bg=e.channels==1?0:interp(&s,0,first+j,0);
                float v=interp(&s,e.channels-1,first+j,0);
                ref[j]=clip(got[j]*en+bg*(1-en)+v*ru);
            }
            direct(&s,got,first,256,en,ru);
            assert(!memcmp(got,ref,sizeof got));
        }
    }
    // Stereo 4-channel direct_stereo must match scalar interp bit-for-bit.
    e.channels=4;
    for(int k=0;k<=10;k++) {
        float en=k/10.f,ru=(10-k)*.3f;
        unsigned first=RING-e.skip-71;
        float got0[256],got1[256],ref0[256],ref1[256];
        for(int j=0;j<256;j++) {
            got0[j]=j%3?(j-123)/128.f:-0.f;
            got1[j]=j%5?(127-j)/128.f:-0.f;
            ref0[j]=clip(got0[j]*en+interp(&s,0,first+j,0)*(1-en)+interp(&s,2,first+j,0)*ru);
            ref1[j]=clip(got1[j]*en+interp(&s,1,first+j,0)*(1-en)+interp(&s,3,first+j,0)*ru);
        }
        direct_stereo(&s,got0,got1,first,256,en,ru);
        assert(!memcmp(got0,ref0,sizeof got0) && !memcmp(got1,ref1,sizeof got1));
    }
    // NaN in game audio must never leak through clip() or tv_clip().
    assert(clip(NAN)==0.f && tv_clip(NAN)==0);
    e.channels=1;
    float nanbuf[4]={NAN,-NAN,0.f,-0.f};
    direct(&s,nanbuf,0,4,0.f,0.f);
    for(int j=0;j<4;j++) assert(isfinite(nanbuf[j]));
}
// Fail the second channel after the first was written. Undo must restore
// the complete original first slot; never publish this block as rendered.
static float stereo[2][256];
static unsigned attempts;
static bool read_stereo(uintptr_t addr,uint8_t *dst,size_t n) {
    assert(n==sizeof stereo[0] && (addr==(uintptr_t)stereo[0] || addr==(uintptr_t)stereo[1]));
    memcpy(dst,(void*)addr,n);return true;
}
static bool fail_right(uintptr_t addr,const uint8_t *src,size_t n) {
    assert(n==sizeof stereo[0]);
    attempts++;
    if(attempts==2) {assert(addr==(uintptr_t)stereo[1]);return false;}
    assert(addr==(uintptr_t)stereo[0]);memcpy(stereo[0],src,n);return true;
}
static void rollback(void) {
    static Stream s;
    static const Entry e={.channels=4,.samples=1024};
    const pengvin_host_api_t api={.memory={.read=read_stereo,.write=fail_right}};
    host=&api;
    Identity id={.data=1,.channels=2};
    Track t={.stream=&s,.play={.id=id,.entry=&e,.cursor=256,.tick=1}};
    s.entry=&e;s.end=1024;
    for(int j=0;j<256;j++) {stereo[0][j]=.25f;stereo[1][j]=-.5f;}
    uintptr_t slots[2]={(uintptr_t)stereo[0],(uintptr_t)stereo[1]};
    mix(&t,id,512,2,1,0,false,slots);
    assert(attempts==3 && write_errors==1 && !t.play.rendered);
    for(int j=0;j<256;j++) assert(stereo[0][j]==.25f && stereo[1][j]==-.5f);
    host=NULL;
}
static void check_reused_and_tails(void) {
    // Continuous partial final blocks at 32/24/96 kHz must keep original rate,
    // never stretching a short tail across all 256 output slots.
    check(32000,1024,1024+60,11,0,1024,90,0);
    check(24000,1024,1024+50,11,0,1024,100,0);
    check(96000,1024,1024+200,11,0,1024,100,0);
}
static bool mem_read(uintptr_t addr,uint8_t *dst,size_t n) {
    memcpy(dst,(void *)addr,n);
    return true;
}
static bool mem_write(uintptr_t addr,const uint8_t *src,size_t n) {
    memcpy((void *)addr,src,n);
    writes++;
    return true;
}
static void check_reused_segments_and_joint(void) {
    const pengvin_host_api_t api={.memory={.read=mem_read,.write=mem_write}};
    host=&api;
    gain_en=0;gain_ru=1;

    char tmp[]="/tmp/mgv_radio_pack_XXXXXX";
    int fd=mkstemp(tmp);assert(fd>=0);unlink(tmp);
    static const uint8_t pkt1[]={3,0,0xf8,0xff,0xfe};
    static const uint8_t pkt2[]={3,0,0xfc,0xff,0xfe};
    static const uint8_t pkt4[]={7,0,0xfc,2,0xff,0xfe,0xfc,0xff,0xfe};
    uint64_t off1=0;
    for(int i=0;i<6;i++) assert(write(fd,pkt1,sizeof pkt1)==sizeof pkt1);
    uint64_t off2a=lseek(fd,0,SEEK_CUR);
    for(int i=0;i<6;i++) assert(write(fd,pkt2,sizeof pkt2)==sizeof pkt2);
    uint64_t off2b=lseek(fd,0,SEEK_CUR);
    for(int i=0;i<6;i++) assert(write(fd,pkt2,sizeof pkt2)==sizeof pkt2);
    uint64_t off2long=lseek(fd,0,SEEK_CUR);
    for(int i=0;i<20;i++) assert(write(fd,pkt2,sizeof pkt2)==sizeof pkt2);
    uint64_t off4a=lseek(fd,0,SEEK_CUR);
    for(int i=0;i<6;i++) assert(write(fd,pkt4,sizeof pkt4)==sizeof pkt4);
    uint64_t off4b=lseek(fd,0,SEEK_CUR);
    for(int i=0;i<6;i++) assert(write(fd,pkt4,sizeof pkt4)==sizeof pkt4);
    uint64_t fsz=(uint64_t)lseek(fd,0,SEEK_CUR);

    static uint8_t src_b[32],src_2a[32],src_2b[32],src_2long[32],src_4a[32],src_4prev[32],src_unv[32];
    for(int i=0;i<32;i++) {
        src_b[i]=(uint8_t)(i+11); src_2a[i]=(uint8_t)(i+22); src_2b[i]=(uint8_t)(i+33);
        src_2long[i]=(uint8_t)(i+88); src_4a[i]=(uint8_t)(i+44);
        src_4prev[i]=(uint8_t)(i+66); src_unv[i]=(uint8_t)(i+77);
    }
    uint64_t kb=finish_id(update_id(GOLD^32,src_b,32));
    uint64_t k2a=finish_id(update_id(GOLD^32,src_2a,32));
    uint64_t k2b=finish_id(k2a^NEXT_ID);
    uint64_t k2fut=finish_id(update_id(GOLD^32,src_2b,32));
    uint64_t k2long=finish_id(update_id(GOLD^32,src_2long,32));
    uint64_t k4a=finish_id(update_id(GOLD^32,src_4a,32));
    uint64_t k4b=finish_id(k4a^NEXT_ID);
    uint64_t k4p_src=finish_id(update_id(GOLD^32,src_4prev,32));
    uint64_t k4p_link=finish_id(k4p_src^PREV_ID);

    Entry rows[8]={
        {.key=kb,.offset=off1,.bytes=6*sizeof pkt1,.samples=4096,.rate_or_block=32000,.skip=312,.channels=1,.flags=0,.pack=0},
        {.key=k2a,.offset=off2a,.bytes=6*sizeof pkt2,.samples=2944,.rate_or_block=0,.skip=312,.channels=2,.flags=0x82,.pack=0},
        {.key=k2b,.offset=off2b,.bytes=6*sizeof pkt2,.samples=2880,.rate_or_block=2,.skip=312,.channels=2,.flags=0x82,.pack=0},
        {.key=k2fut,.offset=off2b,.bytes=6*sizeof pkt2,.samples=2880,.rate_or_block=3,.skip=312,.channels=2,.flags=0x82,.pack=0},
        {.key=k2long,.offset=off2long,.bytes=20*sizeof pkt2,.samples=18000,.rate_or_block=0,.skip=312,.channels=2,.flags=0x82,.pack=0},
        {.key=k4a,.offset=off4a,.bytes=6*sizeof pkt4,.samples=2944,.rate_or_block=0,.skip=312,.channels=4,.flags=0x86,.pack=0},
        {.key=k4b,.offset=off4b,.bytes=6*sizeof pkt4,.samples=2880,.rate_or_block=2,.skip=312,.channels=4,.flags=0x86,.pack=0},
        {.key=k4p_link,.offset=off4a,.bytes=6*sizeof pkt4,.samples=2944,.rate_or_block=0,.skip=312,.channels=4,.flags=0x86,.pack=0},
    };
    for(int i=0;i<8;i++) for(int j=i+1;j<8;j++) if(rows[i].key>rows[j].key) {
        Entry t=rows[i];rows[i]=rows[j];rows[j]=t;
    }
    memset(&lib,0,sizeof lib);
    for(int p=0;p<PACKS;p++) lib.packs[p].fd=-1;
    lib.rows=rows;lib.count=8;lib.packs[0].fd=fd;lib.packs[0].size=fsz;
    memset(tracks,0,sizeof tracks);memset(bucket,0,sizeof bucket);memset(donors,0,sizeof donors);
    oldest=newest=NULL;init_streams();
    for(int i=0;i<N;i++) append_idle(tracks+i);
    for(int i=0;i<8;i++) assert(allocate_stream(streams+i));

    // Test A: Reused WavePlayer switching immediately from clip A (cursor=100, tick=10)
    // to new 32 kHz clip B (origin=0, cursor=171, tick=11).
    Track *tr=claim(0x10000);assert(tr);
    tr->play=(Playback){.id={.data=0x20000,.prefix=1,.length=32,.origin=0,.total=5000,.channels=1},
                        .cursor=100,.tick=10,.frac=.75f};
    for(int j=0;j<256;j++) out[j]=.5f;
    uintptr_t s1[2]={(uintptr_t)out,0};
    writes=0;
    Identity idb={.data=(uintptr_t)src_b,.prefix=11,.length=32,.origin=0,.total=4096,.channels=1};
    mix(tr,idb,171,11,32000/48000.f,0,false,s1);
    assert(writes==1 && tr->play.rendered);
    for(int j=0;j<256;j++) assert(fabsf(out[j])<.001f);
    unclaim(tr);

    // Test B: Seamless misaligned NEXT_ID transition (mono 2-stem, end at 2944 -> 2944%256==128).
    Track *t2=claim(0x10008);assert(t2);
    Identity id2a={.data=(uintptr_t)src_2a,.prefix=22,.length=32,.origin=0,.total=5000,.channels=1};
    for(unsigned end=256;end<=3072;end+=256) {
        for(int j=0;j<256;j++) out[j]=.75f;
        writes=0;
        mix(t2,id2a,end,100+end/256,1.f,0,false,s1);
        assert(writes==1 && t2->play.rendered);
        for(int j=0;j<256;j++) assert(fabsf(out[j])<.001f);
    }
    assert(t2->play.entry->key==k2b);
    for(int j=0;j<256;j++) out[j]=.75f;
    writes=0;
    mix(t2,id2a,1024,200,1.f,0,false,s1);
    assert(writes==1 && t2->play.entry->key==k2a);
    unclaim(t2);

    // Test C: Seamless misaligned NEXT_ID transition on 4-channel stereo + 2-channel PREV_ID resolve.
    Track *t4=claim(0x10010);assert(t4);
    Identity id4a={.data=(uintptr_t)src_4a,.prefix=44,.length=32,.origin=0,.total=5000,.channels=2};
    uintptr_t s2[2]={(uintptr_t)stereo[0],(uintptr_t)stereo[1]};
    for(unsigned end=256;end<=3072;end+=256) {
        for(int j=0;j<256;j++) {stereo[0][j]=.75f;stereo[1][j]=-.75f;}
        writes=0;
        mix(t4,id4a,end,300+end/256,1.f,0,false,s2);
        assert(writes==2 && t4->play.rendered);
        for(int j=0;j<256;j++) assert(fabsf(stereo[0][j])<.001f && fabsf(stereo[1][j])<.001f);
    }
    assert(t4->play.entry->key==k4b);
    unclaim(t4);
    Track *t4p=claim(0x10018);assert(t4p);
    uint64_t prev_before=LD(prev_links);
    Identity id4p={.data=(uintptr_t)src_4prev,.prefix=66,.length=32,.origin=1920,.total=5000,.channels=2};
    for(int j=0;j<256;j++) {stereo[0][j]=.75f;stereo[1][j]=-.75f;}
    writes=0;
    mix(t4p,id4p,256,350,1.f,0,false,s2);
    assert(writes==2 && LD(prev_links)==prev_before+1 && t4p->play.entry->key==k4p_link);
    unclaim(t4p);

    // Test D: Future-segment read-ahead preserves active covering entry until boundary.
    Track *tf=claim(0x10020);assert(tf);
    Identity idf1={.data=(uintptr_t)src_2a,.prefix=22,.length=32,.origin=0,.total=6000,.channels=1};
    Identity idf2={.data=(uintptr_t)src_2b,.prefix=33,.length=32,.origin=2880,.total=6000,.channels=1};
    for(int j=0;j<256;j++) out[j]=.75f;
    mix(tf,idf1,256,400,1.f,0,false,s1);
    assert(tf->play.entry->key==k2a && tf->play.rendered);
    for(int j=0;j<256;j++) out[j]=.75f;
    writes=0;
    mix(tf,idf2,512,401,1.f,0,false,s1);
    assert(writes==1 && tf->play.entry->key==k2a && tf->play.queued && tf->play.queued->key==k2fut);
    for(int j=0;j<256;j++) assert(fabsf(out[j])<.001f);
    unclaim(tf);

    // Test E: Joint / simultaneous dialogue handoff scenarios.
    for(int i=0;i<N;i++) {tracks[i].play=(Playback){0};publish(tracks+i,(Playback){0});}
    handoffs=0;ambiguous=0;
    Identity sp_id={.data=(uintptr_t)src_2a,.prefix=22,.length=32,.origin=0,.total=999999,.channels=1};
    Identity sfx_id0={.data=(uintptr_t)src_unv,.prefix=77,.length=32,.origin=0,.total=999999,.channels=1};
    Identity sfx_id1={.data=(uintptr_t)src_unv,.prefix=78,.length=32,.origin=4096,.total=999999,.channels=1};
    Track *sp0=claim(0x20000);assert(sp0);
    mix(sp0,sp_id,256,500,1.f,0,false,s1);assert(sp0->play.rendered);unclaim(sp0);
    // E1: Unvoiced SFX track switching to chunk 2 with 1 speaker active must NOT hijack sp0.
    Track *sfx=claim(0x20010);assert(sfx);
    mix(sfx,sfx_id0,256,500,1.f,0,false,s1);assert(!sfx->play.rendered);unclaim(sfx);
    sfx=claim(0x20010);assert(sfx);
    for(int j=0;j<256;j++) out[j]=.5f;
    writes=0;
    mix(sfx,sfx_id1,512,501,1.f,0,false,s1);
    assert(writes==0 && !sfx->play.entry && LD(handoffs)==0 && LD(ambiguous)==0);
    for(int j=0;j<256;j++) assert(out[j]==.5f);
    unclaim(sfx);
    // E2: Simultaneous speaker sp1 starts with same total=999999; sp0 self-continues with 0 ambiguity.
    Track *sp1=claim(0x20008);assert(sp1);
    mix(sp1,sp_id,256,501,1.f,0,false,s1);assert(sp1->play.rendered);unclaim(sp1);
    sp0=claim(0x20000);assert(sp0);
    for(int j=0;j<256;j++) out[j]=.5f;
    writes=0;
    mix(sp0,sfx_id1,512,501,1.f,0,false,s1);
    assert(writes==1 && sp0->play.rendered && LD(handoffs)==1 && LD(ambiguous)==0);
    unclaim(sp0);
    // E3: Unvoiced SFX track with 2 speakers active must NOT spam ambiguous.
    sfx=claim(0x20010);assert(sfx);
    Identity sfx_id2={.data=(uintptr_t)src_unv,.prefix=79,.length=32,.origin=8192,.total=999999,.channels=1};
    mix(sfx,sfx_id2,768,502,1.f,0,false,s1);
    assert(!sfx->play.entry && LD(ambiguous)==0);
    unclaim(sfx);
    // E4: Truly ambiguous new player with 2 donors at same position MUST still reject.
    for(int i=0;i<N;i++) {tracks[i].play=(Playback){0};publish(tracks+i,(Playback){0});}
    sp0=claim(0x20000);mix(sp0,sp_id,256,600,1.f,0,false,s1);unclaim(sp0);
    sp1=claim(0x20008);mix(sp1,sp_id,256,600,1.f,0,false,s1);unclaim(sp1);
    Track *sp2=claim(0x20018);assert(sp2);
    writes=0;
    mix(sp2,sfx_id1,512,601,1.f,0,false,s1);
    assert(writes==0 && !sp2->play.entry && LD(ambiguous)==1);
    unclaim(sp2);
    // E5: Two staggered simultaneous speakers (sp0 at 9600, sp1 at 512 -> >4096 apart):
    // new player at from=9600 (cursor=9856) cleanly selects sp0 via unique tight match.
    for(int i=0;i<N;i++) {tracks[i].play=(Playback){0};publish(tracks+i,(Playback){0});}
    Identity sp_long={.data=(uintptr_t)src_2long,.prefix=88,.length=32,.origin=0,.total=999999,.channels=1};
    Identity sp_next={.data=(uintptr_t)src_unv,.prefix=90,.length=32,.origin=16000,.total=999999,.channels=1};
    sp0=claim(0x20000);mix(sp0,sp_long,9600,700,1.f,0,false,s1);assert(sp0->play.rendered);unclaim(sp0);
    sp1=claim(0x20008);mix(sp1,sp_long,512,700,1.f,0,false,s1);assert(sp1->play.rendered);unclaim(sp1);
    sp2=claim(0x20020);assert(sp2);
    uint64_t h_before=LD(handoffs),a_before=LD(ambiguous);
    writes=0;
    mix(sp2,sp_next,9856,701,1.f,0,false,s1);
    assert(writes==1 && sp2->play.rendered && LD(handoffs)==h_before+1 && LD(ambiguous)==a_before);
    unclaim(sp2);

    for(int i=0;i<8;i++) {free(streams[i].opus);streams[i].opus=NULL;}
    close(fd);
    memset(&lib,0,sizeof lib);host=NULL;
}
int main(void) {
    rollback();
    check_direct();
    const pengvin_host_api_t api={.memory={.read=read_slot,.write=write_slot}};
    host=&api;
    gain_ru=1;
    // Missed ticks: recover one output block, not the continuity threshold.
    check(32000,1024,2048,16,.75f,2048-171,256,0);
    check(48000,1024,2048,16,.75f,2048-256,256,0);
    check(24000,1024,2048,16,.75f,2048-128,256,0);
    check(96000,1024,3072,16,.75f,3072-512,256,0);
    // A delayed full block can still end within 256 source frames of origin.
    check(32000,85,256,16,0,85,256,0);
    check(32000,85,256,11,0,85,256,0);
    for(unsigned end=171;end<=257;end++)
        check(32000,end-171,end,16,.75f,end-171,256,0);
    check(24000,64,192,16,.5f,64,256,0);
    check(32000,1,170,16,.75f,0,255,1);
    // Even a single missed tick can advance by more than one source block.
    check(32000,85,341,12,.75f,341-171,256,0);
    // Just inside the continuity tolerance, but too far to trust the phase.
    check(32000,1024,1197,11,.75f,1197-171,256,0);
    check(32000,1024,1281,11,.75f,1281-171,256,0);
    // Measured positions retain fractional phase and partial-block placement.
    check(32000,1024,1195,11,.5f,1024.5,256,0);
    check(32000,1,80,16,0,0,120,136);
    check(48000,1024,1152,11,0,1024,128,0);
    check_reused_and_tails();
    check_reused_segments_and_joint();
    puts("Radio: all output positions, tails, segments and joint handoff checks passed");
}
