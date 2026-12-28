#define _GNU_SOURCE
#include "pengvin_mod.h"
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// Model the ABI boundaries, not the mod. Exercise the exact .so shipped.
#define MS __attribute__((ms_abi))
typedef int (MS *Audio)(uintptr_t,uint32_t);
typedef void (MS *Close)(uintptr_t);
static unsigned commits,closes,resets,writes,waves,tvs;
static uintptr_t base,stack[6],offsets[]={0x159,0x2037};
static _Alignas(8) uint8_t movie[0x1d0],snd[2][0x1c0];
static int16_t pcm[2][3][4096][2],quad[359168][4],seek_ref[1024][4];
static pengvin_hook_callback_fn pre,post;
static pengvin_config_float_fn setting;
static bool mismatch,refuse,deny;
static const uint8_t getter[]={15,183,129,170,0,0,0,195};
static const uint8_t factory[]={0x48,0x8d,5,0x39,0x40,0xb8,0xfb,0xc3,0xcc,0xcc,0xcc,0xcc};
static const uint8_t op[]={0x41,0x57,0x41,0x56,0x56,0x57,0x55,0x53};
static void put(uint8_t *p,uintptr_t v,size_t n) {memcpy(p,&v,n);}
static uintptr_t at(uint8_t *p) {uintptr_t v;memcpy(&v,p,8);return v;}
static int MS commit(uintptr_t s,uint32_t bytes) {
    assert((s==(uintptr_t)snd[0] || s==(uintptr_t)snd[1]) && bytes<=sizeof pcm[0][0]);
    commits++;return 74;
}
static int MS reset(uintptr_t s,uint32_t flag) {assert(s==(uintptr_t)snd[0] && flag);resets++;return 51;}
static void MS finish(uintptr_t s) {assert(at((uint8_t*)s+0x180)==(uintptr_t)commit);closes++;}
#define IN(obj) (p>=(uintptr_t)(obj) && n<=sizeof(obj) && p-(uintptr_t)(obj)<=sizeof(obj)-n)
static bool rd(uintptr_t p,uint8_t *out,size_t n) {
    if(p==base+0x65f4e20 && n==8) put(out,base+0x34eb0,8);
    else if(p==base+0x65f4ef8 && n==8) put(out,base+0x43a91f0,8);
    else if(p==base+0x43a91f0 && n==8) memcpy(out,getter,8);
    else if(p==base+0x5f172c0 && n==12) {memcpy(out,factory,n);if(mismatch) out[2]++;}
    else if(p==base+0x1a9b300 && n==8) memcpy(out,op,n);
    else if(IN(movie) || IN(stack) || IN(offsets) || IN(snd) || IN(pcm)) memcpy(out,(void*)p,n);
    else return false;
    return true;
}
static bool wr(uintptr_t p,const uint8_t *in,size_t n) {
    if(IN(snd)) {
        unsigned off=(p-(uintptr_t)snd)%sizeof snd[0];
        assert(n==8 && (off==0x180 || off==0x1a0 || off==0x1a8));
        if(deny && off==0x180) return false;
    } else {
        assert(IN(pcm[0][1]) || IN(pcm[1][1]));writes++;
    }
    memcpy((void*)p,in,n);return true;
}
static void logger(uintptr_t ctx,pengvin_log_level_t level,pengvin_utf8_t msg) {
    (void)ctx;printf("TV test[%u]: %.*s\n",level,(int)msg.len,msg.data);
}
static bool stage_wave(uintptr_t ctx,uintptr_t addr,const uint8_t *expected,const uint8_t *replacement,size_t len) {
    uintptr_t original=base+0x43a91f0;
    assert(!ctx && addr==base+0x65f4ef8 && len==8);
    assert(!memcmp(expected,&original,len) && memcmp(expected,replacement,len));
    waves++;return true;
}
static bool stage(uintptr_t ctx,uintptr_t addr,const uint8_t *code,size_t len,
                  pengvin_hook_callback_fn a,pengvin_hook_callback_fn b,uintptr_t user,const uint64_t *gate) {
    assert(!ctx && !user && !gate && a);
    assert(addr==base+0x1a9b300 && len==8 && !memcmp(code,op,8) && b);
    if(refuse) return false;
    tvs++;pre=a;post=b;return true;
}
static uint32_t reg_float(uintptr_t ctx,pengvin_utf8_t key,pengvin_utf8_t label,pengvin_utf8_t desc,
    double def,double min,double max,double step,pengvin_config_float_fn cb,uintptr_t user) {
    assert(!ctx && key.len && label.len && desc.len && def>=min && def<=max && step>0);
    setting=cb;return user+1;
}
static double get_float(uintptr_t ctx,uint32_t id) {assert(!ctx);return id==2?1.5:0;}
static void sound_open(int which,unsigned hz,unsigned ch,unsigned ok,bool hooked) {
    uint8_t *s=snd[which];
    put(s+0x84,1,4);put(s+0x98,sizeof pcm[0][0],4);put(s+0xa4,(uintptr_t)pcm[which],8);
    stack[5]=(uintptr_t)movie;
    pengvin_regs_t r={.rsp=(uintptr_t)stack,.rcx=(uintptr_t)s,.rdx=hz,.r8=ch};
    pre(0,&r);
    put(s+0x180,(uintptr_t)commit,8);put(s+0x1a0,(uintptr_t)reset,8);put(s+0x1a8,(uintptr_t)finish,8);
    r=(pengvin_regs_t){.rax=ok};post(0,&r);assert(r.rax==ok);
    assert((at(s+0x180)!=(uintptr_t)commit)==hooked);
    assert((at(s+0x1a8)!=(uintptr_t)finish)==hooked);
    if(!hooked) assert(at(s+0x1a0)==(uintptr_t)reset);
}
static void send_pcm(int which,unsigned n,bool mixed) {
    unsigned old=writes,called=commits;
    for(unsigned i=0;i<n;i++) for(unsigned c=0;c<2;c++) pcm[which][1][i][c]=1100;
    assert(((Audio)at(snd[which]+0x180))((uintptr_t)snd[which],4*n)==74);
    assert(commits==called+1 && writes==old+mixed);
    if(!mixed) for(unsigned i=0;i<n;i++) for(unsigned c=0;c<2;c++) assert(pcm[which][1][i][c]==1100);
}
static void compare(int16_t ref[][4],unsigned n,float en,float ru) {
    send_pcm(0,n,true);
    for(unsigned i=0;i<n;i++) for(unsigned c=0;c<2;c++) {
        float x=1100*en+ref[i][c]*(1-en)+ref[i][c+2]*ru;
        int expected=x>32767?32767:x< -32768?-32768:(int)x;
        assert(pcm[0][1][i][c]==expected);
    }
}
static void shut(int i) {((Close)at(snd[i]+0x1a8))((uintptr_t)snd[i]);}
#include "room_test.h"
int main(int argc,char **argv) {
    assert(argc==2);void *so=dlopen("./mgv_voice.so",RTLD_NOW|RTLD_LOCAL);assert(so);
    pengvin_mod_entry_fn enter=(pengvin_mod_entry_fn)dlsym(so,"pengvin_mod_entry");assert(enter);
    FILE *f=fopen("quad.s16","rb");assert(f && fread(quad,1,sizeof quad,f)==sizeof quad);fclose(f);
    f=fopen("mixed1.s16","rb");assert(f && fread(speech,1,sizeof speech,f)==sizeof speech);fclose(f);
    FILE *mix=fopen("tv_mixed.s16","wb");assert(mix);
    FILE *other=fopen("tv_second.s16","wb");assert(other);
    assert(!chdir(argv[1]));f=fopen("seek.s16","rb");assert(f && fread(seek_ref,1,sizeof seek_ref,f)==sizeof seek_ref);fclose(f);
    base=(uintptr_t)commit-0x100000;
    pengvin_host_api_t h={.size=sizeof h,.abi_version=1,.title_base=base,.title_timestamp=0x6af783d4,
        .title_image_size=0xb06d000,.log=logger,.mod_dir=PENGVIN_UTF8_LIT("."),.hooks={.stage_patch=stage_wave,.stage_entry=stage},
        .config={.register_float=reg_float,.get_float=get_float},.memory={.read=rd,.write=wr}};
    pengvin_mod_callbacks_t cb={.size=sizeof cb};
    assert(enter(&h,&cb) && waves==1 && !tvs);cb.shutdown(0); // all packs malformed
    assert(!rename("valid","tv_patch_001.pak"));
    mismatch=true;assert(enter(&h,&cb) && waves==2 && !tvs);cb.shutdown(0);mismatch=false;
    refuse=true;assert(enter(&h,&cb) && waves==3 && !tvs);cb.shutdown(0);refuse=false;
    // Later pack takes precedence over a valid row with bad packet framing.
    assert(!rename("broken","tv_patch_002.pak"));
    put(movie,1280,4);put(movie+4,720,4);put(movie+8,225,4);put(movie+12,1,4);
    put(movie+20,30,4);put(movie+24,1,4);put(movie+0x38,2,4);put(movie+0x12c,2,4);
    put(movie+0x1c8,(uintptr_t)offsets,8);
    assert(enter(&h,&cb) && waves==4 && tvs==1);
    sound_open(0,48000,2,1,true);sound_open(1,48000,2,1,true);
    send_pcm(0,512,false);send_pcm(1,512,false);shut(0);shut(1);cb.shutdown(0);
    assert(!rename("tv_patch_002.pak","broken"));
    assert(enter(&h,&cb) && waves==5 && tvs==2 && setting);
    sound_open(0,48000,2,0,false);sound_open(0,44100,2,1,false);sound_open(0,48000,1,1,false);
    movie[0]++;sound_open(0,48000,2,1,false);movie[0]--;
    deny=true;sound_open(0,48000,2,1,false);deny=false;
    sound_open(0,48000,2,1,true);sound_open(1,48000,2,1,true);
    send_pcm(1,512,false);
    for(unsigned i=0;i<359168;) {
        unsigned n=359168-i;if(n>2047) n=2047;
        put(movie+12,i/1600+1,4);compare(quad+i,n,0,1.5f);
        assert(fwrite(pcm[0][1],4,n,mix)==n);
        if(!i) {
            send_pcm(1,512,true);
            for(int j=0;j<512;j++) assert(!pcm[1][1][j][0] && !pcm[1][1][j][1]);
        }
        i+=n;
    }
    assert(!fclose(mix));send_pcm(0,64,false);send_pcm(1,64,false);
    put(movie+12,1,4);setting(0,1,.25);setting(1,2,1);compare(quad,1024,.25,1);
    put(movie+12,62,4);compare(seek_ref,1024,.25,1);
    put(movie+12,1,4);assert(((Audio)at(snd[0]+0x1a0))((uintptr_t)snd[0],1)==51 && resets==1);
    compare(quad,1024,.25,1);
    // Short reset (< 24000 samples / 0.5 s) must still honor tv_reset().
    assert(((Audio)at(snd[0]+0x1a0))((uintptr_t)snd[0],1)==51 && resets==2);
    compare(quad,1024,.25,1);
    // Aux track at gain_en=1.0 leaves audio untouched without rewriting.
    setting(0,1,1);send_pcm(1,256,false);setting(0,1,.25);
    put(snd[0]+0x84,16,4);send_pcm(0,64,false);
    shut(1);shut(0);assert(closes==4);
    sound_open(0,48000,2,1,true);compare(quad,256,.25,1);
    cb.tick(0,1800,.016,true);cb.shutdown(0);
    assert(at(snd[0]+0x180)==(uintptr_t)commit && at(snd[0]+0x1a0)==(uintptr_t)reset && at(snd[0]+0x1a8)==(uintptr_t)finish);
    send_pcm(0,64,false);shut(0);assert(closes==5);
    assert(!rename("tv_patch_001.pak","valid"));
    h.title_dir=(pengvin_utf8_t){(const uint8_t*)"game",4};
    assert(enter(&h,&cb) && waves==6 && tvs==3);
    sound_open(0,48000,2,1,true);
    put(movie+20,15,4);
    for(unsigned i=0;i<657568;) {
        unsigned n=657568-i;if(n>4096) n=4096;
        put(movie+12,i/3200+1,4);send_pcm(0,n,true);
        assert(fwrite(pcm[0][1],4,n,other)==n);i+=n;
    }
    assert(!fclose(other));shut(0);cb.shutdown(0);
    // A host without optional entry hooks must retain the voice mixer.
    h.hooks.stage_entry=NULL;
    assert(enter(&h,&cb) && waves==7 && tvs==3);cb.shutdown(0);
    room_test(enter,h);
    assert(!dlclose(so));
    printf("TV ABI: %u PCM writes, %u forwarded unlocks, 359168 stereo frames exact, seek/loop/gains/fallback/restore checked\n",writes,commits);
}
