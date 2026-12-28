// Included once by mgv.c. PengVIn hook callbacks are SysV, Bink's own
// per-sound callbacks are Win64. No patching of code or global Bink exports.
#pragma once
#include "tv_pack.h"

enum { BINK_FACTORY=0x5f172c0, BINK_OPEN=0x1a9b300, UNLOCK=0x180, RESET=0x1a0,
       CLOSE=0x1a8, TV_SLOTS=32, TV_DEPTH=8 };
static const uint8_t factory_code[]={0x48,0x8d,0x05,0x39,0x40,0xb8,0xfb,0xc3,0xcc,0xcc,0xcc,0xcc};
static const uint8_t open_code[]={0x41,0x57,0x41,0x56,0x56,0x57,0x55,0x53};
#define WIN __attribute__((ms_abi))
typedef int (WIN *SoundFn)(uintptr_t,uint32_t);
typedef void (WIN *CloseFn)(uintptr_t);
typedef struct {
    uintptr_t sound,movie,unlock,reset,close;
    const TvClip *clip;
    uint32_t frame;
    uint64_t cursor;
    bool primary,resync,mixed;
    TvDecoder *decoder;
} TvSlot;
static TvLibrary tv;
static TvSlot sounds[TV_SLOTS];
static pthread_mutex_t tv_lock=PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t opens,matched,blocks,failed,aux_blocks,last_key;
static int WIN tv_unlock(uintptr_t sound,uint32_t len);
static int WIN tv_reset(uintptr_t sound,uint32_t flag);
static void WIN tv_close(uintptr_t sound);

static void tv_stats(void) {
    if(!tv.count) return;
    char line[220];
    snprintf(line,sizeof line,"TV: opens=%lu matches=%lu mixed_blocks=%lu aux_blocks=%lu errors=%lu last_sig=%016lx",
        atomic_load(&opens),atomic_load(&matched),atomic_load(&blocks),atomic_load(&aux_blocks),
        atomic_load(&failed),atomic_load(&last_key));
    logmsg(PENGVIN_LOG_INFO,line);
}
static TvSlot *tv_slot(uintptr_t sound) {
    for(int i=0;i<TV_SLOTS;i++) if(sounds[i].sound==sound) return sounds+i;
    return NULL;
}
static TvSlot *tv_main(uintptr_t movie) {
    for(int i=0;i<TV_SLOTS;i++) if(sounds[i].primary && sounds[i].movie==movie) return sounds+i;
    return NULL;
}
static bool tv_replace(uintptr_t at,uintptr_t expected,uintptr_t replacement) {
    uintptr_t actual;
    return READ(at,actual) && actual==expected && host->memory.write(at,(const uint8_t*)&replacement,8);
}
static void tv_detach(TvSlot *t) {
    if(!t->sound) return;
    tv_replace(t->sound+UNLOCK,(uintptr_t)tv_unlock,t->unlock);
    if(t->reset) tv_replace(t->sound+RESET,(uintptr_t)tv_reset,t->reset);
    tv_replace(t->sound+CLOSE,(uintptr_t)tv_close,t->close);
    if(t->decoder) {free(t->decoder->s.opus);free(t->decoder);}
    *t=(TvSlot){0};
}
static void tv_cleanup(void) {
    pthread_mutex_lock(&tv_lock);
    for(int i=0;i<TV_SLOTS;i++) tv_detach(sounds+i);
    tv_release(&tv);
    pthread_mutex_unlock(&tv_lock);
}
static void WIN tv_close(uintptr_t sound) {
    pthread_mutex_lock(&tv_lock);
    TvSlot *t=tv_slot(sound);
    CloseFn orig=t?(CloseFn)t->close:NULL;
    if(t) tv_detach(t);
    pthread_mutex_unlock(&tv_lock);
    if(orig) orig(sound);
}
static int WIN tv_reset(uintptr_t sound,uint32_t flag) {
    pthread_mutex_lock(&tv_lock);
    TvSlot *t=tv_slot(sound);
    SoundFn orig=t?(SoundFn)t->reset:NULL;
    if(t && flag) t->resync=true;
    pthread_mutex_unlock(&tv_lock);
    return orig?orig(sound,flag):1;
}
static bool tv_time(TvSlot *t) {
    uint32_t stamps[4]; // frame, last frame, frame rate numerator, denominator
    if(!READ(t->movie+12,stamps)) return false;
    uint32_t frame=stamps[0],rate=stamps[2],div=stamps[3];
    if(!rate || !div || div>rate || rate>240ull*div) return false;
    if(!t->frame || t->resync || (frame && (frame+2ull<t->frame || frame>t->frame+45ull))) {
        uint64_t target=frame>1?(uint64_t)(frame-1)*TV_HZ:0;
        if(target>UINT64_MAX/div) return false;
        target=target*div/rate;
        if(!t->frame || t->resync || target>t->cursor+24000 || target+24000<t->cursor) t->cursor=target;
        t->resync=false;
    }
    t->frame=frame?frame:1;
    return true;
}
static void tv_mix(TvSlot *t,uint32_t bytes) {
    if(!bytes || bytes%4 || bytes>TV_BLOCK*4) return;
    TvSlot *main=t->primary?t:tv_main(t->movie);
    if(!main || main->clip!=t->clip || (!t->primary && !main->mixed)) return;
    unsigned n=bytes/4;
    uint64_t pos=0;
    if(t->primary) {
        t->mixed=false;
        if(!tv_time(t)) {failed++;return;}
        pos=t->cursor; t->cursor+=n;
        if(pos>=t->clip->audio.samples) return;
        if(n>t->clip->audio.samples-pos) n=t->clip->audio.samples-pos;
    }
    // Bink stereo PCM16: current ring index, stride in bytes, unaligned data pointer.
    uint8_t buf[0x2c];
    if(!READ(t->sound+0x84,buf)) {failed++;return;}
    unsigned idx=u32(buf),stride=u32(buf+0x14);
    uintptr_t base=ptr(buf+0x20);
    if(idx>=16 || stride<bytes || stride>0x1000000 || base<65536 || base%2 ||
       base>(uintptr_t)INTPTR_MAX-16ull*stride) {failed++;return;}
    uintptr_t at=base+idx*stride;
    TvDecoder *d=main->decoder;
    float en=atomic_load_explicit(&gain_en,memory_order_relaxed),
          ru=atomic_load_explicit(&gain_ru,memory_order_relaxed);
    if(!t->primary && en==1) return;
    if(!t->primary && en==0) {
        memset(d->block,0,n*4);
    } else {
        if(!read_at(at,d->block,n*4)) {atomic_fetch_add_explicit(&failed,1,memory_order_relaxed);return;}
        if(t->primary) {
            if(!tv_render(d,t->clip,(uint32_t)pos,n,en,ru)) {atomic_fetch_add_explicit(&failed,1,memory_order_relaxed);return;}
        } else {
            for(unsigned i=0;i<n;i++) for(int j=0;j<2;j++) d->block[i][j]=tv_clip(d->block[i][j]*en);
        }
    }
    if(!host->memory.write(at,(const uint8_t*)d->block,n*4)) {atomic_fetch_add_explicit(&failed,1,memory_order_relaxed);return;}
    if(t->primary) {t->mixed=true; atomic_fetch_add_explicit(&blocks,1,memory_order_relaxed);}
    else atomic_fetch_add_explicit(&aux_blocks,1,memory_order_relaxed);
}
static int WIN tv_unlock(uintptr_t sound,uint32_t len) {
    pthread_mutex_lock(&tv_lock);
    TvSlot *t=tv_slot(sound);
    SoundFn orig=t?(SoundFn)t->unlock:NULL;
    if(t) tv_mix(t,len);
    pthread_mutex_unlock(&tv_lock);
    // Never hold a module lock while handing control back to the game.
    return orig?orig(sound,len):0;
}
static bool title_fn(uintptr_t fn) {
    return fn>=host->title_base+0x1000 && fn<host->title_base+host->title_image_size;
}
static void tv_attach(uintptr_t sound,uintptr_t movie) {
    uint8_t info[0x1d0];
    uint64_t offsets[2];
    if(!sound || sound%8 || sound>(uintptr_t)INTPTR_MAX-0x1c0 || movie%8 ||
       !READ(movie,info) || u32(info+8)<2 || !READ(ptr(info+0x1c8),offsets)) return;
    uint32_t id[]={u32(info+8),u32(info),u32(info+4),u32(info+0x38),
                   (uint32_t)offsets[0]&~3u,(uint32_t)offsets[1]&~3u};
    uint64_t key=finish_id(update_id(GOLD^sizeof id,(const uint8_t*)id,sizeof id));
    opens++; last_key=key;
    const TvClip *clip=tv_find(&tv,key);
    if(!clip || tv_slot(sound)) return;
    TvSlot *t=tv_slot(0);
    uintptr_t unlock,close,reset;
    if(!t || !READ(sound+UNLOCK,unlock) || !READ(sound+CLOSE,close) ||
       !READ(sound+RESET,reset) || !title_fn(unlock) || !title_fn(close)) {failed++;return;}
    bool primary=!tv_main(movie);
    TvDecoder *d=primary?calloc(1,sizeof *d):NULL;
    if(primary && !d) {failed++;return;}
    *t=(TvSlot){.sound=sound,.movie=movie,.clip=clip,.primary=primary,.decoder=d,
        .unlock=unlock,.close=close,.reset=primary && title_fn(reset)?reset:0};
    if(!tv_replace(sound+CLOSE,close,(uintptr_t)tv_close) ||
       (t->reset && !tv_replace(sound+RESET,reset,(uintptr_t)tv_reset)) ||
       !tv_replace(sound+UNLOCK,unlock,(uintptr_t)tv_unlock)) {
        tv_detach(t); failed++;return;
    }
    matched++;
}
// Register arguments are volatile across BinkSoundOpen. Pair them on this
// thread and inspect the initialized sound only after a successful return.
typedef struct {uintptr_t sound,movie;} TvOpen;
static _Thread_local TvOpen pending[TV_DEPTH];
static _Thread_local unsigned depth;
static void tv_before(uintptr_t user,pengvin_regs_t *r) {
    (void)user;
    unsigned i=depth++;
    if(i>=TV_DEPTH) return;
    pending[i]=(TvOpen){0};
    if(!r || (uint32_t)r->rdx!=TV_HZ || (uint32_t)r->r8!=2 ||
       r->rsp<65536 || r->rsp>(uintptr_t)INTPTR_MAX-48) return;
    pthread_rwlock_rdlock(&life);
    if(ready && READ(r->rsp+0x28,pending[i].movie)) pending[i].sound=r->rcx;
    pthread_rwlock_unlock(&life);
}
static void tv_after(uintptr_t user,pengvin_regs_t *r) {
    (void)user;
    if(!depth || --depth>=TV_DEPTH || !r || !(uint32_t)r->rax) return;
    TvOpen p=pending[depth];
    if(!p.sound || !p.movie) return;
    pthread_rwlock_rdlock(&life);
    if(ready) {
        pthread_mutex_lock(&tv_lock);
        tv_attach(p.sound,p.movie);
        pthread_mutex_unlock(&tv_lock);
    }
    pthread_rwlock_unlock(&life);
}
static void tv_load(int dir) {
    for(int i=1;i<=TV_PACKS;i++) tv_add(&tv,dir,i);
}
static void tv_stage(void) {
    uintptr_t base=host->title_base;
    uint8_t a[sizeof factory_code],b[sizeof open_code];
    opens=matched=blocks=aux_blocks=failed=last_key=0;
    if(!tv.count) {
        logmsg(PENGVIN_LOG_WARN,"TV: missing/invalid tv_patch_001.pak (MGVT v1); original TV retained");
    } else if(!READ(base+BINK_FACTORY,a) || memcmp(a,factory_code,sizeof a) ||
              !READ(base+BINK_OPEN,b) || memcmp(b,open_code,sizeof b)) {
        logmsg(PENGVIN_LOG_WARN,"TV: unsupported Bink layout; original TV retained");
    } else if(!host->hooks.stage_entry ||
              !host->hooks.stage_entry(host->hooks.ctx,base+BINK_OPEN,open_code,sizeof b,tv_before,tv_after,0,NULL)) {
        logmsg(PENGVIN_LOG_WARN,"TV: Bink stage_entry refused; original TV retained");
    } else {
        char msg[128];
        snprintf(msg,sizeof msg,"TV: Bink staged; MGVT packs=%u rows=%u",tv.opened,tv.count);
        logmsg(PENGVIN_LOG_INFO,msg);return;
    }
    tv_release(&tv);
}
#undef WIN
