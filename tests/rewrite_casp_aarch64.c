/* Execute the real generated stubs on an ARMv8.0 CPU (or qemu -cpu cortex-a57).
 * Build with src/runtime/rewrite.c and src/common/util.c, -pthread. */
#define _GNU_SOURCE
#include "o2n/rewrite.h"
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <string.h>

typedef unsigned __int128 u128;
typedef u128 (*PairFn)(u128, u128, void *, uint64_t, uint64_t, uint64_t *);
static uint64_t rng = 0x123456789abcdef0;
static uint64_t random_word(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
static u128 pair(uint64_t lo, uint64_t hi) { return (u128)hi << 64 | lo; }

static PairFn make_function(int wide, int acquire, int release)
{
    uint32_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(code != MAP_FAILED);
    code[0] = 0xd51b4205; /* msr nzcv, x5: sixth argument */
    code[1] = 0x08207c82 | (wide ? 1u << 30 : 0) | (acquire << 22) | (release << 15);
    code[2] = 0xd53b4206; /* mrs x6,nzcv */
    code[3] = 0xf90000e6; /* str x6,[x7]: eighth argument */
    code[4] = 0xd65f03c0; /* ret */
    O2nRewriteTarget t = {.text=code+1, .text_words=1, .text_addr=(uintptr_t)(code+1),
        .patch=code+16, .patch_cap=128, .patch_addr=(uintptr_t)(code+16)};
    O2nRewriteOptions opt = {0}; O2nRewriteStats st; char err[256];
    int rc=o2n_rewrite_apply(&t,&opt,&st,err,sizeof(err));
    if(rc) fprintf(stderr,"%s\n",err);
    assert(rc==0 && st.unsupported==0 && st.sites[O2N_SITE_LSE]==1);
    assert(t.patch_used <= o2n_rewrite_stub_words(0x08207c82 | (wide ? 1u << 30 : 0),&opt));
    __builtin___clear_cache((char*)code,(char*)code+4096);
    assert(!mprotect(code,4096,PROT_READ|PROT_EXEC));
    return (PairFn)code;
}

static void values(void)
{
    for(int wide=0;wide<2;wide++)for(int a=0;a<2;a++)for(int r=0;r<2;r++){
        PairFn fn=make_function(wide,a,r);
        for(int k=0;k<2000;k++){
            union { uint64_t q[2]; uint32_t w[4]; } memory __attribute__((aligned(16)));
            uint64_t lo=random_word(),hi=random_word(),nlo=random_word(),nhi=random_word();
            uint64_t expectedlo=lo,expectedhi=hi,flags=(uint64_t)(k&15)<<28,gotflags=0;
            if(!wide){lo=(uint32_t)lo;hi=(uint32_t)hi;memory.w[0]=lo;memory.w[1]=hi;}
            else {memory.q[0]=lo;memory.q[1]=hi;}
            if(k%3==1)expectedlo^=1;
            if(k%3==2)expectedhi^=1;
            u128 got=fn(pair(expectedlo,expectedhi),pair(nlo,nhi),&memory,flags,0,&gotflags);
            assert(got==pair(lo,hi));assert(gotflags==flags);
            if(k%3==0){lo=wide?nlo:(uint32_t)nlo;hi=wide?nhi:(uint32_t)nhi;}
            assert(wide ? memory.q[0]==lo && memory.q[1]==hi : memory.w[0]==lo && memory.w[1]==hi);
        }
        munmap((void*)fn,4096);
    }
}

static PairFn shared_fn;
static uint64_t shared[2] __attribute__((aligned(16)))={0,UINT64_MAX};
static void *increment(void *unused)
{
    (void)unused;uint64_t flags;
    u128 expected=shared_fn(0,0,shared,0,0,&flags);
    for(int i=0;i<2000;i++)for(;;){
        uint64_t lo=expected,hi=expected>>64;
        assert(hi==~lo); /* no torn pair may be returned, including on compare failure */
        u128 desired=pair(lo+1,~(lo+1));
        u128 got=shared_fn(expected,desired,shared,0,0,&flags);
        if(got==expected){expected=desired;break;}
        expected=got;
    }
    return NULL;
}
static void concurrent(void)
{
    shared_fn=make_function(1,1,1);pthread_t threads[4];
    for(int i=0;i<4;i++)assert(!pthread_create(threads+i,NULL,increment,NULL));
    for(int i=0;i<4;i++)assert(!pthread_join(threads[i],NULL));
    assert(shared[0]==8000 && shared[1]==~(uint64_t)8000);
    munmap((void*)shared_fn,4096);
}
int main(void){values();concurrent();puts("CASP: 16000 value/flag cases and 8000 concurrent increments passed on ARMv8.0");return 0;}
