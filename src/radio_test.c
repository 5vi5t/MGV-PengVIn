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
    puts("Radio: all output positions match; 32 kHz gap spans 171 source frames per 256 outputs");
}
