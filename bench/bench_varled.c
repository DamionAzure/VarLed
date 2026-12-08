/* bench_varled.c -- VarLed latency/throughput. Reports CPU count; numbers
 * without it are meaningless.   usage: bench_varled [seconds] [threads]
 *  1. uncontended Set / Get on one address (ns per op)
 *  2. cross-PROCESS ping-pong through two variables (round trip, p50/p99/max);
 *     each process does its own VarLed_Attach (no shared in-memory state)
 *  3. N threads writing ONE variable (CAS contention): total ops/s and fairness
 *  4. N reader threads while one writer hammers: read throughput, torn/failed reads */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdatomic.h>
#include <sched.h>
#include "varled.h"
static uint64_t now_ns(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1000000000ull+t.tv_nsec; }
static int cmp(const void*a,const void*b){ uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b; return x<y?-1:x>y; }
static const char *REG = "vlbench";
static double secs = 2.0; static int nthreads = 4;

static void bench_uncontended(VarLed *v){
    uint16_t a; VarLed_Register(v,"u",VL_I64,&a);
    long n = 5000000; uint64_t t0=now_ns();
    for(long i=0;i<n;i++) VarLed_SetI64(v,a,i);
    uint64_t t1=now_ns(); int64_t x=0;
    for(long i=0;i<n;i++) VarLed_GetI64(v,a,&x);
    uint64_t t2=now_ns();
    printf("uncontended   Set %.1f ns/op   Get %.1f ns/op\n",(double)(t1-t0)/n,(double)(t2-t1)/n);
}
static void bench_pingpong(void){
    const long N=200000, WARM=20000; pid_t pid=fork();
    if(pid==0){ VarLed*v; if(VarLed_Attach(REG,&v)) _exit(2); uint16_t ping,pong;
        VarLed_Lookup(v,"ping",&ping); VarLed_Lookup(v,"pong",&pong); int64_t last=0,x;
        while(last<N+WARM){ if(VarLed_GetI64(v,ping,&x)==VL_OK && x!=last){ VarLed_SetI64(v,pong,x); last=x; } else sched_yield(); }
        _exit(0); }
    VarLed*v; VarLed_Attach(REG,&v); uint16_t ping,pong; VarLed_Lookup(v,"ping",&ping); VarLed_Lookup(v,"pong",&pong);
    uint64_t *lat=malloc(sizeof(uint64_t)*N); int64_t x;
    for(long i=1;i<=N+WARM;i++){ uint64_t t0=now_ns(); VarLed_SetI64(v,ping,i);
        do { if(VarLed_GetI64(v,pong,&x)==VL_OK && x==i) break; sched_yield(); } while(1);
        if(i>WARM) lat[i-WARM-1]=now_ns()-t0; }
    waitpid(pid,NULL,0); qsort(lat,N,sizeof *lat,cmp);
    printf("ping-pong     p50 %lu ns   p99 %lu ns   max %lu ns   (%ld round trips, 2 processes, sched_yield)\n",
        (unsigned long)lat[N/2],(unsigned long)lat[N*99/100],(unsigned long)lat[N-1],N);
    free(lat);
}
static atomic_int go,stop; static uint64_t *cnt;
typedef struct { int id; uint16_t a; } W;
static void *writer(void *p){ W*w=p; VarLed*v; VarLed_Attach(REG,&v); while(!atomic_load(&go)) sched_yield();
    uint64_t c=0; while(!atomic_load(&stop)){ VarLed_SetI64(v,w->a,(int64_t)c); c++; } cnt[w->id]=c; return NULL; }
static void *reader(void *p){ W*w=p; VarLed*v; VarLed_Attach(REG,&v); while(!atomic_load(&go)) sched_yield();
    uint64_t c=0,bad=0; int64_t x; while(!atomic_load(&stop)){ if(VarLed_GetI64(v,w->a,&x)==VL_OK) c++; else bad++; } cnt[w->id]=c; cnt[nthreads+w->id]=bad; return NULL; }
static void run_threads(int writers,int readers,uint16_t a,const char*label){
    int T=writers+readers; pthread_t th[64]; W w[64]; cnt=calloc(2*64,sizeof *cnt); atomic_store(&go,0); atomic_store(&stop,0);
    for(int i=0;i<T;i++){ w[i].id=i; w[i].a=a; pthread_create(&th[i],NULL,i<writers?writer:reader,&w[i]); }
    usleep(100000); uint64_t t0=now_ns(); atomic_store(&go,1); usleep((useconds_t)(secs*1e6)); atomic_store(&stop,1);
    double el=(double)(now_ns()-t0)/1e9; for(int i=0;i<T;i++) pthread_join(th[i],NULL);
    uint64_t wt=0,mn=UINT64_MAX,mx=0,rt=0,bad=0; for(int i=0;i<writers;i++){ wt+=cnt[i]; if(cnt[i]<mn)mn=cnt[i]; if(cnt[i]>mx)mx=cnt[i]; }
    for(int i=writers;i<T;i++){ rt+=cnt[i]; bad+=cnt[nthreads+i]; }
    printf("%-13s writers=%d readers=%d  writes %.2fM/s",label,writers,readers,wt/el/1e6);
    if(writers>1) printf(" (fairness min/max %.2f)",mx?(double)mn/mx:0);
    if(readers) printf("  reads %.2fM/s (non-OK reads %lu)",rt/el/1e6,(unsigned long)bad);
    puts(""); free(cnt);
}
int main(int argc,char**argv){
    if(argc>1) secs=atof(argv[1]); if(argc>2) nthreads=atoi(argv[2]);
    printf("VarLed benchmark   online CPUs: %ld   %.1fs per timed case\n",sysconf(_SC_NPROCESSORS_ONLN),secs);
    VarLed_Destroy(REG); VarLed *v; if(VarLed_Create(REG,0,&v)){ puts("create failed"); return 1; }
    uint16_t hot,ping,pong; VarLed_Register(v,"hot",VL_I64,&hot); VarLed_Register(v,"ping",VL_I64,&ping); VarLed_Register(v,"pong",VL_I64,&pong);
    bench_uncontended(v); bench_pingpong();
    run_threads(1,0,hot,"1 writer"); run_threads(nthreads,0,hot,"CAS contention"); run_threads(1,nthreads,hot,"1w + N readers");
    VarLed_Destroy(REG); return 0; }
