#define _GNU_SOURCE
#include "pengvin_mod.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>
#include <sys/mman.h>
#include <unistd.h>

// Stand-in ABI host. This tests the *shared object*, not a copy of the mixer.
static uint8_t *base;
static _Alignas(8) uint8_t wp[0x118],source[0x58],pool[48],ag[0x1550],block[16391];
static float slots[4096][256];
static bool span_ok, active_seen, missing_seen, skips_seen, replay_seen;
static unsigned probes;
static bool readable(uintptr_t p,size_t n) {
    assert(p==(uintptr_t)slots && n==sizeof slots);
    probes++;
    return span_ok;
}
static const uint8_t getter[]={0x0f,0xb7,0x81,0xaa,0,0,0,0xc3};
static unsigned writes;
static bool refuse;
typedef uint32_t (__attribute__((ms_abi)) *Getter)(uintptr_t);
static uintptr_t pending;
static pengvin_config_float_fn setting;
static void put(uint8_t *p,uint64_t x,size_t len) {memcpy(p,&x,len);}
static bool rd(uintptr_t p,uint8_t *out,size_t n) {
    if(p<65536) return false;
    memcpy(out,(void*)p,n);return true;
}
static bool wr(uintptr_t p,const uint8_t *in,size_t n) {
    assert(p>=(uintptr_t)slots[1] && p+n<=(uintptr_t)slots[3]);
    memcpy((void*)p,in,n);writes++;return true;
}
static void logger(uintptr_t ctx,pengvin_log_level_t level,pengvin_utf8_t msg) {
    (void)ctx;printf("host log[%u]: %.*s\n",level,(int)msg.len,msg.data);
    char line[768];assert(msg.len<sizeof line);
    memcpy(line,msg.data,msg.len);line[msg.len]=0;
    if(strstr(line,"vt27=missing calls=0")) missing_seen=true;
    if(strstr(line,"vt27=active calls=") && strstr(line,"pool_word=0 fallback=")) active_seen=true;
    if(strstr(line,"MGV skips: player=1 inactive=1 channels=1 source=1 codec=1 cursor=1 data=1 pool=2 slot=3")) skips_seen=true;
    if(strstr(line,"lookups=1 matches=1 mixed_blocks=128 stream_errors=0")) replay_seen=true;
}
static bool stage(uintptr_t ctx,uintptr_t addr,const uint8_t *expected,const uint8_t *replacement,size_t len) {
    assert(ctx==0 && addr==(uintptr_t)base+0x65f4ef8 && len==8);
    assert(!memcmp(expected,(void*)addr,len) && memcmp(expected,replacement,len));
    if(refuse) return false;
    memcpy(&pending,replacement,len);return true;
}
// In the combined setup both hook types must be accepted. The separate
// TV host exercises the actual callbacks and checks the resulting PCM.
static bool stage_tv(uintptr_t ctx,uintptr_t addr,const uint8_t *code,size_t n,
                     pengvin_hook_callback_fn before,pengvin_hook_callback_fn after,
                     uintptr_t user,const uint64_t *gate) {
    assert(!ctx && !user && !gate && before && after && pending);
    assert(addr==(uintptr_t)base+0x1a9b300 && n==8 && !memcmp(code,(void*)addr,n));
    return true;
}
static uint32_t reg_float(uintptr_t ctx,pengvin_utf8_t key,pengvin_utf8_t label,pengvin_utf8_t desc,
    double def,double min,double max,double step,pengvin_config_float_fn cb,uintptr_t user) {
    assert(!ctx && key.len==7 && label.len && desc.len && min==0 && step>0 && max>def && cb);
    setting=cb;return user+1;
}
static double get_float(uintptr_t ctx,uint32_t id) {(void)ctx;return id==2?1.5:0;}
static void drive(unsigned channels,unsigned pos,unsigned tick) {
    put(wp+0xac,pos*channels,4);put(ag+0x1548,tick,4);
    uintptr_t table; Getter method;
    memcpy(&table,wp,8);memcpy(&method,(void*)(table+27*8),8);
    put(wp+0xaa,0xabcd,2);
    assert(method((uintptr_t)wp)==0xabcd);
}
static void setup(unsigned ch,unsigned len) {
    put(wp+0x78,ch,2);put(wp+0xdc,1000000*ch,4);put(source+0x34,len,4);
    put(wp+0xbc,48000,2);put(source+0x54,0,4);
    for(int i=0;i<16391;i++) block[i]=(uint8_t)(i*37+5);
}
static void play(unsigned ch,unsigned len,unsigned total,const char *name) {
    setup(ch,len); FILE *out=fopen(name,"wb");assert(out);
    unsigned old=writes;
    for(unsigned i=0;i<total;i+=256) {
        for(int j=0;j<256;j++) slots[1][j]=slots[2][j]=.125f;
        drive(ch,i+256,i/256+1);
        assert(writes==old+ch);old=writes;
        drive(ch,i+256,i/256+1);assert(writes==old);
        for(unsigned j=0;j<256 && i+j<total;j++) for(unsigned c=0;c<ch;c++) {
            float f=slots[1+c][j]; assert(isfinite(f) && fabsf(f)<=1);
            int16_t v=lrintf(f*32767);assert(fwrite(&v,2,1,out)==1);
        }
    }
    assert(!fclose(out));
}
static pengvin_utf8_t path(const char *s) {return (pengvin_utf8_t){(const uint8_t*)s,strlen(s)};}
#include "handoff_test.h"
#include "bench.h"
int main(int argc,char **argv) {
    assert(argc==7 || argc==2 || (argc==3 && !strcmp(argv[2],"update")));
    void *so=dlopen(argc==7?argv[2]:"./mgv_voice.so",RTLD_NOW|RTLD_LOCAL);
    if(!so) {puts(dlerror());return 1;}
    pengvin_mod_entry_fn enter=(pengvin_mod_entry_fn)dlsym(so,"pengvin_mod_entry");assert(enter);
    base=mmap(NULL,0xb06d000,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(base!=MAP_FAILED);
    uintptr_t b=(uintptr_t)base;
    const uint8_t factory[]={0x48,0x8d,5,0x39,0x40,0xb8,0xfb,0xc3,0xcc,0xcc,0xcc,0xcc};
    const uint8_t open_code[]={0x41,0x57,0x41,0x56,0x56,0x57,0x55,0x53};
    memcpy(base+0x5f172c0,factory,sizeof factory);memcpy(base+0x1a9b300,open_code,sizeof open_code);
    put(base+0x65f4e20,b+0x34eb0,8);put(base+0x65f4ef8,b+0x43a91f0,8);
    put(base+0xa923120,(uintptr_t)pool,8);put(base+0xa924088,(uintptr_t)ag,8);
    put(pool,4096,4);put(pool+40,(uintptr_t)slots,8);
    put(wp,b+0x65f4e20,8);put(wp+8,1,2);put(wp+10,2,2);put(wp+0x60,(uintptr_t)source,8);
    put(wp+0xc0,1,4);put(source+8,11,4);put(source+0x18,(uintptr_t)block,8);
    pengvin_host_api_t h={.size=sizeof h,.abi_version=1,.title_base=b,.title_timestamp=0x6af783d4,
        .title_image_size=0xb06d000,.log=logger,.mod_dir=path(argv[1]),.hooks={.stage_patch=stage,.stage_entry=stage_tv},
        .config={.register_float=reg_float,.get_float=get_float},.memory={.read=rd,.write=wr,.is_readable=readable}};
    pengvin_mod_callbacks_t cb={.size=sizeof cb};
    assert(!enter(NULL,&cb));h.abi_version=2;assert(!enter(&h,&cb));h.abi_version=1;
    assert(!enter(&h,&cb));memcpy(base+0x43a91f0,getter,8);
    size_t page=sysconf(_SC_PAGESIZE);
    assert(!mprotect((void*)((b+0x43a91f0)&~(page-1)),page,PROT_READ|PROT_EXEC));
    if(argc==7) return bench(argv,&h,&cb,enter);
    h.title_timestamp++;assert(!enter(&h,&cb));h.title_timestamp--;
    char bad[4096];snprintf(bad,sizeof bad,"%s/bad",argv[1]);h.mod_dir=path(bad);assert(!enter(&h,&cb));
    h.mod_dir=path(argv[1]);refuse=true;assert(!enter(&h,&cb) && !pending);refuse=false;
    // Play layout: leftover patch in mod_dir; complete set in title_dir/mgv_voice.
    char mods[4096],game[4096];
    snprintf(mods,sizeof mods,"%s/Mods",argv[1]);snprintf(game,sizeof game,"%s/Game Files",argv[1]);
    h.mod_dir=path(mods);assert(!enter(&h,&cb) && !pending);
    h.title_dir=path(game);assert(enter(&h,&cb) && pending && cb.shutdown && cb.tick && setting);
    puts("ABI host: loaded assets from title_dir/mgv_voice despite incomplete mod directory");
    // Staging is not installation. Run the actual eight-byte Win64 getter
    // before applying the staged replacement, then dispatch by vtable.
    setup(1,3077);drive(1,256,1);cb.tick(0,600,.016,true);assert(missing_seen && !writes);
    put(base+0x65f4ef8,pending,8);
    _Alignas(8) uint8_t copy[28*8];memcpy(copy,base+0x65f4e20,sizeof copy);
    put(wp,(uintptr_t)copy,8);put(copy,0,8);drive(1,256,1);put(copy,b+0x34eb0,8);
    put(wp+0xc0,2,4);drive(1,256,1);put(wp+0xc0,1,4);
    put(wp+0x78,3,2);drive(1,256,1);put(wp+0x78,1,2);
    put(wp+0x60,0,8);drive(1,256,1);put(wp+0x60,(uintptr_t)source,8);
    put(source+8,1,4);drive(1,256,1);put(source+8,11,4);
    drive(1,0,1);put(source+0x34,7,4);drive(1,256,1);put(source+0x34,3077,4);
    put(pool,1024,4);put(wp+8,1024,2);drive(1,256,1);
    put(pool,0,4);put(wp+8,4096,2);drive(1,256,1);
    put(wp+8,2,2);put(wp+0x78,2,2);drive(2,256,1);
    put(wp+8,1,2);put(wp+0x78,1,2);drive(1,256,1);
    drive(1,256,1); // unreadable span: no repeated scan until a later frame
    assert(!writes && probes==1);span_ok=true;
    cb.tick(0,1200,.016,true);assert(active_seen && skips_seen);
    put(wp,b+0x65f4e20,8);
    for(int i=1;i<=128;i++) drive(1,i*256,i);
    cb.tick(0,1800,.016,true);assert(replay_seen && probes==2 && writes==128);
    put(pool,0xffffffff,4);put(wp,(uintptr_t)copy,8);
    drive(1,129*256,129);assert(writes==129 && probes==2);
    put(wp,b+0x65f4e20,8);put(pool,4096,4);
    unsigned start=writes;
    setup(1,8);drive(1,256,1);assert(writes==start); // bad packet
    setup(1,3077);block[0]++;drive(1,256,2);assert(writes==start); // unknown audio
    setup(1,3077);put(wp+8,65535,2);drive(1,256,3);assert(writes==start);put(wp+8,1,2);
    put(pool,0,4);play(1,3077,773760,"mixed1.s16");
    put(pool,0xffffffff,4);play(2,16391,359168,"mixed2.s16");
    put(pool,4096,4);
    setting(0,1,1);setting(1,2,0);setup(1,3077);slots[1][1]=.123f;drive(1,256,1);assert(slots[1][1]==.123f);
    setting(0,1,0);setting(1,2,1);setup(1,2048);put(wp+0xbc,32000,2);
    unsigned old=writes;
    FILE *f=fopen("mono.s16","wb");assert(f);
    for(unsigned i=1;i<=200;i++) {
        drive(1,i*512/3,i); assert(writes==old+i);
        for(int j=0;j<256;j++) {int16_t v=lrintf(slots[1][j]*32767);assert(fwrite(&v,2,1,f)==1);}
    }
    assert(!fclose(f));
    // Capture a 1:1 reference from the same decoded mono stream. Skip three
    // ticks, then check the whole recovered 32 kHz block, including its phase.
    float ref[256];
    put(wp+0xbc,48000,2);drive(1,36000,201);
    memcpy(ref,slots[1],sizeof ref);
    put(wp+0xbc,32000,2);
    // Long pause, then a 256-frame jump with just one missed tick.
    const unsigned gaps[][3]={{35488,202,206},{35744,207,209}};
    for(unsigned n=0;n<2;n++) {
        drive(1,gaps[n][0],gaps[n][1]);
        drive(1,36000,gaps[n][2]);
        assert(writes==old+203+2*n);
        float peak=0;
        for(unsigned j=0;j<256;j++) {
            unsigned k=256-171+j*2/3;
            float expected=ref[k];
            if(j*2%3) expected+=(ref[k+1]-ref[k])*(j*2%3)/3.f;
            assert(fabsf(slots[1][j]-expected)<.00002f);
            peak=fmaxf(peak,fabsf(expected));
        }
        assert(peak>.0001f);
    }
    puts("ABI host: 32 kHz radio after short and long gaps matches decoded reference");
    if(argc==3) {
        // 48 kHz mono, unity speech gain. Distinct test IDs, repeated getter and partial tail.
        for(unsigned id=4;id<=9;id++) {
            char name[32];snprintf(name,sizeof name,"mono80_%u.s16",id);
            play(1,2048+id,48000,name);
            for(int j=128;j<256;j++) assert(slots[1][j]==.125f);
        }
        handoff_test();
    }
    cb.tick(0,1800,.016,true);cb.shutdown(0);
    old=writes;drive(1,35000,201);assert(writes==old);
    assert(!dlclose(so));assert(!munmap(base,0xb06d000));
    printf("ABI host: %u guarded mixer writes; duplicate, reject, shutdown checks passed\n",writes);
}
