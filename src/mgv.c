#define _GNU_SOURCE
#include "pengvin_mod.h"
#include "profile.h"
#include "voice.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <limits.h>
#include <math.h>

// Only the title build described in PengVIn contract/benchmark-geometry.md.
enum { VT=0x65f4e20, GETTER=0x43a91f0, POOL=0xa923120, AUDIO=0xa924088, N=2048, DECODERS=256 };
static const uint8_t getter[]={0x0f,0xb7,0x81,0xaa,0,0,0,0xc3};
static const pengvin_host_api_t *host;
static Library lib;
static pthread_rwlock_t life=PTHREAD_RWLOCK_INITIALIZER;
static pthread_mutex_t cache=PTHREAD_MUTEX_INITIALIZER;
static _Atomic float gain_en=0, gain_ru=1.5f;
static _Atomic uint64_t hits,mixes,errors,lookups;
// Staged slot is a Win64 virtual method, NOT a SysV PengVIn hook callback.
typedef uint32_t (__attribute__((ms_abi)) *Getter)(uintptr_t);
static uint32_t __attribute__((ms_abi)) wave_get(uintptr_t player);
static Getter original_get;
enum { SLOT=VT+27*8, DEFAULT_SLOTS=4096, SLOT_BYTES=256*sizeof(float) };
static _Atomic uintptr_t checked_buffer, failed_buffer;
static _Atomic unsigned pool_word;
static _Atomic uint64_t calls, busy, bad_player, inactive, bad_channels, bad_source,
    other_codec, zero_cursor, bad_data, bad_pool, fallback, bad_slot, bad_rate,
    eligible, read_errors, write_errors, span_fail;
static _Atomic uint64_t prev_links,handoffs,ambiguous;
#define INC(x) atomic_fetch_add_explicit(&(x),1,memory_order_relaxed)
#define LD(x) atomic_load_explicit(&(x),memory_order_relaxed)
static bool ready;

typedef struct {
    uintptr_t data;
    uint64_t prefix;
    uint32_t length, origin, total, channels;
} Identity;
typedef struct {
    Identity id;
    uint32_t cursor,tick,origin;
    float frac;
    const Entry *entry,*queued;
    bool pending_handoff, inherited, rendered, detached;
} Playback;
typedef struct Track {
    struct Track *older,*newer,*next;
    uintptr_t player;
    struct Track *prev_pcm,*next_pcm;
    bool busy;
    Playback play;
    Playback published; // Last completed block; only accessed under cache.
    Stream *stream;
} Track;
static Track tracks[N];
static Track *bucket[N],*oldest,*newest;
static Stream streams[DECODERS];
static Track *cold,*hot; // idle decoder owners, oldest to newest
static Stream *unused[DECODERS];
static unsigned free_count;
static uint64_t donors[N/64];
static _Atomic uint64_t evictions,bindings,steals,restarts;
static _Thread_local uint8_t scratch[65536];

static void logmsg(unsigned level,const char *s) {
    host->log(host->ctx,level,(pengvin_utf8_t){(const uint8_t*)s,strlen(s)});
}
static void tv_stats(void);
static void stats(void) {
    tv_stats();
    profile_stats(logmsg,PENGVIN_LOG_INFO);
    // Snapshot on the frame thread only, never format strings in the audio path.
    uintptr_t slot=0;
    bool active=host->memory.read(host->title_base+SLOT,(uint8_t*)&slot,sizeof slot) &&
                slot==(uintptr_t)wave_get;
    char s[640];
    snprintf(s,sizeof s,"MGV 0.3.3: vt27=%s calls=%lu eligible=%lu pool_word=%u fallback=%lu span_fail=%lu gain_en=%.2f gain_ru=%.2f",
        active?"active":"missing",calls,eligible,pool_word,fallback,span_fail,(double)gain_en,(double)gain_ru);
    logmsg(active?PENGVIN_LOG_INFO:PENGVIN_LOG_WARN,s);
    snprintf(s,sizeof s,"MGV skips: player=%lu inactive=%lu channels=%lu source=%lu codec=%lu cursor=%lu data=%lu pool=%lu slot=%lu rate=%lu busy=%lu read_errors=%lu write_errors=%lu",
        bad_player,inactive,bad_channels,bad_source,other_codec,zero_cursor,bad_data,bad_pool,
        bad_slot,bad_rate,busy,read_errors,write_errors);
    logmsg(PENGVIN_LOG_INFO,s);
    snprintf(s,sizeof s,"MGV: lookups=%lu matches=%lu mixed_blocks=%lu stream_errors=%lu",
        atomic_load(&lookups),atomic_load(&hits),atomic_load(&mixes),atomic_load(&errors));
    logmsg(PENGVIN_LOG_INFO,s);
    snprintf(s,sizeof s,"MGV cache: evictions=%lu bindings=%lu steals=%lu restarts=%lu",
             evictions,bindings,steals,restarts);
    logmsg(PENGVIN_LOG_INFO,s);
    snprintf(s,sizeof s,"MGV continuity: prev_links=%lu handoffs=%lu ambiguous=%lu",
             prev_links,handoffs,ambiguous);
    logmsg(PENGVIN_LOG_INFO,s);
}
static bool read_at(uintptr_t addr,void *dst,size_t n) {
    PROFILE_ADD(host_reads,1);
    return addr>=65536 && addr<=INTPTR_MAX-n && host->memory.read(addr,dst,n);
}
#define READ(a,v) read_at((a),&(v),sizeof(v))
#define FIELD(name,type) static type name(const uint8_t *p){type v; memcpy(&v,p,sizeof v); return v;}
FIELD(u16,uint16_t)
FIELD(u32,uint32_t)
FIELD(ptr,uintptr_t)
FIELD(f32,float)

#include "tv.h"

// Keep cheap identities (including misses) separate from expensive Opus rings.
// A busy track is still indexed, but never on the idle LRU or loaned out.
static unsigned bin(uintptr_t player) {return finish_id(player)%N;}
// Both lists and the free stack are protected by cache. A busy player is
// absent from both lists, including during read/decode and donor transfer.
static void init_streams(void) {
    cold=hot=NULL;
    free_count=DECODERS;
    for(int i=0;i<DECODERS;i++) unused[DECODERS-1-i]=streams+i;
}
static void unlink_pcm(Track *t) {
    if(t->prev_pcm) t->prev_pcm->next_pcm=t->next_pcm; else cold=t->next_pcm;
    if(t->next_pcm) t->next_pcm->prev_pcm=t->prev_pcm; else hot=t->prev_pcm;
    t->prev_pcm=t->next_pcm=NULL;
}
static void drop_pcm(Track *t) {
    if(!t->stream) return;
    unlink_pcm(t);
    unused[free_count++]=t->stream;
    t->stream=NULL;
}
static void append_idle(Track *t) {
    if(t->stream) {
        t->prev_pcm=hot;t->next_pcm=NULL;
        if(hot) hot->next_pcm=t; else cold=t;
        hot=t;
    }
    t->older=newest;t->newer=NULL;
    if(newest) newest->newer=t; else oldest=t;
    newest=t;
}
static void publish(Track *t,Playback p) {
    t->published=p;
    unsigned i=(unsigned)(t-tracks);
    uint64_t bit=UINT64_C(1)<<(i%64);
    bool donor=p.rendered && p.entry && p.entry->channels==2;
    if(donor) {
        if(!(donors[i/64]&bit)) donors[i/64]|=bit;
    } else if(donors[i/64]&bit) {
        donors[i/64]&=~bit;
    }
}
static Track *claim(uintptr_t player) {
    pthread_mutex_lock(&cache);
    Track **head=bucket+bin(player), *t=*head;
    while(t && t->player!=player) t=t->next;
    if(!t && oldest) {
        t=oldest;
        if(t->player) {
            Track **slot=bucket+bin(t->player);
            while(*slot!=t) slot=&(*slot)->next;
            *slot=t->next;
            INC(evictions);
        }
        drop_pcm(t);
        t->play=(Playback){0};publish(t,t->play);
        t->player=player;t->next=*head;*head=t;
    }
    if(t && !t->busy) {
        if(t->older) t->older->newer=t->newer; else oldest=t->newer;
        if(t->newer) t->newer->older=t->older; else newest=t->older;
        if(t->stream) unlink_pcm(t);
        t->busy=true;
    } else t=NULL;
    pthread_mutex_unlock(&cache);
    return t;
}
static void unclaim_unchanged(Track *t) {
    pthread_mutex_lock(&cache);
    t->busy=false;append_idle(t);
    pthread_mutex_unlock(&cache);
}
static void unclaim(Track *t) {
    pthread_mutex_lock(&cache);
    publish(t,t->play);
    t->busy=false;append_idle(t);
    pthread_mutex_unlock(&cache);
}
// Called only for a block that actually needs PCM, not on a cache miss.
static bool bind_stream(Track *t) {
    pthread_mutex_lock(&cache);
    if(!free_count && cold) {
        // LRU is pathological on cyclic scans of capacity+1 players: the
        // next player always loses its decoder. Recycle the just-used end
        // when even the oldest is current. Prefer stale owners otherwise.
        int32_t age=(int32_t)(t->play.tick-cold->published.tick);
        drop_pcm(age<=1 && cold->published.rendered ? hot : cold);
        INC(steals);
    }
    if(free_count) {
        t->stream=unused[--free_count];
        t->stream->entry=NULL;
        INC(bindings);
    }
    pthread_mutex_unlock(&cache);
    return t->stream!=NULL;
}
static uint64_t hash_source(uintptr_t addr,uint32_t length) {
    uint64_t h=GOLD^length;
    // Keep the first 2048 bytes for resolve's fallback, even across chunks.
    unsigned keep=0;
    while(length) {
        unsigned cap=sizeof scratch-keep, n=length>cap?cap:length;
        if(!read_at(addr,scratch+keep,n)) {INC(read_errors);return 0;}
        h=update_id(h,scratch+keep,n); addr+=n; length-=n;
        keep=2048;
    }
    return finish_id(h);
}
static uint64_t audio_id(uintptr_t addr,uint32_t length) {
    uint64_t start=stamp();
    uint64_t k=hash_source(addr,length);
    PROFILE_ADD(source_bytes,length);
    elapsed(HASH,start);
    return k;
}
static bool same(Identity a,Identity b) {
    return a.data==b.data && a.prefix==b.prefix && a.origin==b.origin && a.length==b.length &&
        a.channels==b.channels && a.total==b.total;
}
static uint32_t origin(const Entry *e,Identity id) {
    return e->flags&2 ? e->rate_or_block*960u : id.origin;
}
static bool fits(const Entry *e,unsigned ch) {
    return available(&lib,e) && (ch==2 ? e->channels==4 : e->channels!=4);
}
// Block IDs for long recordings can name a neighbouring segment. Only walk
// an indexed link if its time window actually covers the requested position.
static const Entry *linked_entry(uint64_t key,uint64_t tag,Identity id,uint32_t pos) {
    for(int n=0;n<3;n++) {
        key=finish_id(key^tag);
        const Entry *p=lookup(&lib,key);
        if(!fits(p,id.channels) || !(p->flags&2)) continue;
        uint32_t base=origin(p,id);
        if(pos>=base && pos-base<p->samples) return p;
    }
    return NULL;
}
static const Entry *neighbour(const Entry *e,Identity id,uint32_t pos) {
    if(!e || !(e->flags&2)) return NULL;
    return linked_entry(e->key,pos<origin(e,id)?PREV_ID:NEXT_ID,id,pos);
}
// MGV 2.01: a player may already expose a later, unindexed source buffer.
// A two-stem clip is one game channel, not the four-channel radio layout.
static bool candidate(const Playback *p,Identity id,uint32_t from,uint32_t cursor,uint32_t tick) {
    const Entry *e=p->entry;
    if(!p->rendered || !e || e->channels!=2 || e->flags!=0x82 || p->id.total!=id.total ||
       from<p->origin || (uint64_t)from+2400>=(uint64_t)p->origin+e->samples) return false;
    if(tick==p->tick) return cursor>p->cursor && (uint64_t)from+32>=p->cursor;
    return tick-p->tick<=16 && (uint64_t)from+4096>=p->cursor &&
           from<=(uint64_t)p->cursor+240000;
}
static bool tight_candidate(const Playback *p,uint32_t from,uint32_t tick) {
    if(tick-p->tick>2) return false;
    int64_t diff=(int64_t)from-(int64_t)p->cursor;
    return diff>=-32 && diff<=32;
}
static const Entry *handoff(Track *t,Identity id,uint32_t from,uint32_t cursor,uint32_t tick) {
    if(!id.total || from>=id.total || from>=id.origin) return NULL;
    Track *donor=NULL,*tight=NULL;
    unsigned matched_cnt=0,tight_cnt=0,near_cnt=0;
    pthread_mutex_lock(&cache);
    // Self-continuation on the exact same WavePlayer is never ambiguous with
    // other simultaneous speakers sharing the same cutscene duration.
    if(candidate(&t->published,id,from,cursor,tick)) {
        donor=t;
    } else {
        for(unsigned w=0;w<N/64;w++) for(uint64_t bits=donors[w];bits;bits&=bits-1) {
            Track *q=tracks+64*w+__builtin_ctzll(bits);
            if(q==t || !candidate(&q->published,id,from,cursor,tick)) continue;
            // Never race another decoder or pick a stale donor while the real one is busy.
            if(q->busy) {
                INC(busy);
                pthread_mutex_unlock(&cache);
                return NULL;
            }
            matched_cnt++;
            donor=q;
            if(tight_candidate(&q->published,from,tick)) {
                tight_cnt++;
                tight=q;
            }
            int64_t diff=(int64_t)from-(int64_t)q->published.cursor;
            if(diff>=-4096 && diff<=4096 && tick-q->published.tick<=4) near_cnt++;
        }
        if(matched_cnt>1) {
            if(tight_cnt==1 && near_cnt==1) donor=tight;
            else {
                INC(ambiguous);
                pthread_mutex_unlock(&cache);
                return NULL;
            }
        }
    }
    const Entry *e=NULL;
    if(donor) {
        e=donor->published.entry;
        if(donor!=t) {
            // Transfer the warm ring and decoder in O(1); no audio I/O under cache.
            if(donor->stream) {
                Stream *spare=t->stream;
                t->stream=donor->stream;
                unlink_pcm(donor);
                donor->stream=NULL;
                if(spare) unused[free_count++]=spare;
            }
            // Keep the duplicate-getter guard, not a second active decoder.
            donor->play=(Playback){.id=donor->published.id,.cursor=donor->published.cursor,
                                   .detached=true};
            publish(donor,(Playback){0});
        }
        INC(handoffs);
    }
    pthread_mutex_unlock(&cache);
    return e;
}
static const Entry *resolve(Track *t,Identity id,uint32_t start) {
    t->play.pending_handoff=false;
    INC(lookups);
    uint64_t k=audio_id(id.data,id.length);
    if(!k) return NULL;
    const Entry *e=lookup(&lib,k);
    if(!e && id.origin) {
        e=linked_entry(k,PREV_ID,id,start);
        if(e) INC(prev_links);
        else if(id.channels==1) {
            t->play.pending_handoff=true;
            return NULL;
        }
    }
    if(!fits(e,id.channels) && id.length>2048 && !id.origin && id.channels==1) {
        k=finish_id(update_id(GOLD^2048,scratch,2048));
        e=k?lookup(&lib,k):NULL;
        if(e && e->channels!=1) return NULL;
    }
    if(!fits(e,id.channels)) return NULL;
    if(start<origin(e,id) || start-origin(e,id)>=e->samples) {
        const Entry *p=neighbour(e,id,start);
        if(p) e=p;
    }
    INC(hits); return e;
}
static float clip(float x) {return x>1.f?1.f:x< -1.f?-1.f:(x==x?x:0.f);}
static inline float interp(const Stream *s,unsigned ch,uint32_t i,float f) {
    float a=sample(s,i,ch);
    return f>0 && i+1<s->entry->samples ? a+(sample(s,i+1,ch)-a)*f : a;
}
// Integral unit-rate playback needs neither per-sample position conversion
// nor interpolation. Preserve the reference expression's order and clipping.
static void direct(const Stream *s,float * restrict out,unsigned i,unsigned frames,float en,float ru) {
    unsigned channels=s->entry->channels;
    unsigned at=(i+s->entry->skip)%RING;
    float bg_k=(1.f-en)*(1.f/32768.f),v_k=ru*(1.f/32768.f);
    while(frames) {
        unsigned n=frames<RING-at?frames:RING-at;
        const int16_t * restrict src=s->pcm+at*channels;
        if(channels==2) {
            for(unsigned j=0;j<n;j++)
                out[j]=clip(out[j]*en+(float)src[2*j]*bg_k+(float)src[2*j+1]*v_k);
        } else {
            for(unsigned j=0;j<n;j++)
                out[j]=clip(out[j]*en+0.f*(1.f-en)+(float)src[j]*v_k);
        }
        frames-=n;out+=n;at=0;
    }
}
static void direct_stereo(const Stream *s,float * restrict out0,float * restrict out1,
                          unsigned i,unsigned frames,float en,float ru) {
    unsigned at=(i+s->entry->skip)%RING;
    float bg_k=(1.f-en)*(1.f/32768.f),v_k=ru*(1.f/32768.f);
    while(frames) {
        unsigned n=frames<RING-at?frames:RING-at;
        const int16_t * restrict src=s->pcm+at*4;
        for(unsigned j=0;j<n;j++) {
            out0[j]=clip(out0[j]*en+(float)src[4*j]*bg_k+(float)src[4*j+2]*v_k);
            out1[j]=clip(out1[j]*en+(float)src[4*j+1]*bg_k+(float)src[4*j+3]*v_k);
        }
        frames-=n;out0+=n;out1+=n;at=0;
    }
}
static void mix_span(const Stream *s,const Entry *e,unsigned out_ch,float pcm[2][256],
                     unsigned offset,unsigned a,unsigned b,double start,float rate,float en,float ru) {
    if(e->pack==2) ru*=1.15f;
    uint32_t first=(uint32_t)(start+a*rate);
    if(out_ch==1 && rate==1 && start+a==first) {
        direct(s,pcm[0]+offset+a,first,b-a,en,ru);
    } else if(out_ch==2 && e->channels==4 && rate==1 && start+a==first) {
        direct_stereo(s,pcm[0]+offset+a,pcm[1]+offset+a,first,b-a,en,ru);
    } else {
        unsigned ech=e->channels,skip=e->skip,samples=e->samples;
        const int16_t * restrict ring=s->pcm;
        for(unsigned j=a;j<b;j++) {
            double at=start+j*rate;
            uint32_t i=(uint32_t)at;
            float f=(float)(at-i);
            unsigned idx0=((i+skip)%RING)*ech;
            bool has_next=f>0 && i+1<samples;
            unsigned idx1=has_next?((i+1+skip)%RING)*ech:idx0;
            for(unsigned c=0;c<out_ch;c++) {
                float bg=0;
                if(ech!=1) {
                    float a0=ring[idx0+c]*(1.f/32768.f);
                    bg=has_next?a0+(ring[idx1+c]*(1.f/32768.f)-a0)*f:a0;
                }
                unsigned speech=ech==1?0:c+out_ch;
                float v0=ring[idx0+speech]*(1.f/32768.f);
                float v=has_next?v0+(ring[idx1+speech]*(1.f/32768.f)-v0)*f:v0;
                float *x=&pcm[c][j+offset];
                *x=clip(*x*en+bg*(1-en)+v*ru);
            }
        }
    }
}
static bool load_span(Track *t,const Entry *e,uint32_t first,uint32_t last) {
    if(!t->stream && !bind_stream(t)) {INC(busy);return false;}
    if(t->stream->entry!=e || first+e->skip<t->stream->begin ||
       (uint64_t)first+e->skip+RING<t->stream->end) INC(restarts);
    uint64_t begin=stamp();
    bool ok=prepare(t->stream,&lib,e,first,last);
    elapsed(PREP,begin);
    return ok;
}
static void mix(Track *t,Identity id,uint32_t cursor,uint32_t tick,float rate,float frac,
                bool tail,const uintptr_t slots[2]) {
    Playback *p=&t->play;
    bool match=same(id,p->id);
    if(match && cursor==p->cursor) {PROFILE_ADD(duplicates,1);return;} // same getter queried more than once
    // Cursor distances are source frames, not 48 kHz output slots. Only a
    // measured advance on the same stream can use continuity, never a reused player.
    uint32_t span=(uint32_t)(rate*256+.5f);
    if(!span) span=1;
    uint32_t max=(uint32_t)(rate*256)+2;
    bool same_stream=match || (p->id.data && id.channels==p->id.channels &&
        id.total==p->id.total && id.origin>0 && id.origin>=p->id.origin);
    bool continuous=same_stream && !p->detached && p->id.data && cursor>p->cursor &&
        cursor-p->cursor<=max+2 && tick-p->tick<=2;
    uint32_t from=continuous?p->cursor:id.origin;
    bool estimated=from>=cursor || (continuous ? cursor-from>max : cursor-from>=span);
    if(estimated) from=cursor>span?cursor-span:0;
    unsigned delta=cursor-from;
    unsigned count=256, offset=0;
    float phase=!estimated && continuous && p->frac>=0 && p->frac<2?p->frac:0;
    if(!estimated && (!continuous || (rate==1 && delta<256) || (float)delta+2.f<rate*256.f)) {
        count=(unsigned)(delta/rate+.5f);
        if(!count) count=1;
        if(count>256) count=256;
        if(!continuous || tail) offset=256-count;
    }
    if(!estimated && fabsf(rate*count+phase-delta)>2) {phase=0;rate=(float)delta/count;}
    // A guessed continuation is not a permanent association with this ID.
    bool expired=p->inherited && (!continuous && !candidate(p,id,from,cursor,tick));
    if(!match || p->detached || cursor<p->cursor || expired) {
        bool was_detached=p->detached;
        p->detached=false;
        // A streamed mono line may span several consecutive source blocks.
        bool follow=!was_detached && p->entry && p->entry->channels==1 && id.channels==1 &&
            id.total && id.total==p->id.total && id.origin>p->id.origin &&
            cursor>p->cursor && tick-p->tick<=16 &&
            from>=p->origin && from-p->origin<p->entry->samples && from<id.total;
        if(!follow) {
            // An already-unvoiced player continuing its own multi-chunk stream
            // (e.g. cutscene SFX/music) must not hijack another speaker's voice.
            bool unvoiced_same=same_stream && !was_detached && cursor>p->cursor &&
                !p->entry && !p->pending_handoff && !p->queued;
            const Entry *prev_e=p->entry;
            uint32_t prev_origin=p->origin;
            bool prev_inherited=p->inherited;
            p->inherited=false;
            p->queued=NULL;
            const Entry *found=resolve(t,id,from);
            if(unvoiced_same) p->pending_handoff=false;
            if(found && from<origin(found,id)) {
                // Read-ahead hit a future segment; keep an active covering entry
                // (or allow handoff) until cursor reaches the queued segment.
                if(same_stream && !was_detached && prev_e &&
                   from>=prev_origin && from-prev_origin<prev_e->samples) {
                    p->entry=prev_e; p->origin=prev_origin; p->inherited=prev_inherited;
                    p->queued=found;
                } else {
                    p->entry=found; p->origin=origin(found,id);
                    if(id.channels==1 && id.origin && !unvoiced_same && cursor<=p->origin) {
                        p->queued=found; p->entry=NULL; p->pending_handoff=true;
                    }
                }
            } else {
                p->entry=found;
                if(p->entry) p->origin=origin(p->entry,id);
            }
        }
        p->id=id;
    }
    // The index miss is stable, but a donor may finish later in this tick.
    // Retry only the bounded donor scan, never rehash the same buffer.
    if(p->pending_handoff) {
        p->entry=handoff(t,id,from,cursor,tick);
        if(p->entry) {
            p->pending_handoff=false;
            p->inherited=true;
            p->origin=origin(p->entry,id);
        }
    }
    p->rendered=false;
    p->cursor=cursor;p->tick=tick;p->frac=frac;
    if(!p->entry && p->queued && cursor>origin(p->queued,id)) {
        p->entry=p->queued; p->origin=origin(p->queued,id);
        p->queued=NULL; p->pending_handoff=false; p->inherited=false;
    }
    const Entry *e=p->entry;
    if(!e) return;
    if(from<p->origin || from-p->origin>=e->samples) {
        const Entry *n=neighbour(e,id,from);
        if(!n && p->queued) {
            uint32_t qo=origin(p->queued,id);
            if(from>=qo && from-qo<p->queued->samples) {n=p->queued;p->queued=NULL;}
        }
        if(n) {e=n;p->entry=e;p->origin=origin(e,id);}
        else if(from>=p->origin) return;
    }
    if(cursor<=p->origin) return;
    // Work in relative positions to retain precision for long radio tracks.
    double start=(double)from-p->origin+phase;
    unsigned a=0,b=count;
    while(a<b && start+a*rate<0) a++;
    while(b>a && start+(b-1)*rate>=e->samples) b--;
    if(a>=b) return;
    // Look ahead to the next linked segment when this block reaches or crosses
    // the boundary, so 960-frame segment seams never leak original audio or pop.
    const Entry *next_e=NULL;
    uint32_t next_orig=0;
    double next_start=0;
    unsigned xfade=0,a2=b,b2=b;
    if((e->flags&2) && (b<count || start+count*rate>=e->samples)) {
        double end_pos=(double)from+phase+b*rate;
        if(end_pos>=0 && end_pos<(double)UINT32_MAX) {
            uint32_t ep=(uint32_t)end_pos;
            next_e=neighbour(e,id,ep);
            if(!next_e && p->queued) {
                uint32_t qo=origin(p->queued,id);
                if(ep>=qo && ep-qo<p->queued->samples) next_e=p->queued;
            }
            if(next_e) {
                next_orig=origin(next_e,id);
                next_start=(double)from-next_orig+phase;
                a2=b; b2=count;
                while(a2<b2 && next_start+a2*rate<0) a2++;
                while(b2>a2 && next_start+(b2-1)*rate>=next_e->samples) b2--;
                unsigned max_xf=b-a<32?b-a:32;
                while(xfade<max_xf && next_start+(b-1-xfade)*rate>=0 &&
                      next_start+(b-1-xfade)*rate<next_e->samples) xfade++;
                if(!xfade && a2>=b2) next_e=NULL;
            }
        }
    }
    uint32_t first=(uint32_t)(start+a*rate),last=(uint32_t)(start+(b-1)*rate);
    if(last+1<e->samples) last++;
    if(!load_span(t,e,first,last)) {if(t->stream) {INC(errors);p->entry=NULL;} return;}
    float pcm[2][256], original[256], fade_in[2][32];
    for(unsigned c=0;c<id.channels;c++) if(!READ(slots[c],pcm[c])) {INC(read_errors);return;}
    if(id.channels==2) memcpy(original,pcm[0],sizeof original);
    if(xfade) for(unsigned c=0;c<id.channels;c++)
        memcpy(fade_in[c],&pcm[c][offset+b-xfade],xfade*sizeof(float));
    uint64_t begin=stamp();
    float en=LD(gain_en),ru=LD(gain_ru);
    mix_span(t->stream,e,id.channels,pcm,offset,a,b,start,rate,en,ru);
    elapsed(MIX,begin);
    unsigned write_end=b;
    if(next_e) {
        unsigned ns_a=xfade?b-xfade:a2, ns_b=a2<b2?b2:b;
        uint32_t f2=(uint32_t)(next_start+ns_a*rate), l2=(uint32_t)(next_start+(ns_b-1)*rate);
        if(l2+1<next_e->samples) l2++;
        if(load_span(t,next_e,f2,l2)) {
            if(xfade) {
                float blend[2][256];
                for(unsigned c=0;c<id.channels;c++)
                    memcpy(&blend[c][offset+b-xfade],fade_in[c],xfade*sizeof(float));
                mix_span(t->stream,next_e,id.channels,blend,offset,b-xfade,b,next_start,rate,en,ru);
                for(unsigned k=0;k<xfade;k++) {
                    float w=(float)(k+1)/(float)(xfade+1), iw=1.f-w;
                    unsigned idx=offset+b-xfade+k;
                    for(unsigned c=0;c<id.channels;c++)
                        pcm[c][idx]=clip(pcm[c][idx]*iw+blend[c][idx]*w);
                }
            }
            if(a2<b2) {
                mix_span(t->stream,next_e,id.channels,pcm,offset,a2,b2,next_start,rate,en,ru);
                write_end=b2;
            }
            p->entry=next_e; p->origin=next_orig;
            if(p->queued==next_e) p->queued=NULL;
        }
    }
    for(unsigned c=0;c<id.channels;c++) {
        if(!host->memory.write(slots[c]+4*(offset+a),(const uint8_t*)&pcm[c][offset+a],4*(write_end-a))) {
            INC(write_errors);
            if(c) host->memory.write(slots[0],(const uint8_t*)original,sizeof original);
            return;
        }
    }
    p->rendered=true;
    INC(mixes);
}
// The reference player uses [1024,32768] or a 4096-slot ceiling. The
// first word is not a reliable capacity on every pool. In the latter
// case require readable backing for the entire default span once per
// buffer; each actual PCM transfer is still a guarded host read/write.
static bool outputs(uintptr_t base,const uint8_t *w,unsigned ch,uintptr_t slots[2],uint32_t *tick) {
    uintptr_t pool,ag,buf;
    uint32_t n;
    uint8_t header[48];
    if(!READ(base+POOL,pool) || pool<65536 || pool>(uintptr_t)INTPTR_MAX-48) {INC(bad_pool);return false;}
    if(READ(pool,header)) {n=u32(header);buf=ptr(header+40);}
    else if(!READ(pool,n) || !READ(pool+40,buf)) {INC(bad_pool);return false;}
    if(buf<65536 ||
       buf>(uintptr_t)INTPTR_MAX-32768*SLOT_BYTES || buf%4 ||
       !READ(base+AUDIO,ag) || ag<65536 || ag>(uintptr_t)INTPTR_MAX-0x1550 ||
       !READ(ag+0x1548,*tick)) {INC(bad_pool);return false;}
    atomic_store_explicit(&pool_word,n,memory_order_relaxed);
    bool use_default=n<1024 || n>32768;
    if(use_default) {n=DEFAULT_SLOTS;INC(fallback);}
    for(unsigned i=0;i<ch;i++) {
        unsigned k=u16(w+8+i*2);
        if(k>=n) {INC(bad_slot);return false;}
        slots[i]=buf+SLOT_BYTES*k;
    }
    if(ch==2 && slots[0]==slots[1]) {INC(bad_slot);return false;}
    if(use_default && LD(checked_buffer)!=buf) {
        // Do not probe 4 MiB repeatedly in the audio thread on a bad map.
        if(LD(failed_buffer)==buf) {INC(bad_pool);return false;}
        if(!host->memory.is_readable || !host->memory.is_readable(buf,DEFAULT_SLOTS*SLOT_BYTES)) {
            atomic_store_explicit(&failed_buffer,buf,memory_order_relaxed);
            INC(span_fail);INC(bad_pool);return false;
        }
        atomic_store_explicit(&checked_buffer,buf,memory_order_relaxed);
    }
    return true;
}
static void process(uintptr_t player) {
    uint8_t w[0x118],src[0x58];
    uintptr_t base=host->title_base;
    if(!READ(player,w)) {INC(bad_player);return;}
    // Also allow a copied WavePlayer table, but only if both known slots agree.
    uintptr_t vt=ptr(w),first,method;
    if(vt!=base+VT && (vt%8 || vt>(uintptr_t)INTPTR_MAX-28*8 || !READ(vt,first) ||
       first!=base+0x34eb0 || !READ(vt+27*8,method) || method!=(uintptr_t)wave_get)) {
        INC(bad_player);return;
    }
    if(!(u32(w+0xc0)&~2u) || (u32(w+0x114)&0x1000000)) {INC(inactive);return;}
    unsigned ch=u16(w+0x78);
    if(ch!=1 && ch!=2) {INC(bad_channels);return;}
    uintptr_t source=ptr(w+0x60);
    if(source%8 || !READ(source,src)) {INC(bad_source);return;}
    if(u32(src+8)!=11) {INC(other_codec);return;}
    Identity id={.data=ptr(src+0x18),.length=u32(src+0x34),.origin=u32(src+0x54)/ch,
                 .total=u32(w+0xdc)/ch,.channels=ch};
    uint32_t cursor=u32(w+0xac)/ch;
    if(!cursor) {INC(zero_cursor);return;}
    if(id.length<8 || id.length>0x4000000 || id.data>(uintptr_t)INTPTR_MAX-id.length ||
       !READ(id.data,id.prefix)) {INC(bad_data);return;}
    Track *t=claim(player);
    if(!t) {INC(busy);return;}
    Playback *p=&t->play;
    bool match=same(id,p->id);
    if(match && cursor==p->cursor) {
        PROFILE_ADD(duplicates,1);
        unclaim_unchanged(t);
        return;
    }
    // Known unvoiced miss playing the same buffer forward skips pool/slot reads and rate math.
    if(match && !p->detached && cursor>p->cursor && !p->entry && !p->pending_handoff && !p->queued) {
        p->cursor=cursor;p->frac=f32(w+0xb0);
        INC(eligible);
        unclaim_unchanged(t);
        return;
    }
    uintptr_t slots[2]={0};
    uint32_t tick;
    if(!outputs(base,w,ch,slots,&tick)) {unclaim_unchanged(t);return;}
    unsigned hz=u16(w+0xbc);
    if(hz<8000) hz=u32(src+12);
    if(hz<8000 || hz>96000) hz=48000;
    float f=f32(w+0xb4),g=f32(w+0xb8),rate=hz/48000.f;
    if(f>.05f && f<8 && g>.05f && g<8) rate*=f*g;
    if(rate>4) rate=4;
    if(rate<.01f) {INC(bad_rate);unclaim_unchanged(t);return;}
    INC(eligible);
    mix(t,id,cursor,tick,rate,f32(w+0xb0),w[0x114]!=0,slots);
    unclaim(t);
}
// Preserve the result of the original getter even when mixing is disabled.
// Staged changes stay resident through shutdown; keep original_get valid.
static uint32_t __attribute__((ms_abi)) wave_get(uintptr_t player) {
    INC(calls);
    if(player<65536 || player>(uintptr_t)INTPTR_MAX-0x118 || player%8) {INC(bad_player);return 0;}
    uint32_t result=original_get(player);
    if(pthread_rwlock_tryrdlock(&life)) {INC(busy);return result;}
    if(ready) {
        uint64_t start=stamp();
        process(player);
        elapsed(GET,start);
    }
    pthread_rwlock_unlock(&life);
    return result;
}
static void tick(uintptr_t user,uint32_t frame,double dt,bool player) {
    (void)user;(void)dt;(void)player;
    if(frame%60==0) atomic_store(&failed_buffer,0);
    if(frame%600 || pthread_rwlock_tryrdlock(&life)) return;
    if(ready) stats();
    pthread_rwlock_unlock(&life);
}
static void cleanup(void) {
    ready=false;
    tv_cleanup();
    for(int i=0;i<DECODERS;i++) {
        free(streams[i].opus);streams[i].opus=NULL;streams[i].entry=NULL;
    }
    memset(tracks,0,sizeof tracks);memset(bucket,0,sizeof bucket);
    memset(donors,0,sizeof donors);oldest=newest=NULL;init_streams();
    release(&lib);host=NULL;
}
static void shutdown_mod(uintptr_t user) {
    (void)user;
    pthread_rwlock_wrlock(&life);
    if(ready) {stats();cleanup();}
    pthread_rwlock_unlock(&life);
}
static void volume(uintptr_t ru,uint32_t id,double value) {
    (void)id;
    if(value>=0 && value<=(ru?3:1)) atomic_store(ru?&gain_ru:&gain_en,(float)value);
}
#define LIT PENGVIN_UTF8_LIT
static void settings(void) {
    atomic_store(&gain_en,0);atomic_store(&gain_ru,1.5f);
    const pengvin_config_api_t *c=&host->config;
    if(!c->register_float || !c->get_float) return;
    unsigned en=c->register_float(c->ctx,LIT("gain_en"),LIT("Оригинал"),LIT("Доля оригинальной речи"),0,0,1,.05,volume,0);
    unsigned ru=c->register_float(c->ctx,LIT("gain_ru"),LIT("Русская речь"),LIT("Усиление дорожки MGV"),1.5,0,3,.05,volume,1);
    if(en) volume(0,en,c->get_float(c->ctx,en));
    if(ru) volume(1,ru,c->get_float(c->ctx,ru));
}
static void pack_notice(const char *name,uint64_t size,const char *status) {
    char line[NAME_MAX+128];
    snprintf(line,sizeof line,"MGV: %s bytes=%lu file=%s",status,size,name);
    for(char *c=line;*c;c++) if((unsigned char)*c<32) *c='?';
    logmsg(PENGVIN_LOG_INFO,line);
}
static int directory(pengvin_utf8_t dir,const char *suffix) {
    char path[PATH_MAX];
    if(!dir.len || !dir.data || dir.len>=sizeof path-strlen(suffix) || memchr(dir.data,0,dir.len)) return -1;
    memcpy(path,dir.data,dir.len); strcpy(path+dir.len,suffix);
    return open(path,O_DIRECTORY|O_RDONLY|O_CLOEXEC);
}
static bool locate(pengvin_utf8_t dir,const char *suffix) {
    int fd=directory(dir,suffix);
    if(fd<0) return false;
    bool ok=load(&lib,fd,pack_notice);
    // As in 0.1.1, a patch-only leftover must not hide a complete set in
    // a later directory. A new index need not actually reference pack 0.
    if(ok && lib.packs[0].fd<0 && lib.info[0].rows) {
        logmsg(PENGVIN_LOG_WARN,lib.packs[0].ambiguous ?
            "MGV1: pack=0 ambiguous; skipping directory" :
            "MGV1: pack=0 missing or unmatched; skipping directory");
        release(&lib);ok=false;
    }
    if(ok) tv_load(fd);
    close(fd);
    return ok;
}
static bool init(pengvin_mod_callbacks_t *cb) {
    uintptr_t base=host->title_base,v0,v27;
    uint8_t code[sizeof getter];
    if(host->title_timestamp!=0x6af783d4 || host->title_image_size!=0xb06d000 || !base ||
       base>(uintptr_t)INTPTR_MAX-host->title_image_size || !READ(base+VT,v0) || v0!=base+0x34eb0 ||
       !READ(base+SLOT,v27) || v27!=base+GETTER || !READ(v27,code) || memcmp(code,getter,sizeof code)) {
        logmsg(PENGVIN_LOG_ERROR,"Unsupported title build or WavePlayer layout; original audio retained");return false;
    }
    if(!locate(host->mod_dir,"") && !locate(host->mod_dir,"/mgv_voice") && !locate(host->data_dir,"") &&
       !(host->size>=offsetof(pengvin_host_api_t,session) && locate(host->title_dir,"/mgv_voice"))) {
        logmsg(PENGVIN_LOG_ERROR,"Need MGV1 voices.idx and unambiguous matching .pak/.pack files in one directory; see README");return false;
    }
    uint32_t usable[PACKS],unsupported;
    uint32_t missing=usage_counts(&lib,usable,&unsupported);
    char line[NAME_MAX+128];
    unsigned loaded=0;
    for(int i=0;i<PACKS;i++) if(lib.info[i].rows) {
        const Pack *p=&lib.packs[i];
        if(p->fd>=0) {
            loaded++;
            snprintf(line,sizeof line,"MGV1: pack=%d usable=%u file=%s",i,usable[i],p->name);
            for(char *c=line;*c;c++) if((unsigned char)*c<32) *c='?';
        } else {
            snprintf(line,sizeof line,"MGV1: pack=%d %s",i,p->ambiguous?"ambiguous":"missing or unmatched");
        }
        logmsg(p->fd>=0?PENGVIN_LOG_INFO:PENGVIN_LOG_WARN,line);
    }
    snprintf(line,sizeof line,"MGV1: usable rows base=%u patch_001=%u patch_002=%u unavailable=%u packs=%u detected=%u tv=%u unsupported=%u",
        usable[0],usable[1],usable[2],missing,loaded,lib.detected,lib.tv,unsupported);
    logmsg(missing?PENGVIN_LOG_WARN:PENGVIN_LOG_INFO,line);
    if(missing==lib.count) {cleanup();return false;}
    init_streams();
    for(int i=0;i<N;i++) append_idle(tracks+i);
    for(int i=0;i<DECODERS;i++) if(!allocate_stream(streams+i)) {cleanup();return false;}
    evictions=bindings=steals=restarts=0;
    settings();
    original_get=(Getter)v27;
    uintptr_t hook=(uintptr_t)wave_get;
    if(!host->hooks.stage_patch(host->hooks.ctx,base+SLOT,(const uint8_t*)&v27,
                                (const uint8_t*)&hook,sizeof hook)) {
        logmsg(PENGVIN_LOG_ERROR,"WavePlayer vt[27] patch refused");cleanup();return false;
    }
    calls=busy=bad_player=inactive=bad_channels=bad_source=other_codec=zero_cursor=0;
    bad_data=bad_pool=fallback=bad_slot=bad_rate=eligible=read_errors=write_errors=0;
    checked_buffer=failed_buffer=0;span_fail=0;pool_word=0;
    // A standalone TV pack can stay in the game folder even if voices.idx
    // was linked into the mod folder. Never combine competing TV sets.
    if(!tv.count && host->size>=offsetof(pengvin_host_api_t,session)) {
        int fd=directory(host->title_dir,"/mgv_voice");
        if(fd>=0) {tv_load(fd);close(fd);}
    }
    tv_stage();
    prev_links=handoffs=ambiguous=0;
    hits=mixes=errors=lookups=0;
    profile_init();
    cb->shutdown=shutdown_mod;cb->tick=tick;ready=true;
    logmsg(PENGVIN_LOG_INFO,"MGV 0.3.3: WavePlayer vt[27] staged; Opus 1/2/4 channels");return true;
}
__attribute__((visibility("default")))
bool pengvin_mod_entry(const pengvin_host_api_t *h,pengvin_mod_callbacks_t *cb) {
    if(!h || !cb || h->abi_version!=PENGVIN_MOD_ABI_VERSION || h->size<offsetof(pengvin_host_api_t,actions_ext) ||
       cb->size<sizeof *cb || !h->log || !h->memory.read || !h->memory.write || !h->hooks.stage_patch) return false;
    pthread_rwlock_wrlock(&life);
    bool ok=false;
    if(!ready) {host=h;ok=init(cb);if(!ok) host=NULL;}
    pthread_rwlock_unlock(&life);return ok;
}
