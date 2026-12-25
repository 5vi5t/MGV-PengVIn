#define _GNU_SOURCE
#include "voice.h"
#include <assert.h>
#include <stdio.h>

int main(int argc,char **argv) {
    assert(argc==2);
    Library l;
    int dir=open(argv[1],O_RDONLY|O_DIRECTORY);
    assert(dir>=0 && load(&l,dir,NULL)); close(dir);
    assert(l.count==3292456);
    Stream s={0}; assert(allocate_stream(&s));
    unsigned seen[3]={0},unique[3]={0};
    uint64_t offsets[3][256];
    const Entry *one=lookup(&l,UINT64_C(11277255808468067257));
    assert(one && one->pack==1 && !one->offset);
    const Entry *next=lookup(&l,finish_id(one->key^NEXT_ID));
    assert(next && next->offset==537424 && next->rate_or_block==751);
    for(uint32_t i=0;i<l.count;i++) {
        const Entry *e=&l.rows[i];
        assert(lookup(&l,e->key)==e);
        if(!available(&l,e)) continue;
        int p=e->pack; assert(p<3); seen[p]++;
        unsigned j=0;
        while(j<unique[p] && offsets[p][j]!=e->offset) j++;
        if(j<unique[p]) continue;
        assert(j<256); offsets[p][unique[p]++]=e->offset;
        FILE *out=NULL;
        if(!e->offset) {
            out=fopen(p==1?"pair.s16":"quad.s16","wb"); assert(out);
        }
        for(uint32_t start=0;start<e->samples;start+=256) {
            uint32_t stop=start+256; if(stop>e->samples) stop=e->samples;
            if(!prepare(&s,&l,e,start,stop-1)) {
                fprintf(stderr,"decode failed: pack=%d offset=%lu frame=%u/%u pos=%u/%u\n",p,e->offset,start,e->samples,s.pos,e->bytes); return 1;
            }
            if(out) for(uint32_t t=start;t<stop;t++) assert(fwrite(s.pcm+((t+e->skip)%RING)*e->channels,2,e->channels,out)==e->channels);
        }
        if(out) assert(!fclose(out));
    }
    for(int p=0;p<3;p++) printf("%s: %u rows in bounds, %u distinct clips decoded\n",l.packs[p].fd<0?"no matching clip":l.packs[p].name,seen[p],unique[p]);
    assert(!seen[0] && seen[1]==210 && seen[2]==26 && unique[1]==26 && unique[2]==26);
    // Seek far forward and then back into the skipped part of the window.
    assert(prepare(&s,&l,one,400000,400255));
    assert(s.begin>0 && s.begin<400000);
    uint32_t back=s.begin-one->skip-1;
    assert(prepare(&s,&l,one,back,back+255) && s.begin<=back+one->skip);
    assert(!prepare(&s,&l,one,0,one->samples));
    free(s.opus); release(&l);
}
