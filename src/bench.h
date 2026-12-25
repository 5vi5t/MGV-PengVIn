// Included by host_test.c. Exercise the same staged ABI on two real DSOs.
#include <time.h>
static uint64_t now_ns(void) {
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC,&ts));
    return (uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}
static int bench(char **argv,pengvin_host_api_t *h,pengvin_mod_callbacks_t *cb,pengvin_mod_entry_fn enter) {
    unsigned n=atoi(argv[3]),voiced=atoi(argv[4]),ticks=atoi(argv[5]);
    assert(n && n<=2048 && voiced<=n && ticks && ticks<=3000);
    static _Alignas(8) uint8_t players[2048][sizeof wp];
    float (*pcm)[256]=calloc(n*ticks,sizeof *pcm);
    uint64_t *ns=calloc(ticks,sizeof *ns);
    assert(pcm && ns && enter(h,cb) && pending);
    put(base+0x65f4ef8,pending,8);
    setup(1,3077);
    put(wp+0xaa,0xabcd,2);
    for(unsigned j=0;j<n;j++) memcpy(players[j],wp,sizeof wp);
    Getter method=(Getter)pending;
    for(unsigned i=0;i<ticks;i++) {
        put(ag+0x1548,i+1,4);
        uint64_t start=now_ns();
        for(unsigned j=0;j<n;j++) {
            put(players[j]+0xac,(i+1)*256,4);
            put(source+0x34,3077+j,4);
            for(int k=0;k<256;k++) slots[1][k]=.125f;
            unsigned before=writes;
            assert(method((uintptr_t)players[j])==0xabcd);
            assert(method((uintptr_t)players[j])==0xabcd);
            assert(writes==before+(j<voiced));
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
