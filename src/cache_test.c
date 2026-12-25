// Exercise capacity and ownership without private assets or a real host.
#include "mgv.c"
#include <assert.h>

static uintptr_t key(unsigned i) {return 65536u+8u*i;}
int main(void) {
    for(int i=0;i<N;i++) append_idle(tracks+i);
    Track *held[DECODERS];
    for(int i=0;i<DECODERS;i++) {
        held[i]=claim(key(i));
        assert(held[i] && !claim(key(i)) && bind_stream(held[i]));
        assert(held[i]->stream==streams+i);
    }
    Track *extra=claim(key(DECODERS));assert(extra && !bind_stream(extra));
    unclaim(held[1]);
    assert(bind_stream(extra) && extra->stream==streams+1 && !held[1]->stream);
    assert(steals==1 && owners[1]==extra);
    unclaim(extra);
    for(int i=2;i<DECODERS;i++) unclaim(held[i]);
    // Force collisions and wrap the whole idle list. Never evict a busy user.
    for(int i=DECODERS+1;i<3*N;i++) {
        Track *t=claim(key(i));assert(t && t!=held[0] && !t->stream);
        assert(!t->play.id.data && !t->published.rendered);
        t->play.id.data=key(i);unclaim(t);
    }
    assert(evictions==2*N && owners[0]==held[0] && !claim(key(0)));
    for(int i=1;i<DECODERS;i++) assert(!owners[i]);
    for(int i=2*N+1;i<3*N;i++) {
        Track *t=claim(key(i));assert(t && t->play.id.data==key(i));unclaim(t);
    }
    assert(evictions==2*N);
    unclaim(held[0]);
    unsigned n=0;
    for(Track *t=oldest;t;t=t->newer) {assert(!t->busy);assert(++n<=N);}
    assert(n==N && newest==held[0]);
    puts("Cache: decoder saturation, busy owner protection, collisions and idle LRU wrap checked");
}
