// Exercise capacity and ownership without private assets or a real host.
#include "mgv.c"
#include <assert.h>

static uintptr_t key(unsigned i) {return 65536u+8u*i;}
static bool copy_bytes(uintptr_t addr,uint8_t *dst,size_t n) {
    memcpy(dst,(void *)addr,n);return true;
}
static void check_source(void) {
    static uint8_t bytes[65539];
    static const pengvin_host_api_t api={.memory={.read=copy_bytes}};
    host=&api;
    for(unsigned i=0;i<sizeof bytes;i++) bytes[i]=(uint8_t)(i*19+i/143);
    Entry only={.key=finish_id(update_id(GOLD^2048,bytes,2048)),.channels=1,
                .rate_or_block=48000,.samples=1,.bytes=3};
    lib.rows=&only;lib.count=1;lib.packs[0].size=3;
    Track t={0};
    Identity id={.data=(uintptr_t)bytes,.channels=1,.length=sizeof bytes};
    assert(audio_id(id.data,id.length)==finish_id(update_id(GOLD^sizeof bytes,bytes,sizeof bytes)));
    assert(resolve(&t,id,0)==&only);
    lib.rows=NULL;lib.count=0;host=NULL;
}
int main(void) {
    check_source();
    for(int i=0;i<N;i++) append_idle(tracks+i);
    init_streams();
    Track *held[DECODERS];
    for(int i=0;i<DECODERS;i++) {
        held[i]=claim(key(i));
        assert(held[i] && !claim(key(i)) && bind_stream(held[i]));
        assert(held[i]->stream==streams+i);
    }
    Track *extra=claim(key(DECODERS));assert(extra && !bind_stream(extra));
    unclaim(held[1]);
    assert(bind_stream(extra) && extra->stream==streams+1 && !held[1]->stream);
    assert(steals==1 && free_count==0 && !hot && !cold);
    unclaim(extra);
    for(int i=2;i<DECODERS;i++) unclaim(held[i]);
    // Force collisions and wrap the whole idle list. Never evict a busy user.
    for(int i=DECODERS+1;i<3*N;i++) {
        Track *t=claim(key(i));assert(t && t!=held[0] && !t->stream);
        assert(!t->play.id.data && !t->published.rendered);
        t->play.id.data=key(i);unclaim(t);
    }
    assert(evictions==2*N && held[0]->stream==streams && !claim(key(0)));
    assert(free_count==DECODERS-1 && !hot && !cold);
    bool seen[DECODERS]={true};
    for(unsigned i=0;i<free_count;i++) {
        unsigned slot=unused[i]-streams;
        assert(slot<DECODERS && !seen[slot]);seen[slot]=true;
    }
    for(int i=2*N+1;i<3*N;i++) {
        Track *t=claim(key(i));assert(t && t->play.id.data==key(i));unclaim(t);
    }
    assert(evictions==2*N);
    unclaim(held[0]);
    unsigned n=0;
    for(Track *t=oldest;t;t=t->newer) {assert(!t->busy);assert(++n<=N);}
    assert(n==N && newest==held[0]);
    // Scan one over capacity, then jump forward and reclaim the stale end.
    for(unsigned tick=1;tick<=20;tick++) {
        for(int i=0;i<=DECODERS;i++) {
            Track *t=claim(key(i));assert(t);
            t->play.tick=tick;t->play.rendered=true;
            if(!t->stream) assert(bind_stream(t));
            unclaim(t);
        }
        unsigned count=0;
        Track *prev=NULL;
        for(Track *t=cold;t;t=t->next_pcm) {
            assert(!t->busy && t->stream && t->prev_pcm==prev);
            prev=t;assert(++count<=DECODERS);
        }
        assert(count==DECODERS && prev==hot && !free_count);
    }
    assert(steals==21);
    Track *stale=cold,*fresh=claim(key(DECODERS+1));
    fresh->play.tick=30;
    assert(bind_stream(fresh) && !stale->stream);
    unclaim(fresh);
    puts("Cache: decoder saturation, busy owner protection, collisions and idle LRU wrap checked");
}
