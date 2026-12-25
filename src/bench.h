// Included by host_test.c. Exercise the same staged ABI on two real DSOs.
#include <time.h>
static uint64_t now_ns(void) {
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC,&ts));
    return (uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}
static int bench(char **argv,pengvin_host_api_t *h,pengvin_mod_callbacks_t *cb,pengvin_mod_entry_fn enter) {
    unsigned n=atoi(argv[3]),voiced=atoi(argv[4]),ticks=atoi(argv[5]);
    const char *mode=getenv("MGV_REPLAY");
    bool fixed=mode && !strcmp(mode,"fixed");
    bool reverse=mode && !strcmp(mode,"reverse");
    bool prev=mode && !strcmp(mode,"prev");
    bool small=mode && !strcmp(mode,"short");
    bool churn=prev || small || (mode && !strcmp(mode,"fallback"));
    assert(n && n<=2049 && voiced<=n && ticks && ticks<=3000);
    static _Alignas(8) uint8_t players[2049][sizeof wp];
    float (*pcm)[256]=calloc(n*ticks,sizeof *pcm);
    uint64_t *ns=calloc(ticks,sizeof *ns);
    uint64_t init=now_ns();
    assert(pcm && ns && enter(h,cb) && pending);
    printf("init_ns: %lu\n",now_ns()-init);
    put(base+0x65f4ef8,pending,8);
    setup(1,3077);
    put(wp+0xaa,0xabcd,2);
    for(unsigned j=0;j<n;j++) memcpy(players[j],wp,sizeof wp);
    Getter method=(Getter)pending;
    uint64_t prefix;
    memcpy(&prefix,block,8);
    if(fixed || reverse) assert(voiced==1 && ticks==2);
    for(unsigned i=0;i<ticks;i++) {
        put(ag+0x1548,i+1,4);
        uint64_t start=now_ns();
        for(unsigned step=0;step<n;step++) {
            unsigned j=reverse && !i ? n-1-step : step;
            put(players[j]+0xac,(fixed || reverse)?256:(i+1)*256,4);
            if(churn && j>=voiced) {
                // Fresh IDs: direct miss, 2 KiB fallback or PREV from tick 2.
                put(block,prefix+1+i*n+j,8);
                put(source+0x34,small?2048:4096,4);
                put(source+0x54,prev && i?i*256:0,4);
            } else {
                put(block,prefix,8);
                put(source+0x34,3077+j,4);
                put(source+0x54,0,4);
            }
            for(int k=0;k<256;k++) slots[1][k]=.125f;
            unsigned before=writes;
            bool skip=i && (reverse || (fixed && n<=2048));
            assert(method((uintptr_t)players[j])==0xabcd);
            assert(writes==before+(j<voiced && !skip));
            assert(method((uintptr_t)players[j])==0xabcd);
            assert(writes==before+(j<voiced && !skip));
            memcpy(pcm[i*n+j],slots[1],sizeof *pcm);
        }
        ns[i]=now_ns()-start;
    }
    cb->shutdown(0);
    FILE *f=fopen(argv[6],"wb");
    assert(f && fwrite(pcm,sizeof *pcm,n*ticks,f)==n*ticks && !fclose(f));
    printf("ticks_ns:");
    for(unsigned i=0;i<ticks;i++) printf(" %lu",ns[i]);
    puts("");
    free(pcm);free(ns);
    return 0;
}
