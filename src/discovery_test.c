#define _GNU_SOURCE
#include "voice.h"
#include <assert.h>

// Standalone regression test; no game, SDK or external assets needed.
static const uint8_t silence[]={3,0,0xf8,0xff,0xfe,0,0}; // 20 ms of Opus
static int dir;
static void pack(const char *name,uint64_t offset) {
    int fd=openat(dir,name,O_WRONLY|O_CREAT|O_EXCL,0600);
    assert(fd>=0 && pwrite(fd,silence,sizeof silence,offset)==sizeof silence);
    assert(!close(fd));
}
static void drop(const char *name) {assert(!unlinkat(dir,name,0));}
static void index_file(const Entry *rows,uint32_t count) {
    uint32_t header[8]={0,1,count}; memcpy(header,"MGV1",4);
    int fd=openat(dir,"voices.idx",O_CREAT|O_TRUNC|O_WRONLY,0600);
    ssize_t bytes=count*sizeof *rows;
    assert(fd>=0 && write(fd,header,sizeof header)==sizeof header);
    assert(write(fd,rows,bytes)==bytes && !close(fd));
}
static void check(const Library *lib,int id,const char *name) {
    const Entry *e=lookup(lib,id+1);
    assert(e && e->pack==id && available(lib,e));
    assert(!strcmp(lib->packs[id].name,name));
    Stream s={0};assert(allocate_stream(&s));
    assert(prepare(&s,lib,e,0,255) && prepare(&s,lib,e,704,959));
    free(s.opus);
}
static void check_formats(void) {
    Entry e={.key=1,.bytes=sizeof silence,.samples=648,.rate_or_block=48000,
             .skip=312,.channels=1,.flags=0x80,.pack=4};
    for(int flag=0;flag<256;flag++) {
        e.flags=flag;
        assert(supported(&e)==(flag==0 || flag==0x80));
    }
    e.flags=0x80;
    for(int ch=0;ch<=4;ch++) {e.channels=ch;assert(supported(&e)==(ch==1));}
    e.channels=1;e.rate_or_block=32000;assert(!supported(&e));
    e.rate_or_block=48000;e.skip=0;assert(!supported(&e));
    e.skip=312;e.reserved=1;assert(!supported(&e));
    e.reserved=0;e.bytes=2;assert(!supported(&e));
    e.bytes=8388609;assert(!supported(&e));
    e.bytes=sizeof silence;e.samples=0;assert(!supported(&e));
}
int main(void) {
    check_formats();
    char path[]="./discovery-XXXXXX";
    assert(mkdtemp(path));
    dir=open(path,O_DIRECTORY|O_RDONLY); assert(dir>=0);
    Library l;
    int ids[]={0,1,2,255};
    const char *names[]={"other base.PACK","voices_patch_001.pak","pa.pack","extra.PaK"};
    Entry rows[4];
    for(int i=0;i<4;i++) rows[i]=(Entry){.key=ids[i]+1,.pack=ids[i],.offset=i*32,
        .bytes=sizeof silence,.samples=960,.channels=1,.rate_or_block=48000};
    index_file(rows,4);
    pack("ignored.pak.sample",0);pack("bad.pak",512);
    assert(!mkfifoat(dir,"pipe.pack",0600));
    assert(!symlinkat("absent",dir,"broken.pak"));
    // Valid voice bytes under a TV name must not occupy the voice slot.
    pack("TV_PATCH_002.PACK",32);
    assert(!load(&l,dir,NULL) && l.tv==1 && l.detected==2);
    for(int i=3;i>=0;i--) pack(names[i],rows[i].offset);
    pack("copy.pak",32); // the canonical name wins over another valid candidate
    assert(!linkat(dir,names[3],dir,"hardlink.pack",0));
    assert(load(&l,dir,NULL));
    for(int i=0;i<3;i++) check(&l,ids[i],names[i]);
    assert(available(&l,&rows[3]));release(&l);
    drop("hardlink.pack");
    pack("alternative.pak",64);
    assert(load(&l,dir,NULL) && l.packs[2].ambiguous && !available(&l,&rows[2]));
    check(&l,255,names[3]); release(&l);
    drop("alternative.pak");drop(names[1]);drop("copy.pak");
    assert(load(&l,dir,NULL) && l.tv==1 && !available(&l,&rows[1]));
    check(&l,2,names[2]);check(&l,255,names[3]); release(&l);
    // Once an unnamed file fits two IDs, assign neither by guesswork.
    rows[1].offset=rows[2].offset;index_file(rows,4);
    assert(load(&l,dir,NULL) && !available(&l,&rows[1]) && !available(&l,&rows[2]));
    release(&l);
    rows[2].offset=UINT64_MAX;index_file(rows,4);
    assert(load(&l,dir,NULL) && !available(&l,&rows[2]));
    assert(l.info[2].end==UINT64_MAX);
    release(&l);
    // After discovery a pack can be truncated. A short packet read must
    // invalidate the decoder rather than supply the remainder from memory.
    assert(load(&l,dir,NULL));
    int fd=openat(dir,names[0],O_WRONLY);assert(fd>=0 && !ftruncate(fd,3) && !close(fd));
    Stream s={0};assert(allocate_stream(&s));
    assert(!prepare(&s,&l,lookup(&l,1),0,255) && !s.entry);
    free(s.opus);release(&l);
    rows[1].key=rows[0].key;index_file(rows,4);assert(!load(&l,dir,NULL));
    drop(names[0]);drop(names[2]);drop(names[3]);drop("voices.idx");
    drop("TV_PATCH_002.PACK");drop("ignored.pak.sample");drop("bad.pak");drop("pipe.pack");drop("broken.pak");
    assert(!close(dir) && !rmdir(path));
    puts("Discovery: 4 packs, ID 255, aliases, conflicts, missing, unrelated and malformed files checked");
}
