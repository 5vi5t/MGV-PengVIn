#define _GNU_SOURCE
#include <stdlib.h>
static int deny;
static void *test_malloc(size_t n) {return deny?NULL:malloc(n);}
#define malloc test_malloc
#include "voice.h"
#undef malloc
#include <assert.h>

static void counts(const Library *l) {
    uint32_t usable[PACKS],unsupported,expected[PACKS]={0},bad=0,miss=0;
    for(uint32_t i=0;i<l->count;i++) {
        const Entry *e=l->rows+i;
        if(available(l,e)) expected[e->pack]++; else miss++;
        if(!supported(e)) bad++;
    }
    assert(usage_counts(l,usable,&unsupported)==miss && unsupported==bad);
    assert(!memcmp(expected,usable,sizeof expected));
}
static void edges(void) {
    for(int pass=0;pass<4;pass++) {
        Library l={.count=pass==0?4:PREFIXES};
        l.rows=calloc(l.count,sizeof *l.rows);assert(l.rows);
        for(int p=0;p<PACKS;p++) l.packs[p].fd=-1;
        for(uint32_t i=0;i<l.count;i++) {
            l.rows[i]=(Entry){.key=2*i,.bytes=3,.samples=1,.channels=1,.rate_or_block=48000};
        }
        l.rows[1].reserved=1;
        l.rows[2].pack=255;
        l.rows[l.count-1].key=UINT64_MAX;
        Probes probes[PACKS]={0};
        deny=pass==2;
        if(pass==3) {
            l.rows[2].key=l.rows[1].key;
            assert(!inspect_index(&l,probes));release(&l);continue;
        }
        assert(inspect_index(&l,probes));deny=0;
        assert(!!l.bounds==(pass==1));
        assert(lookup(&l,0)==l.rows && lookup(&l,2)==l.rows+1 && !lookup(&l,1));
        assert(lookup(&l,UINT64_MAX)==l.rows+l.count-1 && !lookup(&l,UINT64_MAX-1));
        for(uint64_t j=1;j<PREFIXES;j++) assert(!lookup(&l,j<<48));
        assert(l.info[0].rows==l.count-1 && l.info[255].rows==1);
        counts(&l);
        l.packs[0].fd=0;l.packs[0].size=3;counts(&l);
        l.packs[0].size=2;counts(&l);l.packs[0].fd=-1;
        release(&l);assert(!l.bounds && !lookup(&l,0));
    }
}
// Check the index independently of which (if any) audio files are installed.
int main(int argc,char **argv) {
    assert(argc==2);edges();
    FILE *f=fopen(argv[1],"rb");assert(f);
    uint32_t h[8],seen[PACKS]={0},ok[PACKS]={0},mono=0,total=0;
    assert(fread(h,sizeof h,1,f)==1 && !memcmp(h,"MGV1",4) && h[1]==1 && h[2] && h[2]<=8000000);
    Library l={.count=h[2]};
    for(int p=0;p<PACKS;p++) l.packs[p].fd=-1;
    l.rows=malloc(l.count*sizeof *l.rows);assert(l.rows);
    uint64_t prev=0;
    for(uint32_t i=0;i<h[2];i++) {
        Entry e;
        assert(fread(&e,sizeof e,1,f)==1 && (!i || e.key>prev));
        prev=e.key;l.rows[i]=e;
        seen[e.pack]++;
        if(e.channels==1 && e.flags==0x80) mono++;
        if(supported(&e)) {ok[e.pack]++;total++;}
    }
    assert(fgetc(f)==EOF && feof(f) && !ferror(f));
    assert(!fclose(f));
    for(int p=0;p<PACKS;p++) if(seen[p]) printf("pack=%03d supported=%u/%u\n",p,ok[p],seen[p]);
    printf("index only: supported=%u/%u mono_0x80=%u\n",total,h[2],mono);
    Probes probes[PACKS]={0};
    assert(inspect_index(&l,probes) && !!l.bounds==(l.count>=PREFIXES));
    for(uint32_t i=0;i<l.count;i++) {
        uint64_t k=l.rows[i].key;
        assert(lookup(&l,k)==l.rows+i);
        if(k && (!i || l.rows[i-1].key<k-1)) assert(!lookup(&l,k-1));
    }
    for(int p=0;p<PACKS;p++) {
        assert(l.info[p].rows==seen[p] && l.info[p].supported==ok[p]);
        if(seen[p]) {l.packs[p].fd=0;l.packs[p].size=l.info[p].end;}
    }
    counts(&l);
    for(int p=0;p<PACKS;p++) l.packs[p].size/=2;
    counts(&l);
    for(int p=0;p<PACKS;p++) l.packs[p].fd=-1;
    release(&l);
    puts("Index: exact row pointers, misses, allocation fallback and usage counts checked");
    return total!=h[2];
}
