/* Compatible replacement for nes-integration's original playtime helper.
 * All timestamps are whole seconds. API is used only on the emulator thread.
 * Build on ARM with -std=c99 -D_TIME_BITS=32 for the Mini's glibc 2.23. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct timespec started;
static uint32_t initial;
static const char *output;

int kachi_playtime_get(uint32_t *seconds)
{
    struct timespec now;
    if (!output || !seconds || clock_gettime(CLOCK_MONOTONIC,&now))return 0;
    int64_t elapsed=(int64_t)now.tv_sec-started.tv_sec;
    if(now.tv_nsec<started.tv_nsec)--elapsed;
    if(elapsed<0)elapsed=0;
    uint64_t total=(uint64_t)initial+(uint64_t)elapsed;
    *seconds=total>UINT32_MAX?UINT32_MAX:(uint32_t)total;
    return 1;
}
int kachi_playtime_set(uint32_t seconds)
{
    struct timespec now;
    if(!output || clock_gettime(CLOCK_MONOTONIC,&now))return 0;
    initial=seconds;
    started=now;
    return 1;
}
__attribute__((constructor))
static void begin_playtime(void)
{
    char exe[512];
    ssize_t n=readlink("/proc/self/exe",exe,sizeof exe-1);
    if(n<0 || n==(ssize_t)(sizeof exe-1))return;
    exe[n]=0;
    const char *name=strrchr(exe,'/');
    if(!name || strcmp(name+1,"kachikachi"))return;
    const char *path=getenv("KACHI_SAVE_TIME");
    if(!path || !*path)return;
    const char *input=getenv("KACHI_LOAD_TIME");
    if(input && *input){
        FILE *f=fopen(input,"r");
        if(f){
            unsigned value=0;
            if(fscanf(f,"%u",&value)==1)initial=value;
            fclose(f);
        }
    }
    if(!clock_gettime(CLOCK_MONOTONIC,&started))output=path;
}
__attribute__((destructor))
static void save_playtime(void)
{
    uint32_t total;
    if(!kachi_playtime_get(&total))return;
    FILE *f=fopen(output,"w");
    if(!f){perror("save playtime");return;}
    fprintf(f,"%u",total);
    if(fclose(f))perror("save playtime");
    else fprintf(stderr,"Playtime: %u seconds\n",total);
}
