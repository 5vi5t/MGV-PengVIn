// MGVT v1 is self-indexed. Its rows are NOT voices.idx entries.
#pragma once
#include "voice.h"
#include <stdio.h>

enum { TV_PACKS=16, TV_LIMIT=65536, TV_HZ=48000, TV_BLOCK=32768 };
typedef struct {
    Entry audio;
    uint32_t table;
    uint16_t seconds;
    int fd;
} TvClip;
typedef struct {
    TvClip *clips;
    unsigned count,opened;
    int fd[TV_PACKS];
} TvLibrary;
static void tv_release(TvLibrary *v) {
    for(unsigned i=0;i<v->opened;i++) close(v->fd[i]);
    free(v->clips); *v=(TvLibrary){0};
}
static bool tv_row(TvClip *c,int fd,const uint8_t r[44],uint64_t size,uint64_t head) {
    // Packed little endian. Do not infer the meaning of the unused fields.
    Entry *e=&c->audio;
    *c=(TvClip){.fd=fd};
    memcpy(&e->key,r,8); memcpy(&e->offset,r+8,8);
    memcpy(&e->bytes,r+16,4); memcpy(&e->samples,r+20,4);
    memcpy(&c->table,r+28,4); memcpy(&c->seconds,r+32,2); memcpy(&e->skip,r+34,2);
    return e->key && e->samples && e->bytes>=3 && e->offset>=head && e->offset<=size &&
        e->bytes<=size-e->offset && (!c->seconds || (c->table>=head &&
        (uint64_t)c->table+4u*c->seconds<=size));
}
static bool tv_add(TvLibrary *v,int dir,unsigned number) {
    char name[32]; uint64_t size;
    snprintf(name,sizeof name,"tv_patch_%03u.pak",number);
    int fd=regular(dir,name,&size);
    if(fd<0) return false;
    uint32_t header[8];
    if(!fetch(fd,header,sizeof header,0) || memcmp(header,"MGVT",4) || header[1]!=1 ||
       !header[2] || header[2]>TV_LIMIT-v->count) goto bad;
    unsigned count=header[2];
    uint64_t head=sizeof header+44u*count;
    if(head>size) goto bad;
    TvClip *clips=realloc(v->clips,(v->count+count)*sizeof *clips);
    if(!clips) goto bad;
    v->clips=clips;
    unsigned added=0;
    for(unsigned i=0;i<count;i++) {
        uint8_t row[44];
        if(!fetch(fd,row,sizeof row,sizeof header+sizeof row*i)) goto bad;
        if(tv_row(clips+v->count+added,fd,row,size,head)) added++;
    }
    if(!added) goto bad;
    v->count+=added; v->fd[v->opened++]=fd;
    return true;
bad:
    close(fd); return false;
}
static const TvClip *tv_find(const TvLibrary *v,uint64_t key) {
    // Once per movie open; later supplementary packs take precedence.
    for(unsigned i=v->count;i;i--) if(v->clips[i-1].audio.key==key) return &v->clips[i-1];
    return NULL;
}

typedef struct {
    Stream s; // reuse the bounded PAK reader, decoder storage and temporary PCM
    uint32_t at,left;
    int16_t block[TV_BLOCK][2];
} TvDecoder;
static bool tv_reset_decoder(Stream *s) {
    static const uint8_t map[]={0,1,2,3};
    return opus_multistream_decoder_init(s->opus,TV_HZ,4,2,2,map)==0;
}
static bool tv_seek(TvDecoder *d,const TvClip *c,uint32_t target) {
    const Entry *e=&c->audio;
    Stream *s=&d->s;
    s->entry=NULL;
    if(target>=e->samples) return false;
    uint32_t sec=target/TV_HZ,offset=0;
    if(!c->seconds) sec=0;
    else {
        if(sec>=c->seconds) sec=c->seconds-1;
        if(!fetch(c->fd,&offset,4,(uint64_t)c->table+4*sec) || offset>e->bytes-3) return false;
    }
    if(!s->opus && !allocate_stream(s)) return false;
    if(!tv_reset_decoder(s)) return false;
    s->entry=e; s->fd=c->fd; s->pos=offset; s->base=offset; s->valid=0;
    d->at=d->left=0;
    s->begin=sec*TV_HZ;
    // The encoder delay is present only at the start, not at every checkpoint.
    s->end=sec?0:e->skip;
    return true;
}
static bool tv_packet(TvDecoder *d,uint32_t pos,bool *skipped) {
    Stream *s=&d->s;
    const uint8_t *p=peek(s,2);
    if(!p) return false;
    unsigned len=p[0]+256u*p[1]; s->pos+=2;
    if(!len || len>16382 || !(p=peek(s,len))) return false;
    s->pos+=len;
    if(s->begin<pos) {
        int frames=opus_packet_get_nb_samples(p,len,TV_HZ);
        if(frames<=0 || frames>MAX_FRAME) return false;
        unsigned drop=s->end<(unsigned)frames?s->end:(unsigned)frames;
        unsigned audible=(unsigned)frames-drop;
        if(pos>s->begin && pos-s->begin>audible+MAX_FRAME) {
            s->end-=drop; s->begin+=audible; *skipped=true;
            return true;
        }
    }
    if(*skipped) {
        if(!tv_reset_decoder(s)) return false;
        *skipped=false;
    }
    int got=opus_multistream_decode(s->opus,p,len,s->temp,MAX_FRAME,0);
    if(got<=0) return false;
    unsigned drop=s->end<(unsigned)got?s->end:(unsigned)got;
    s->end-=drop; d->at=drop; d->left=got-drop;
    return true;
}
static int16_t tv_clip(float x) {return x>32767?32767:x< -32768?-32768:(x==x?(int16_t)x:0);}
// Caller commits the scratch block only if the entire requested range decoded.
static bool tv_render(TvDecoder *d,const TvClip *c,uint32_t pos,unsigned frames,float en,float ru) {
    Stream *s=&d->s;
    if(!frames || frames>TV_BLOCK || pos>=c->audio.samples || frames>c->audio.samples-pos) return false;
    bool reuse=s->entry==&c->audio && pos>=s->begin &&
        (!c->seconds || pos/TV_HZ==s->begin/TV_HZ || pos-s->begin<=TV_HZ);
    if(!reuse && !tv_seek(d,c,pos)) return false;
    unsigned done=0;
    uint32_t budget=c->audio.bytes/3+1;
    bool skipped=false;
    while(done<frames) {
        if(!d->left) {
            if(!budget-- || !tv_packet(d,pos,&skipped)) {s->entry=NULL;return false;}
            continue;
        }
        unsigned n=d->left;
        if(s->begin<pos) {
            if(n>pos-s->begin) n=pos-s->begin;
        } else {
            if(n>frames-done) n=frames-done;
            float bg_k=1.f-en;
            for(unsigned i=0;i<n;i++) {
                int16_t *src=&s->temp[4*(d->at+i)], *out=d->block[done+i];
                for(int ch=0;ch<2;ch++) out[ch]=tv_clip(out[ch]*en+src[ch]*bg_k+src[ch+2]*ru);
            }
            done+=n;
        }
        d->at+=n; d->left-=n; s->begin+=n;
    }
    return true;
}
