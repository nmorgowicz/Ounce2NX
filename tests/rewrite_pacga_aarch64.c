/* Run under qemu-aarch64 -cpu cortex-a57. Optional arguments are locally
 * extracted setjmp and longjmp function bodies; no game code is in this test. */
#define _GNU_SOURCE
#include "o2n/rewrite.h"
#include "o2n/pacga.h"
#include <assert.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

typedef uint64_t (*PacFn)(uint64_t,uint64_t,uint64_t,uint64_t*);
static void *prepare(const void *bytes,size_t len,size_t patch_word)
{
    uint32_t *code=mmap(NULL,8192,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    assert(code!=MAP_FAILED);memcpy(code,bytes,len);
    O2nRewriteOptions opt={.pacga_entry=(uintptr_t)o2n_pacga};
    O2nRewriteTarget t={.text=code,.text_words=len/4,.text_addr=(uintptr_t)code,
        .patch=code+patch_word,.patch_cap=2048-patch_word,.patch_addr=(uintptr_t)(code+patch_word)};
    O2nRewriteStats st;char err[256];
    int rc=o2n_rewrite_apply(&t,&opt,&st,err,sizeof(err));
    if(rc)fprintf(stderr,"rewrite: %s\n",err);
    assert(!rc);
    __builtin___clear_cache((char*)code,(char*)code+8192);
    assert(!mprotect(code,8192,PROT_READ|PROT_EXEC));return code;
}
static void values(void)
{
    uint32_t code[]={0xd51b4202,0x9ac13000,0xd53b4204,0xf9000064,0xd65f03c0};
    PacFn fn=prepare(code,sizeof(code),64);
    uint64_t state=0x123456789abcdef0;
    for(unsigned i=0;i<16000;i++){
        state^=state<<13;state^=state>>7;state^=state<<17;
        uint64_t data=state,modifier=~state,flags=(uint64_t)(i&15)<<28,gotflags;
        uint64_t got=fn(data,modifier,flags,&gotflags);
        assert(got==o2n_pacga(data,modifier));assert(gotflags==flags);
    }
    munmap((void*)fn,8192);puts("PACGA: 16000 native helper/flags cases passed on ARMv8.0");
}
static void *load(const char *path)
{
    FILE *f=fopen(path,"rb");assert(f);fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);
    assert(n>0 && n<1024 && !(n&3));unsigned char bytes[1024];
    assert(fread(bytes,1,n,f)==(size_t)n);fclose(f);return prepare(bytes,n,256);
}
static unsigned char context[512] __attribute__((aligned(16)));
static void sdk_jumps(const char *setpath,const char *longpath)
{
    int (*save)(void*)=load(setpath);void (*restore)(void*,int)=load(longpath);
    for(volatile int i=0;i<100;i++){
        volatile int got=save(context);
        if(!got)restore(context,7);
        assert(got==7);
    }
    pid_t child=fork();assert(child>=0);
    if(!child){
        volatile int got=save(context);
        if(!got){context[0]^=1;restore(context,7);}
        _exit(99);
    }
    int status;assert(waitpid(child,&status,0)==child);
    assert(WIFSIGNALED(status) && WTERMSIG(status)==SIGILL);
    munmap((void*)save,8192);munmap((void*)restore,8192);
    puts("SDK contexts: 100 setjmp/longjmp round trips passed; tampering rejected by the SDK");
}
int main(int argc,char **argv)
{
    struct rlimit limits={0,0};setrlimit(RLIMIT_CORE,&limits);
    o2n_pacga_set_key(0x0706050403020100ULL,0x0f0e0d0c0b0a0908ULL);
    assert(o2n_pacga(0x0706050403020100ULL,0x0f0e0d0c0b0a0908ULL)==0x3f2acc7f00000000ULL);
    values();if(argc==3)sdk_jumps(argv[1],argv[2]);return 0;
}
