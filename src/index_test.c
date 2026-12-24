#define _GNU_SOURCE
#include "voice.h"
#include <assert.h>

// Check the index independently of which (if any) audio files are installed.
int main(int argc,char **argv) {
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb");assert(f);
    uint32_t h[8],seen[PACKS]={0},ok[PACKS]={0},mono=0,total=0;
    assert(fread(h,sizeof h,1,f)==1 && !memcmp(h,"MGV1",4) && h[1]==1 && h[2] && h[2]<=8000000);
    uint64_t prev=0;
    for(uint32_t i=0;i<h[2];i++) {
        Entry e;
        assert(fread(&e,sizeof e,1,f)==1 && (!i || e.key>prev));
        prev=e.key;
        seen[e.pack]++;
        if(e.channels==1 && e.flags==0x80) mono++;
        if(supported(&e)) {ok[e.pack]++;total++;}
    }
    assert(fgetc(f)==EOF && feof(f) && !ferror(f));
    assert(!fclose(f));
    for(int p=0;p<PACKS;p++) if(seen[p]) printf("pack=%03d supported=%u/%u\n",p,ok[p],seen[p]);
    printf("index only: supported=%u/%u mono_0x80=%u\n",total,h[2],mono);
    return total!=h[2];
}
