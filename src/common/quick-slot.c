#define _GNU_SOURCE
#include "quick-slot.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

/* Small bounded JSON parser. Validate the entire document before trusting
 * cursor or lock flags; refuse duplicate relevant keys or invalid types. */
struct span { const char *a,*b; };
static const char *ws(const char *p) {
    while (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n') ++p;
    return p;
}
static int hexval(char c) {
    if (c>='0' && c<='9') return c-'0';
    if (c>='a' && c<='f') return c-'a'+10;
    if (c>='A' && c<='F') return c-'A'+10;
    return -1;
}
static int digit(char c) { return c>='0' && c<='9'; }
static const char *jstring(const char *p)
{
    if (*p++!='"') return NULL;
    while (*p && *p!='"') {
        unsigned char c=(unsigned char)*p++;
        if (c<32) return NULL;
        if (c=='\\') {
            if (!*p) return NULL;
            if (*p=='u') {
                ++p;
                for (int k=0;k<4;++k) { if (hexval(*p)<0) return NULL; ++p; }
            } else {
                if (!strchr("\"\\/bfnrt",*p)) return NULL;
                ++p;
            }
        }
    }
    return *p=='"' ? p+1 : NULL;
}
static const char *value(const char *p, unsigned depth)
{
    p=ws(p);
    if (depth>64 || !*p) return NULL;
    if (*p=='"') return jstring(p);
    if (*p=='{' || *p=='[') {
        char open=*p++, close=open=='{'?'}':']';
        p=ws(p);
        if (*p==close) return p+1;
        for (;;) {
            if (open=='{') {
                p=jstring(p); if (!p) return NULL;
                p=ws(p); if (*p++!=':') return NULL;
            }
            p=value(p,depth+1); if (!p) return NULL;
            p=ws(p);
            if (*p==close) return p+1;
            if (*p++!=',') return NULL;
            p=ws(p);
        }
    }
    if (!strncmp(p,"true",4)) return p+4;
    if (!strncmp(p,"false",5)) return p+5;
    if (!strncmp(p,"null",4)) return p+4;
    if (*p=='-') ++p;
    if (*p=='0') ++p;
    else {
        if (*p<'1' || *p>'9') return NULL;
        while (digit(*p)) ++p;
    }
    if (*p=='.') {
        ++p; if (!digit(*p)) return NULL;
        while (digit(*p)) ++p;
    }
    if (*p=='e'||*p=='E') {
        ++p; if (*p=='+'||*p=='-') ++p;
        if (!digit(*p)) return NULL;
        while (digit(*p)) ++p;
    }
    return p;
}
static int keyeq(struct span key, const char *name)
{
    const char *p=key.a+1;
    while (p<key.b-1) {
        unsigned c=(unsigned char)*p++;
        if (c=='\\') {
            c=(unsigned char)*p++;
            if (c=='u') {
                c=0;
                for (int i=0;i<4;++i) c=(c<<4)|(unsigned)hexval(*p++);
            } else if (c=='b') c=8;
            else if (c=='f') c=12;
            else if (c=='n') c=10;
            else if (c=='r') c=13;
            else if (c=='t') c=9;
        }
        if (!*name || c!=(unsigned char)*name++) return 0;
    }
    return !*name;
}
/* -1 invalid/duplicate, 0 absent, 1 unique match. */
static int member(struct span obj,const char *name,struct span *out)
{
    if (*obj.a!='{') return -1;
    const char *p=ws(obj.a+1);
    int found=0;
    while (p<obj.b-1) {
        const char *end=jstring(p);
        if (!end) return -1;
        struct span k={p,end};
        p=ws(end);
        if (*p++!=':') return -1;
        p=ws(p);
        end=value(p,0); if (!end || end>obj.b) return -1;
        if (keyeq(k,name)) {
            if (found) return -1;
            found=1; out->a=p;out->b=end;
        }
        p=ws(end);
        if (*p=='}') break;
        if (*p++!=',') return -1;
        p=ws(p);
    }
    return found;
}
static int is(struct span v,const char *s)
{
    return (size_t)(v.b-v.a)==strlen(s) && !memcmp(v.a,s,strlen(s));
}
int qs_metadata(const char *json,const char *game,unsigned *slot,int *locked)
{
    const char *start=ws(json), *end=value(start,0);
    if (!end || *ws(end)) return 0;
    struct span root={start,end}, info, entry, cursor, locks, lock;
    if (member(root,"info",&info)!=1 || *info.a!='{') return 0;
    int r=member(info,game,&entry);
    if (r<0) return 0;
    unsigned selected=1;
    int protected=0;
    if (r==1) {
        r=member(entry,"cursor",&cursor);
        if (r<0) return 0;
        if (r==1) {
            if (cursor.b-cursor.a!=1 || *cursor.a<'1' || *cursor.a>'4') return 0;
            selected=(unsigned)(*cursor.a-'0');
        }
        r=member(entry,"locked",&locks);
        if (r<0) return 0;
        if (r==1) {
            char key[]={'_', (char)('0'+selected),0};
            r=member(locks,key,&lock);
            if (r<0) return 0;
            if (r==1) {
                if (is(lock,"true")) protected=1;
                else if (!is(lock,"false")) return 0;
            }
        }
    }
    *slot=selected;*locked=protected;
    return 1;
}
int qs_current_slot(const char *game_dir,unsigned *slot,int *locked)
{
    const char *slash=strrchr(game_dir,'/');
    if (!slash || !slash[1]) return 0;
    char path[QS_PATH];
    int n=snprintf(path,sizeof path,"%.*s/home-menu/save/system-save.json/data",
                   (int)(slash-game_dir),game_dir);
    if (n<0 || (size_t)n>=sizeof path) return 0;
    const size_t cap=512*1024;
    char *buf=malloc(cap+1); if (!buf) return 0;
    FILE *f=fopen(path,"rb");
    if (!f) { free(buf);return 0; }
    size_t len=fread(buf,1,cap,f);
    int ok=!ferror(f) && len<cap && !memchr(buf,'\0',len);
    fclose(f);
    buf[len]=0;
    ok=ok && qs_metadata(buf,slash+1,slot,locked);
    free(buf);return ok;
}
static int join(char *out,size_t cap,const char *dir,const char *name)
{
    int n=snprintf(out,cap,"%s/%s",dir,name);
    return n>=0 && (size_t)n<cap;
}
int qs_sync_dir(const char *path)
{
    int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if (fd<0) return 0;
    int ok=fsync(fd)==0;
    if (close(fd)) ok=0;
    return ok;
}
int qs_sync_file(const char *path)
{
    int fd=open(path,O_RDONLY|O_NOFOLLOW);
    if (fd<0) return 0;
    int ok=fsync(fd)==0;
    if (close(fd)) ok=0;
    return ok;
}
int qs_write(const char *path,const void *data,size_t size)
{
    FILE *f=fopen(path,"wb");
    if (!f) return 0;
    int ok=fwrite(data,1,size,f)==size;
    if (fflush(f)) ok=0;
    if (fsync(fileno(f))) ok=0;
    if (fclose(f)) ok=0;
    if (!ok) unlink(path);
    return ok;
}
int qs_stage(const char *game_dir,char *stage,size_t cap)
{
    /* First-ever save: Clover may not have created the title directory yet. */
    if (mkdir(game_dir,0700) && errno!=EEXIST) return 0;
    if (!join(stage,cap,game_dir,".qsave-stage-XXXXXX") || !mkdtemp(stage)) return 0;
    char rollback[QS_PATH];
    if (join(rollback,sizeof rollback,stage,"rollback") && mkdir(rollback,0700)==0) return 1;
    rmdir(stage);return 0;
}
/* Only remove directories composed of recognized suspend-point files.
 * Never follow an unexpected directory or recursively erase unknown data. */
static int known_name(const char *name,int rollback)
{
    if (!strcmp(name,".") || !strcmp(name,"..")) return 1;
    if (!rollback)
        return !strcmp(name,"rollback") || !strcmp(name,"state.png") ||
               !strcmp(name,"state.time");
    if (!strcmp(name,"sram.hash") || !strcmp(name,"nes-rewind")) return 1;
    return name[0]>='0' && name[0]<='5' &&
           (!strcmp(name+1,".break") || !strcmp(name+1,".inputs"));
}
static int known_dir(const char *dir,int rollback)
{
    int fd=open(dir,O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if (fd<0) return errno==ENOENT;
    DIR *d=fdopendir(fd);
    if (!d) {close(fd);return 0;}
    struct dirent *e; int ok=1;
    for (;;) {
        errno=0;e=readdir(d);if(!e) {if(errno)ok=0;break;}
        if(!known_name(e->d_name,rollback)) {ok=0;break;}
    }
    closedir(d);
    return ok;
}
/* Recognize only the precise layouts written by our NES recorder.
 * Never recursively remove unknown data, even in an old slot backup.
 * kind 0: nes-rewind, 1: cache, 2: cuts. */
static int rewind_file(const char *name,int kind)
{
    if(kind==0)return !strcmp(name,"capture.inputs") || !strcmp(name,"start.time") ||
        !strcmp(name,"origin.frame") || !strcmp(name,"origin.time");
    const char *p=name;
    if(kind==1){
        while(digit(*p))++p;
        return p>name && p-name<=10 && !strcmp(p,".checkpoint");
    }
    for(unsigned i=0;i<40;++i)if(hexval(*p++)<0)return 0;
    if(*p++!='_')return 0;
    const char *first=p;
    while(digit(*p))++p;
    return p>first && p-first<=10 &&
        (!strcmp(p,".inputs") || !strcmp(p,".inputs.state"));
}
static int rewind_tree(const char *path,int kind,int remove)
{
    int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    if(fd<0)return errno==ENOENT;
    DIR *d=fdopendir(fd);
    if(!d){close(fd);return 0;}
    struct dirent *e;
    int ok=1;
    for(;;){
        errno=0;e=readdir(d);
        if(!e){if(errno)ok=0;break;}
        const char *n=e->d_name;
        if(!strcmp(n,".") || !strcmp(n,".."))continue;
        int sub=kind==0 && !strcmp(n,"cache")?1:
            kind==0 && !strcmp(n,"cuts")?2:0;
        if(sub){
            char next[QS_PATH];
            if(!join(next,sizeof next,path,n) || !rewind_tree(next,sub,remove)){
                ok=0;break;
            }
        }else{
            if(!rewind_file(n,kind)){ok=0;break;}
            /* Refuse links, directory impostors, and non-seekable files.
               Avoid the newer glibc stat ABI on the ARM toolchain. */
            int f=openat(fd,n,O_RDONLY|O_NONBLOCK|O_NOFOLLOW);
            char byte;
            if(f<0){ok=0;break;}
            int valid=lseek(f,0,SEEK_END)>=0 && lseek(f,0,SEEK_SET)==0 &&
                read(f,&byte,1)>=0;
            close(f);
            if(!valid || (remove && unlinkat(fd,n,0))){ok=0;break;}
        }
    }
    closedir(d);
    if(remove && ok && rmdir(path) && errno!=ENOENT)ok=0;
    return ok;
}
/* The caller owns a private scratch/volatile path. Delete only the
   known rewind files, never follow links or recursively remove unknown
   data. This is also used for the normal slot staging cleanup. */
int qs_discard_rewind(const char *directory)
{
    return rewind_tree(directory,0,0) && rewind_tree(directory,0,1);
}

/* A rewind preview only writes to its private copy. Publish native
   backing data after accepted live play exits normally. Atomic rename
   avoids truncating the original if the copy or power fails. */
int qs_publish_backing_file(const char *source,const char *game_dir)
{
    int in=open(source,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
    if(in<0)return errno==ENOENT?2:0;
    off_t size=lseek(in,0,SEEK_END);
    if(size<0 || size>16*1024*1024 || lseek(in,0,SEEK_SET)!=0){
        close(in);return 0;
    }
    char dest[QS_PATH],tmp[QS_PATH];
    if(!join(dest,sizeof dest,game_dir,"cartridge.sram") ||
       !join(tmp,sizeof tmp,game_dir,".rewind-sram-XXXXXX")){
        close(in);return 0;
    }
    if(mkdir(game_dir,0700) && errno!=EEXIST){close(in);return 0;}
    int old=open(dest,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
    if(old>=0){
        int ok=lseek(old,0,SEEK_END)>=0;
        close(old);
        if(!ok){close(in);return 0;}
    }else if(errno!=ENOENT){close(in);return 0;}
    int fd=mkstemp(tmp);
    if(fd<0){close(in);return 0;}
    unsigned char buf[4096];
    off_t left=size;
    int ok=1;
    while(left>0){
        size_t want=left>(off_t)sizeof buf?sizeof buf:(size_t)left;
        ssize_t n=read(in,buf,want);
        if(n<0 && errno==EINTR)continue;
        if(n<=0){ok=0;break;}
        size_t done=0;
        while(done<(size_t)n){
            ssize_t written=write(fd,buf+done,(size_t)n-done);
            if(written<0 && errno==EINTR)continue;
            if(written<=0){ok=0;break;}
            done+=(size_t)written;
        }
        if(!ok)break;
        left-=n;
    }
    if(ok){
        ssize_t n;
        do{n=read(in,buf,1);}while(n<0 && errno==EINTR);
        if(n!=0 || fsync(fd))ok=0;
    }
    close(in);
    if(close(fd))ok=0;
    if(!ok || rename(tmp,dest)){
        unlink(tmp);return 0;
    }
    return qs_sync_dir(game_dir)?1:-1;
}

int qs_discard(const char *directory)
{
    char sub[QS_PATH],p[QS_PATH],name[32],rewind[QS_PATH];
    if (!join(sub,sizeof sub,directory,"rollback") ||
        !join(rewind,sizeof rewind,sub,"nes-rewind") ||
        !known_dir(directory,0) || !known_dir(sub,1) ||
        !rewind_tree(rewind,0,0)) return 0;
    if(!rewind_tree(rewind,0,1))return 0;
    for(unsigned i=0;i<6;++i) {
        snprintf(name,sizeof name,"%u.break",i);
        if(!join(p,sizeof p,sub,name))return 0;
        if(unlink(p)&&errno!=ENOENT)return 0;
        snprintf(name,sizeof name,"%u.inputs",i);
        if(!join(p,sizeof p,sub,name))return 0;
        if(unlink(p)&&errno!=ENOENT)return 0;
    }
    if(!join(p,sizeof p,sub,"sram.hash"))return 0;
    if(unlink(p)&&errno!=ENOENT)return 0;
    if(rmdir(sub)&&errno!=ENOENT)return 0;
    if(!join(p,sizeof p,directory,"state.png"))return 0;
    if(unlink(p)&&errno!=ENOENT)return 0;
    if(!join(p,sizeof p,directory,"state.time"))return 0;
    if(unlink(p)&&errno!=ENOENT)return 0;
    return rmdir(directory)==0 || errno==ENOENT;
}
int qs_commit(const char *game_dir,unsigned slot,const char *stage)
{
    char target[QS_PATH],backup[QS_PATH],name[64],sub[QS_PATH];
    if (slot<1 || slot>4) return 0;
    snprintf(name,sizeof name,"suspendpoint%u",slot);
    if(!join(target,sizeof target,game_dir,name))return 0;
    snprintf(name,sizeof name,".qsave-backup-slot%u",slot);
    if(!join(backup,sizeof backup,game_dir,name) ||
       !join(sub,sizeof sub,stage,"rollback"))return 0;
    /* Preserve any backup left by an interrupted commit. */
    int fd=open(backup,O_RDONLY|O_NOFOLLOW|O_DIRECTORY);
    if(fd>=0){close(fd);return 0;}
    if(errno!=ENOENT)return 0;
    if (!qs_sync_dir(sub) || !qs_sync_dir(stage) || !qs_sync_dir(game_dir)) return 0;
    /* Re-read the lock & selection immediately before modifying the slot. */
    unsigned active=0;int locked=1;
    if (!qs_current_slot(game_dir,&active,&locked) || active!=slot || locked) return 0;
    fd=open(target,O_RDONLY|O_NOFOLLOW|O_DIRECTORY);
    int had_old=fd>=0;
    if(had_old)close(fd);
    else if(errno!=ENOENT)return 0;
    if(had_old) {
        if(mkdir(backup,0700))return 0;
        if(rename(target,backup)) {rmdir(backup);return 0;}
        if(!qs_sync_dir(game_dir))goto restore;
    }
    if(rename(stage,target))goto restore;
    if(!qs_sync_dir(game_dir))return -1; /* preserve backup */
    if(had_old) {
        /* If old slot has unrecognized files, leave it in backup. */
        if(qs_discard(backup)) (void)qs_sync_dir(game_dir);
        else return 2;
    }
    return 1;
restore:
    if(had_old) {
        /* If this fails, the intact backup stays at the named path. */
        if(!rename(backup,target)) (void)qs_sync_dir(game_dir);
    }
    return 0;
}
int qs_read_time(const char *game_dir,unsigned slot,uint32_t *seconds)
{
    char path[QS_PATH],name[48],buf[32];
    snprintf(name,sizeof name,"suspendpoint%u/state.time",slot);
    if(!join(path,sizeof path,game_dir,name))return 0;
    FILE *f=fopen(path,"rb");if(!f)return 0;
    size_t n=fread(buf,1,sizeof buf,f);
    int ok=!ferror(f)&&n>0&&n<sizeof buf&&!memchr(buf,'\0',n);
    fclose(f);if(!ok)return 0;buf[n]=0;
    const char *p=buf;uint64_t v=0;
    if(!digit(*p))return 0;
    while(digit(*p)){v=v*10+(unsigned)(*p++-'0');if(v>UINT32_MAX)return 0;}
    if(*ws(p))return 0;
    *seconds=(uint32_t)v;return 1;
}

int qs_game_directory_from_cmdline(const char *cmd,size_t n,const char *option,
                                   char *out,size_t cap)
{
    if(!n || cmd[n-1]!='\0') return 0;
    const char *sram = NULL;
    for (size_t i = 0; i < n; ) {
        size_t next = i + strlen(cmd+i) + 1;
        if (!strcmp(cmd+i, option)) {
            if(sram || next>=n) return 0;
            sram = cmd+next;
        }
        i = next;
    }
    if (!sram) return 0;
    static const char prefix[] = "/var/lib/clover/profiles/";
    if (strncmp(sram, prefix, sizeof prefix-1)) return 0;
    const char *p = sram + sizeof prefix-1;
    const char *profile = p;
    while (*p >= '0' && *p <= '9') ++p;
    if (p == profile || *p++ != '/') return 0;
    while (*p == '/') ++p;
    const char *game = p;
    if (strlen(game) != 11 + strlen("/cartridge.sram") ||
        strncmp(game, "CLV-", 4) || game[5] != '-' ||
        strcmp(game+11, "/cartridge.sram")) return 0;
    if (game[4] < 'A' || game[4] > 'Z') return 0;
    for (unsigned i = 6; i < 11; ++i)
        if (!((game[i] >= 'A' && game[i] <= 'Z') ||
              (game[i] >= '0' && game[i] <= '9'))) return 0;
    size_t len = (size_t)(game+11-sram);
    if (len >= cap) return 0;
    memcpy(out, sram, len); out[len] = 0;
    return 1;
}

static int game_directory(const char *option,char *out,size_t cap)
{
    char cmd[16384];
    FILE *f=fopen("/proc/self/cmdline","rb");
    if(!f)return 0;
    size_t n=fread(cmd,1,sizeof cmd,f);
    int ok=!ferror(f) && n<sizeof cmd;
    fclose(f);
    return ok && qs_game_directory_from_cmdline(cmd,n,option,out,cap);
}
int qs_game_directory(char *out,size_t cap)
{
    return game_directory("--sram-file",out,cap);
}
int qs_kachi_game_directory(char *out,size_t cap)
{
    /* Stock NES UI uses save.sram and a different slot layout. */
    return game_directory("--save-data-backing-file",out,cap);
}
static int check_file_header(const char *path,unsigned char *header,size_t len,
                             uint32_t min,uint32_t max)
{
    /* Reject symlinks and unseekable files before the native loader opens
       the state. Native Kachikachi performs its own payload hash check. */
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
    if(fd<0)return 0;
    /* Avoid modern ARM fstat symbol versions: a seekable file of bounded
       size with the expected header is sufficient for the native check.
       O_NONBLOCK avoids hanging on a FIFO; O_NOFOLLOW rejects symlinks. */
    off_t end=lseek(fd,0,SEEK_END);
    int ok=end>=0 && (uint64_t)end>min && (uint64_t)end<=max &&
        lseek(fd,0,SEEK_SET)==0 && read(fd,header,len)==(ssize_t)len;
    close(fd);
    return ok;
}
int qs_kachi_state_valid(const char *path,uint32_t capacity)
{
    unsigned char h[14];
    return check_file_header(path,h,sizeof h,54,capacity) &&
        !memcmp(h,"HANASTATEv001",sizeof h);
}
int qs_kachi_png_valid(const char *path)
{
    unsigned char h[24];
    static const unsigned char expected[24]={
        137,80,78,71,13,10,26,10,0,0,0,13,'I','H','D','R',
        0,0,1,0,0,0,0,240};
    return check_file_header(path,h,sizeof h,24,4*1024*1024) &&
        !memcmp(h,expected,sizeof h);
}
