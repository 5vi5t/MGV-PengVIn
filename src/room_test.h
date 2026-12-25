// Included in tv_test.c. Exercise both live callbacks in the same loaded plugin.
// First compare TV alone, then overlapping dialogue and TV, then dialogue alone.
#include <pthread.h>
#include <math.h>

enum { PLAYERS=256, VOICED=65, TICKS=48, OVERLAP=32 };
static _Alignas(8) uint8_t players[PLAYERS][0x118],source[0x58],pool[48],ag[0x1550],data[3077];
static int16_t speech[TICKS][256];
static float slot[2][256];
static unsigned voice_writes;
static bool voice_ok,cache_ok,tv_ok;
static pthread_barrier_t gate;
static uint32_t (MS *wave)(uintptr_t);
static uint32_t MS original(uintptr_t p) {(void)p;return 123;}
static bool capture(uintptr_t ctx,uintptr_t addr,const uint8_t *old,const uint8_t *value,size_t n) {
    assert(stage_wave(ctx,addr,old,value,n));memcpy(&wave,value,n);return true;
}
static bool room_read(uintptr_t p,uint8_t *out,size_t n) {
    if(p==base+0xa923120 && n==8) put(out,(uintptr_t)pool,n);
    else if(p==base+0xa924088 && n==8) put(out,(uintptr_t)ag,n);
    else if(p==base+0x65f4ef8 && wave && n==8) put(out,(uintptr_t)wave,8);
    else if(IN(players)||IN(source)||IN(pool)||IN(ag)||IN(data)||IN(slot)) memcpy(out,(void*)p,n);
    else return rd(p,out,n);
    return true;
}
static bool room_write(uintptr_t p,const uint8_t *in,size_t n) {
    if(IN(slot[1])) {assert(n==sizeof slot[1]);memcpy(slot[1],in,n);voice_writes++;return true;}
    return wr(p,in,n);
}
static void room_log(uintptr_t ctx,pengvin_log_level_t level,pengvin_utf8_t msg) {
    logger(ctx,level,msg);
    char line[768];assert(msg.len<sizeof line);memcpy(line,msg.data,msg.len);line[msg.len]=0;
    if(strstr(line,"MGV: lookups=256 matches=65 mixed_blocks=3120 stream_errors=0")) voice_ok=true;
    if(strstr(line,"MGV cache: evictions=0 bindings=65 steals=0 restarts=65")) cache_ok=true;
    if(strstr(line,"TV: opens=3 matches=3 mixed_blocks=33 aux_blocks=0 errors=0")) tv_ok=true;
}
static void *play_tv(void *unused) {
    (void)unused;
    for(int i=0;i<OVERLAP;i++) {
        pthread_barrier_wait(&gate);
        if(i==OVERLAP/2) shut(0);
        if(i%(OVERLAP/2)==0) sound_open(0,48000,2,1,true);
        unsigned start=i%(OVERLAP/2)*512;
        put(movie+12,1+start/1600,4);compare(quad+start,512,0,1.5f);
    }
    shut(0);return NULL;
}
static void room_test(pengvin_mod_entry_fn enter,pengvin_host_api_t h) {
    base=(uintptr_t)original-0x43a91f0;h.title_base=base;
    h.hooks.stage_entry=stage;h.hooks.stage_patch=capture;h.log=room_log;
    h.memory.read=room_read;h.memory.write=room_write;
    assert(!rename("valid","tv_patch_001.pak"));
    put(movie+12,1,4);put(movie+20,30,4);
    put(pool,2048,4);put(pool+40,(uintptr_t)slot,8);
    put(source+8,11,4);put(source+0x18,(uintptr_t)data,8);
    for(unsigned i=0;i<sizeof data;i++) data[i]=(uint8_t)(37*i+5);
    for(int j=0;j<PLAYERS;j++) {
        uint8_t *w=players[j];put(w,base+0x65f4e20,8);put(w+8,1,2);
        put(w+0x60,(uintptr_t)source,8);put(w+0x78,1,2);put(w+0xc0,1,4);
        put(w+0xdc,773760,4);put(w+0xbc,48000,2);
    }
    pengvin_mod_callbacks_t cb={.size=sizeof cb};
    assert(enter(&h,&cb) && wave && tvs==4);
    sound_open(0,48000,2,1,true);compare(quad,512,0,1.5f);shut(0);
    pthread_t tv_thread;
    assert(!pthread_barrier_init(&gate,NULL,2) && !pthread_create(&tv_thread,NULL,play_tv,NULL));
    for(int i=0;i<TICKS;i++) {
        if(i<OVERLAP) pthread_barrier_wait(&gate);
        if(i==OVERLAP) assert(!pthread_join(tv_thread,NULL));
        put(ag+0x1548,i+1,4);
        for(int j=0;j<PLAYERS;j++) {
            put(players[j]+0xac,(i+1)*256,4);put(source+0x34,j<VOICED?3077:1024,4);
            unsigned before=voice_writes;
            assert(wave((uintptr_t)players[j])==123 && wave((uintptr_t)players[j])==123);
            assert(voice_writes==before+(j<VOICED));
            if(j<VOICED) for(int k=0;k<256;k++) assert(lrintf(slot[1][k]*32767)==speech[i][k]);
        }
    }
    assert(!pthread_barrier_destroy(&gate));cb.shutdown(0);
    assert(voice_ok && cache_ok && tv_ok);
    assert(!rename("tv_patch_001.pak","valid"));
    puts("Room ABI: 256 players, 65 warm decoders, concurrent TV open/reopen/close, exact PCM");
}
