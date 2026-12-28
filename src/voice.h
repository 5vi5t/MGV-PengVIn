// MGV1 reader. Linux x86-64, little endian. No dependency on a Windows DLL.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <strings.h>

// Public libopus.so.0 ABI. The decoder is sized at run time, not from an ASI.
typedef struct OpusDecoder OpusDecoder;
typedef struct OpusMSDecoder OpusMSDecoder;
extern int opus_decoder_get_size(int);
extern int opus_decoder_init(OpusDecoder *, int32_t, int);
extern int opus_decode(OpusDecoder *, const uint8_t *, int32_t, int16_t *, int, int);
extern int opus_multistream_decoder_get_size(int, int);
extern int opus_multistream_decoder_init(OpusMSDecoder *, int32_t, int, int, int, const uint8_t *);
extern int opus_multistream_decode(OpusMSDecoder *, const uint8_t *, int32_t, int16_t *, int, int);
extern int opus_packet_get_nb_samples(const uint8_t *, int32_t, int32_t);

typedef struct {
    uint64_t key, offset;
    uint32_t bytes, samples;
    uint16_t rate_or_block, skip;
    uint8_t channels, flags, pack, reserved;
} Entry;
_Static_assert(sizeof(Entry)==32,"MGV1 index layout");
enum { PACKS=UINT8_MAX+1 };
typedef struct {
    int fd;
    uint64_t size;
    char name[NAME_MAX+1];
    bool canonical, ambiguous;
} Pack;
typedef void (*PackNotice)(const char *name,uint64_t size,const char *status);
// Only indexed snapshots large enough to amortize a 256 KiB directory.
enum { PREFIXES=1u<<16 };
typedef struct {
    uint32_t rows, supported;
    uint64_t end;
} PackInfo;
typedef struct {
    Entry *rows;
    uint32_t *bounds;
    PackInfo info[PACKS];
    uint32_t count;
    Pack packs[PACKS];
    unsigned detected,tv;
    PackNotice notice;
} Library;

static bool fetch(int fd, void *out, size_t n, uint64_t pos) {
    while (n) {
        ssize_t got=pread(fd,out,n,(off_t)pos);
        if (got<0 && errno==EINTR) continue;
        if (got<=0) return false;
        out=(uint8_t*)out+got; pos+=got; n-=got;
    }
    return true;
}
static int regular(int dir,const char *name,uint64_t *size) {
    struct stat s;
    if(fstatat(dir,name,&s,0) || !S_ISREG(s.st_mode)) return -1;
    int fd=openat(dir,name,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOCTTY);
    if(fd<0) return -1;
    if(fstat(fd,&s) || !S_ISREG(s.st_mode) || s.st_size<=0) {close(fd);return -1;}
    *size=s.st_size; return fd;
}
static void release(Library *l) {
    free(l->bounds); l->bounds=NULL;
    free(l->rows); l->rows=NULL; l->count=0;
    for(int i=0;i<PACKS;i++) {
        Pack *p=&l->packs[i];
        if(p->fd>=0) close(p->fd);
        p->fd=-1;
    }
}
static bool supported(const Entry *e) {
    return e->bytes>=3 && e->bytes<=8388608 && e->samples>0 && !e->reserved &&
        ((e->channels==1 && e->flags==0 && (e->rate_or_block==32000 || e->rate_or_block==48000)) ||
         // MGVDub 004–009: plain mono Opus, not block-addressed (bit 1 is clear).
         (e->channels==1 && e->flags==0x80 && e->rate_or_block==48000 && e->skip==312) ||
         (e->channels==2 && e->flags==0x82) || (e->channels==4 && e->flags==0x86));
}
static bool in_bounds(const Entry *e,uint64_t size) {
    return e->offset<=size && e->bytes<=size-e->offset;
}
static bool available(const Library *l,const Entry *e) {
    return e && l->packs[e->pack].fd>=0 && supported(e) && in_bounds(e,l->packs[e->pack].size);
}
static const Entry *lookup(const Library *l,uint64_t k) {
    uint32_t a=0,b=l->count;
    if(l->bounds) {
        unsigned p=k>>48;
        a=l->bounds[p]; b=l->bounds[p+1];
    }
    if(a>=b) return NULL;
    const Entry *base=l->rows+a;
    uint32_t len=b-a;
    while(len>1) {
        uint32_t half=len>>1;
        uint32_t rem=len-half;
        if(rem>4) {
            __builtin_prefetch(base+(half>>1),0,0);
            __builtin_prefetch(base+half+(rem>>1),0,0);
        }
        base+=base[half].key<=k?half:0;
        len=rem;
    }
    return base->key==k?base:NULL;
}
// MGV non-cryptographic audio block ID. Chunk boundaries must be multiples of 8.
#define GOLD UINT64_C(0x9e3779b97f4a7c15)
#define A64 UINT64_C(0xbf58476d1ce4e5b9)
#define B64 UINT64_C(0x94d049bb133111eb)
#define NEXT_ID UINT64_C(0xd1b54a32d192ed03)
#define PREV_ID UINT64_C(0x517cc1b727220a95)
static uint64_t finish_id(uint64_t x) {
    x=(x^(x>>30))*A64; x=(x^(x>>27))*B64; x^=x>>31;
    return x?x:1;
}
static uint64_t update_id(uint64_t h,const uint8_t *b,size_t n) {
    while(n>=8) {
        uint64_t w; memcpy(&w,b,8); w*=A64; h^=(w^(w>>27))*B64;
        h=((h<<27)|(h>>37))*5+0x52dce729;
        b+=8; n-=8;
    }
    while(n--) h=(h^*b++)*A64;
    return h;
}

enum { MAX_FRAME=5760, RING=8192, WINDOW=32768 };
typedef struct {
    void *opus;
    const Entry *entry;
    int fd;
    uint32_t pos, base, valid, begin, end;
    uint8_t data[WINDOW];
    int16_t temp[MAX_FRAME*4], pcm[RING*4];
} Stream;
static bool allocate_stream(Stream *s) {
    int sizes[]={opus_decoder_get_size(1),opus_decoder_get_size(2),opus_multistream_decoder_get_size(2,2)};
    int cap=0;
    for(int i=0;i<3;i++) {
        if(sizes[i]<=0 || sizes[i]>4194304) return false;
        if(cap<sizes[i]) cap=sizes[i];
    }
    s->opus=calloc(1,cap); return s->opus!=NULL;
}
static bool init_decoder(Stream *s,const Entry *e) {
    static const uint8_t map[]={0,1,2,3};
    int rc=e->channels==4 ? opus_multistream_decoder_init(s->opus,48000,4,2,2,map) :
                            opus_decoder_init(s->opus,48000,e->channels);
    return rc==0;
}
static int decode(Stream *s,const Entry *e,const uint8_t *p,int len) {
    return e->channels==4 ? opus_multistream_decode(s->opus,p,len,s->temp,MAX_FRAME,0) :
                            opus_decode(s->opus,p,len,s->temp,MAX_FRAME,0);
}
static bool restart(Stream *s,const Library *l,const Entry *e) {
    s->entry=NULL;
    if(!available(l,e) || !init_decoder(s,e)) return false;
    s->entry=e; s->fd=l->packs[e->pack].fd; s->pos=s->base=s->valid=s->begin=s->end=0;
    return true;
}
static const uint8_t *peek(Stream *s,uint32_t n) {
    uint32_t left=s->entry->bytes-s->pos;
    if(n>left || n>WINDOW) return NULL;
    uint32_t avail=s->base+s->valid-s->pos;
    if(n>avail) {
        // Start small for short-lived voices. Keep the end of a split packet
        // and grow to a full window for sustained playback and distant seeks.
        uint32_t target=s->pos<4096?4096:WINDOW;
        if(target<n) target=n;
        uint32_t count=left<target?left:target;
        if(avail) memmove(s->data,s->data+(s->pos-s->base),avail);
        s->base=s->pos; s->valid=avail;
#ifdef PROFILE_ADD
        uint64_t start=stamp();
#endif
        bool ok=fetch(s->fd,s->data+avail,count-avail,s->entry->offset+s->pos+avail);
#ifdef PROFILE_ADD
        elapsed(IO,start);
        if(ok) PROFILE_ADD(pack_bytes,count-avail);
#endif
        if(!ok) return NULL;
        s->valid=count;
    }
    return s->data+(s->pos-s->base);
}
// Requested range is in per-channel sample frames AFTER Opus pre-skip.
// Keep 120 ms of decoder warm-up on a distant seek; never decode from zero each tick.
static bool prepare(Stream *s,const Library *l,const Entry *e,uint32_t first,uint32_t last) {
    if(last<first || last>=e->samples || last-first>2048 || last>UINT32_MAX-65536-MAX_FRAME) return false;
    first+=e->skip; last+=e->skip;
    if((s->entry!=e || first<s->begin || (s->end>first && s->end-first>RING)) && !restart(s,l,e)) return false;
    uint32_t budget=e->bytes/3+1;
    bool skipped=false;
    while(s->end<=last) {
        const uint8_t *p=peek(s,2);
        if(!p || !budget--) goto bad;
        uint32_t len=p[0]+256u*p[1]; s->pos+=2;
        if(!len || !(p=peek(s,len))) goto bad;
        s->pos+=len;
        int frames=opus_packet_get_nb_samples(p,len,48000);
        if(frames<=0 || frames>MAX_FRAME) goto bad;
        if(first>s->end+(unsigned)frames+MAX_FRAME) {
            s->end+=frames; s->begin=s->end; skipped=true; continue;
        }
        if(skipped) {
            if(!init_decoder(s,e)) goto bad;
            skipped=false;
        }
#ifdef PROFILE_ADD
        uint64_t start=stamp();
#endif
        int got=decode(s,e,p,len);
#ifdef PROFILE_ADD
        elapsed(OPUS,start);
#endif
        if(got!=frames) goto bad;
        // Packed interleaved frames: at most two bulk copies, even on wrap.
        unsigned at=s->end%RING, ch=e->channels;
        unsigned head=(unsigned)got<RING-at?(unsigned)got:RING-at;
        memcpy(s->pcm+at*ch,s->temp,head*ch*sizeof(int16_t));
        if(head<(unsigned)got) memcpy(s->pcm,s->temp+head*ch,(got-head)*ch*sizeof(int16_t));
        s->end+=got;
    }
    return true;
bad:
    s->entry=NULL; return false;
}
static float sample(const Stream *s,uint32_t i,unsigned ch) {
    return s->pcm[((i+s->entry->skip)%RING)*s->entry->channels+ch]*(1.f/32768.f);
}
// One start-up scan per index. MGV1 has no filename table: use distinct
// clips at the lowest offsets, so aliases in the index do not count twice.
enum { PROBES=3 };
typedef struct { const Entry *clip[PROBES]; } Probes;
static void remember(Probes *p,const Entry *e) {
    for(int i=0;i<PROBES;i++) {
        const Entry *old=p->clip[i];
        if(old && old->offset==e->offset) return;
        if(!old || e->offset<old->offset) {
            p->clip[i]=e;
            if(!old) break;
            e=old;
        }
    }
}
// Check the indexed byte boundary, Opus packet durations and channel layout.
// A file large enough to hold an offset is not by itself a match.
static bool clip_matches(Stream *s,int fd,const Entry *e) {
    if(!init_decoder(s,e)) return false;
    s->entry=e; s->fd=fd; s->pos=s->base=s->valid=0;
    uint64_t frames=0, need=(uint64_t)e->samples+e->skip;
    while(s->pos<e->bytes) {
        const uint8_t *p=peek(s,2);
        if(!p) return false;
        unsigned len=p[0]+256u*p[1]; s->pos+=2;
        if(!len) break; // optional two-byte terminator
        if(!(p=peek(s,len))) return false;
        int n=opus_packet_get_nb_samples(p,len,48000);
        if(n<=0 || n>MAX_FRAME || (!frames && decode(s,e,p,len)!=n)) return false;
        frames+=n; s->pos+=len;
        if(frames>need+MAX_FRAME) return false;
    }
    return s->pos==e->bytes && frames>=need;
}
static bool matches(Stream *s,const Probes *p,int fd,uint64_t size) {
    unsigned tried=0,valid=0;
    for(int i=0;i<PROBES && p->clip[i];i++) {
        const Entry *e=p->clip[i];
        if(!in_bounds(e,size)) continue;
        tried++;
        if(clip_matches(s,fd,e)) valid++;
    }
    // Tolerate a damaged clip, but never accept a pack without a match.
    return valid && (tried<3 || valid>=2);
}
static bool pack_name(const char *name) {
    const char *ext=strrchr(name,'.');
    return ext && ext!=name && (!strcasecmp(ext,".pak") || !strcasecmp(ext,".pack"));
}
// The TV/Bink namespace has its own numbering, unrelated to voices.idx.
// Called only for .pak / .pack candidates. Do not treat tv_patch_001 as voice 1.
static bool tv_name(const char *name) {
    const char prefix[]="tv_patch_";
    if(strncasecmp(name,prefix,sizeof prefix-1)) return false;
    const char *digits=name+sizeof prefix-1;
    size_t n=strspn(digits,"0123456789");
    return n && digits[n]=='.' && digits+n==strrchr(name,'.');
}
static int canonical_id(const char *name) {
    if(!strcasecmp(name,"voices.pak")) return 0;
    if(strncasecmp(name,"voices_patch_",13)) return -1;
    const char *d=name+13;
    if(d[0]<'0' || d[0]>'9' || d[1]<'0' || d[1]>'9' || d[2]<'0' || d[2]>'9' ||
       strcasecmp(d+3,".pak")) return -1;
    unsigned id=(unsigned)(d[0]-'0')*100u+(unsigned)(d[1]-'0')*10u+(unsigned)(d[2]-'0');
    return id && id<PACKS?(int)id:-1;
}
static bool same_file(int a,int b) {
    struct stat x,y;
    return !fstat(a,&x) && !fstat(b,&y) && x.st_dev==y.st_dev && x.st_ino==y.st_ino;
}
static void consider(Library *l,const Probes probes[PACKS],Stream *s,int dir,const char *name) {
    uint64_t size;
    int fd=regular(dir,name,&size);
    if(fd<0) return;
    l->detected++;
    if(tv_name(name)) {
        l->tv++;
        if(l->notice) l->notice(name,size,"TV/Bink detected");
        close(fd);return;
    }
    int id=-1;
    bool canonical=false;
    int hint=canonical_id(name);
    if(hint>=0 && probes[hint].clip[0] && matches(s,&probes[hint],fd,size)) {
        id=hint; canonical=true;
    } else for(int i=0;i<PACKS;i++) {
        if(i==hint || !probes[i].clip[0] || !matches(s,&probes[i],fd,size)) continue;
        id=id==-1?i:-2; // multiple IDs: never assign by directory order
    }
    if(id<0) {
        if(l->notice) l->notice(name,size,id==-1?"no MGV1 match":"ambiguous MGV1 IDs");
        close(fd);return;
    }
    Pack *p=&l->packs[id];
    if(p->fd>=0 || p->ambiguous) {
        if(p->canonical && !canonical) {close(fd);return;}
        if(p->canonical==canonical) {
            if(p->ambiguous || same_file(p->fd,fd)) {close(fd);return;}
            // Two different files of equal priority: neither wins.
            close(fd);close(p->fd);p->fd=-1;p->ambiguous=true;return;
        }
        if(p->fd>=0) close(p->fd);
    }
    *p=(Pack){.fd=fd,.size=size,.canonical=canonical};
    memcpy(p->name,name,strlen(name)+1);
}
static bool discover(Library *l,int dir,const Probes probes[PACKS]) {
    int scan=openat(dir,".",O_DIRECTORY|O_RDONLY|O_CLOEXEC);
    if(scan<0) return false;
    DIR *d=fdopendir(scan);
    if(!d) {close(scan);return false;}
    Stream *s=calloc(1,sizeof *s);
    bool ok=s && allocate_stream(s);
    while(ok) {
        errno=0;
        struct dirent *de=readdir(d);
        if(!de) {ok=!errno;break;}
        if(strlen(de->d_name)<=NAME_MAX && pack_name(de->d_name))
            consider(l,probes,s,dir,de->d_name);
    }
    closedir(d);
    if(s) {free(s->opus);free(s);}
    if(ok) for(int i=0;i<PACKS;i++) if(l->packs[i].fd>=0) return true;
    return false;
}
// Build ranges in the existing validation pass. Include *all* rows, even
// unsupported ones: a found-but-unusable key is different from a miss.
static bool inspect_index(Library *l,Probes probes[PACKS]) {
    if(l->count>=PREFIXES) l->bounds=malloc((PREFIXES+1)*sizeof *l->bounds);
    // NULL (including allocation failure) selects ordinary binary search.
    unsigned next=0;
    for(uint32_t i=0;i<l->count;i++) {
        const Entry *e=l->rows+i;
        if(i && e[-1].key>=e->key) return false;
        if(l->bounds) while(next<=e->key>>48) l->bounds[next++]=i;
        PackInfo *p=l->info+e->pack;
        p->rows++;
        if(supported(e)) {
            p->supported++;
            // File sizes fit off_t. An overflowing end never fits a file.
            uint64_t end=e->offset+e->bytes;
            if(end<e->offset) end=UINT64_MAX;
            if(end>p->end) p->end=end;
            remember(&probes[e->pack],e);
        }
    }
    if(l->bounds) while(next<=PREFIXES) l->bounds[next++]=l->count;
    return true;
}
// With complete or absent packs no second scan of the snapshot is needed.
static uint32_t usage_counts(const Library *l,uint32_t usable[PACKS],uint32_t *unsupported) {
    bool partial[PACKS]={0},rescan=false;
    *unsupported=0;
    for(int i=0;i<PACKS;i++) {
        const PackInfo *p=l->info+i;
        *unsupported+=p->rows-p->supported;
        usable[i]=0;
        if(l->packs[i].fd<0) continue;
        if(p->end<=l->packs[i].size) usable[i]=p->supported;
        else partial[i]=rescan=true;
    }
    if(rescan) for(uint32_t i=0;i<l->count;i++) {
        const Entry *e=l->rows+i;
        if(partial[e->pack] && available(l,e)) usable[e->pack]++;
    }
    uint32_t missing=l->count;
    for(int i=0;i<PACKS;i++) missing-=usable[i];
    return missing;
}
static bool load(Library *l,int dir,PackNotice notice) {
    memset(l,0,sizeof *l);
    l->notice=notice;
    for(int i=0;i<PACKS;i++) l->packs[i].fd=-1;
    uint64_t size;
    int idx=regular(dir,"voices.idx",&size);
    uint32_t h[8];
    if(idx<0) return false;
    bool ok=fetch(idx,h,sizeof h,0) && !memcmp(h,"MGV1",4) && h[1]==1 && h[2] &&
        h[2]<=8000000 && size==sizeof h+h[2]*sizeof(Entry);
    if(ok) {
        l->count=h[2]; l->rows=malloc(size-sizeof h);
        ok=l->rows && fetch(idx,l->rows,size-sizeof h,sizeof h);
    }
    close(idx);
    Probes probes[PACKS]={0};
    if(!ok || !inspect_index(l,probes) || !discover(l,dir,probes)) {release(l);return false;}
    return true;
}
