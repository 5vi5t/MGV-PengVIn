// Exercise capacity and ownership without private assets or a real host.
#include "mgv.c"
#include <assert.h>

static uintptr_t key(unsigned i) {return 65536u+8u*i;}
static bool copy_bytes(uintptr_t addr,uint8_t *dst,size_t n) {
    memcpy(dst,(void *)addr,n);return true;
}
static void check_source(void) {
    static uint8_t bytes[140003];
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
static void check_long_seeks(void) {
    // 1. Long voice entry (>17,000 packets > old 16384 budget) + >1024 span.
    char tmp[]="/tmp/mgv_long_XXXXXX";
    int fd=mkstemp(tmp);assert(fd>=0);unlink(tmp);
    static const uint8_t pkt1[]={3,0,0xf8,0xff,0xfe};
    static const uint8_t pkt4[]={7,0,0xfc,2,0xff,0xfe,0xfc,0xff,0xfe};
    const unsigned n1=17000,n4=2200;
    uint8_t chunk1[sizeof pkt1*100];
    for(int i=0;i<100;i++) memcpy(chunk1+sizeof pkt1*i,pkt1,sizeof pkt1);
    for(unsigned i=0;i<n1/100;i++) assert(write(fd,chunk1,sizeof chunk1)==sizeof chunk1);
    uint64_t tv_off=(uint64_t)lseek(fd,0,SEEK_CUR);
    uint8_t chunk4[sizeof pkt4*100];
    for(int i=0;i<100;i++) memcpy(chunk4+sizeof pkt4*i,pkt4,sizeof pkt4);
    for(unsigned i=0;i<n4/100;i++) assert(write(fd,chunk4,sizeof chunk4)==sizeof chunk4);
    uint64_t sz=(uint64_t)lseek(fd,0,SEEK_CUR);

    Library l={0};
    for(int p=0;p<PACKS;p++) l.packs[p].fd=-1;
    l.packs[0].fd=fd;l.packs[0].size=sz;
    Entry e={.key=1,.offset=0,.bytes=n1*(uint32_t)sizeof pkt1,.samples=n1*960-312,.rate_or_block=48000,
             .skip=312,.channels=1,.flags=0x80,.pack=0};
    Stream s={0};assert(allocate_stream(&s));
    assert(prepare(&s,&l,&e,0,1500)); // >1024 high-rate span
    uint32_t far=16600u*960u;
    assert(prepare(&s,&l,&e,far,far+255)); // beyond old 16384 packet budget
    free(s.opus);

    // 2. Long TV clip without seek table (>2048 packets) skips packets cleanly + warm same-second advance.
    TvClip clip={.audio={.key=2,.offset=tv_off,.bytes=n4*(uint32_t)sizeof pkt4,.samples=n4*960-312,.skip=312},.fd=fd};
    TvDecoder *d=calloc(1,sizeof *d);assert(d);
    assert(tv_render(d,&clip,2100u*960u,256,0.f,1.f));
    assert(tv_render(d,&clip,2100u*960u+512,256,0.f,1.f)); // warm forward advance without seek
    free(d->s.opus);free(d);
    close(fd);
}
int main(void) {
    check_source();
    check_long_seeks();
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
    // Concurrent tick ahead on cold (cold->tick == fresh->tick + 1) must still
    // treat cold as fresh (steal hot, not cold).
    cold->published.tick=40;cold->published.rendered=true;
    Track *warm_cold=cold,*victim_hot=hot,*curr=claim(key(DECODERS+2));
    curr->play.tick=39;
    assert(bind_stream(curr) && warm_cold->stream && !victim_hot->stream);
    unclaim(curr);
    puts("Cache: decoder saturation, busy owner protection, signed age, long seeks and idle LRU wrap checked");
}
