// Included only in the plugin. Read at init; never log, allocate, or look up
// settings inside the getter. Durations are inclusive monotonic nanoseconds.
#pragma once
#include <time.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

enum Stage { GET, HASH, PREP, IO, OPUS, MIX, STAGES };
typedef struct { _Atomic uint64_t count,ns,peak; } Timer;
static Timer timers[STAGES];
static _Atomic uint64_t pack_bytes,source_bytes,duplicates,host_reads;
static bool profiling;
static void profile_init(void) {
    const char *opt=getenv("MGV_PROFILE");
    profiling=opt && !strcmp(opt,"1");
    for(int i=0;i<STAGES;i++) timers[i].count=timers[i].ns=timers[i].peak=0;
    pack_bytes=source_bytes=duplicates=host_reads=0;
}
static inline uint64_t stamp(void) {
    if(!profiling) return 0;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000+t.tv_nsec;
}
static inline void elapsed(enum Stage stage,uint64_t start) {
    if(!start) return;
    uint64_t ns=stamp()-start;
    Timer *t=timers+stage;
    atomic_fetch_add_explicit(&t->count,1,memory_order_relaxed);
    atomic_fetch_add_explicit(&t->ns,ns,memory_order_relaxed);
    uint64_t old=atomic_load_explicit(&t->peak,memory_order_relaxed);
    while(ns>old && !atomic_compare_exchange_weak_explicit(&t->peak,&old,ns,
          memory_order_relaxed,memory_order_relaxed)) {}
}
#define PROFILE_ADD(counter,n) do { if(profiling) atomic_fetch_add_explicit(&(counter),(n),memory_order_relaxed); } while(0)
static void profile_stats(void (*emit)(unsigned,const char *),unsigned level) {
    if(!profiling) return;
    static const char *names[STAGES]={"get","hash","prepare","pread","opus","mix"};
    char line[256];
    for(int i=0;i<STAGES;i++) {
        Timer *t=timers+i;
        snprintf(line,sizeof line,"MGV profile: %s count=%lu ns=%lu max_ns=%lu",
                 names[i],t->count,t->ns,t->peak);
        emit(level,line);
    }
    snprintf(line,sizeof line,"MGV profile: pack_bytes=%lu source_bytes=%lu duplicates=%lu host_reads=%lu",
             pack_bytes,source_bytes,duplicates,host_reads);
    emit(level,line);
}
