/* v14: D-pad and shoulder legends, Canoe atlas and borderless fallback for NES rewind HUD. */
/* Native Kachikachi quick save/load for the SNES Clover menu.
 * ARM ET_EXEC profiles for the four verified NES and HVC payloads.
 * Reuses the native queued state save, explicit-path load and guest PNG.
 * Saves the selected unlocked slot via the shared staging/commit code.
 * Uses native input streams and checkpoints for rewind. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <dirent.h>
#include <fcntl.h>
#include "quick-slot.h"
#include "kachi-frames.h"

/* Kept in the dynamic symbol table so the launcher can reject a stale timer-only helper. */
int kachi_rewind_abi_v2(void) { return 2; }
#ifdef __arm__
extern void *kachi_dlsym(void *, const char *);
__asm__(".symver kachi_dlsym,dlsym@GLIBC_2.4");
#else
#define kachi_dlsym dlsym
#endif
static int kachi_poll(void *event)
{
    static int (*real_poll)(void *);
    if(!real_poll)real_poll=(int (*)(void *))kachi_dlsym(RTLD_NEXT,"SDL_PollEvent");
    return real_poll ? real_poll(event) : 0;
}
#ifdef __arm__
#define SAVE_REQUEST "/tmp/kachi-qsave.request"
#define LOAD_REQUEST "/tmp/kachi-qload.request"
#define LOG "/tmp/kachi-qsave.log"
extern int kachi_playtime_get(uint32_t *);
extern int kachi_playtime_set(uint32_t);
static int enabled, initialized, ready, waiting;
static unsigned rewind_fps=60,ring_period=600,ring_history=2400;
static unsigned wait_polls, selected_slot, identify_polls;
static uint32_t snapshot_time;
static char game[QS_PATH], stage[QS_PATH], state[QS_PATH], png[QS_PATH], timepath[QS_PATH];
static unsigned char *manager;
static uintptr_t load_method;
static void report(const char *msg, long value)
{
    FILE *f = fopen(LOG, "a");
    if (f) {
        fprintf(f, "%s %ld\n", msg, value);
        fclose(f);
    }
}
static int mapped(uintptr_t p, size_t size, int writable)
{
    FILE *f;
    char line[256], flags[5];
    unsigned long start, end;
    int ok = 0;
    if (!p || !size || p > UINTPTR_MAX-size) return 0;
    f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%lx-%lx %4s", &start, &end, flags)==3 &&
            p>=start && p+size<=end && flags[0]=='r' &&
            (!writable || flags[1]=='w')) {
            ok=1;
            break;
        }
    }
    fclose(f);
    return ok;
}
static uint32_t word(uintptr_t p)
{
    uint32_t value;
    memcpy(&value, (const void *)p, sizeof value);
    return value;
}
/* Both families use the same ARM object offsets. Code addresses, vtables
 * and the return addresses of the SDL/GL calls move together per build.
 * queue_save == 0 means the compiler inlined the save request. */
struct kachi_layout {
    uintptr_t app_vt, alt_vt, manager_vt, stream_vt;
    uintptr_t screenshot, f8, f9, queue_save, load_file, manager_kick, manager_slot;
    uintptr_t bind_upload, bind_draw, texture_upload, quad_upload, game_draw, overlay_draw, swap, key, set_input;
    uintptr_t cut_start, cut_finish, reset_capture, free_checkpoint, poll_a, poll_b;
    uintptr_t sram_gate, guest_unload;
    uint32_t screenshot_movw, reset_movw;
};
static const struct kachi_layout *layout;
static const struct kachi_layout nes_102_103 = {
    .app_vt=0x70a10u, .alt_vt=0x70ae0u, .manager_vt=0x67a58u, .stream_vt=0x66f40u,
    .screenshot=0x2a3ccu, .f8=0x371ccu, .f9=0x37218u, .queue_save=0x45238u,
    .load_file=0x446c0u, .manager_kick=0x15c88u, .manager_slot=0x35308u,
    .bind_upload=0x35808u, .bind_draw=0x248a0u, .texture_upload=0x35838u, .quad_upload=0x35dd0u, .game_draw=0x37674u, .overlay_draw=0x37838u, .swap=0x376c8u,
    .key=0x417f0u, .set_input=0x1bda4u, .cut_start=0x37dfcu, .cut_finish=0x40aa4u,
    .reset_capture=0x4036cu, .free_checkpoint=0x3c81cu, .poll_a=0x2c504u,
    .poll_b=0x2c5c8u, .sram_gate=0x58c84u, .guest_unload=0x62bbcu, .screenshot_movw=0xe30cadc0u, .reset_movw=0xe30c5dc0u,
};
static const struct kachi_layout hvc_105_nes_107 = {
    .app_vt=0x6b4b0u, .alt_vt=0x6a7a8u, .manager_vt=0x70a60u, .stream_vt=0x70650u,
    .screenshot=0x25a2cu, .f8=0x3782cu, .f9=0x37878u, .queue_save=0, .load_file=0x478b0u,
    .manager_kick=0x15bfcu, .manager_slot=0x35960u, .bind_upload=0x35e60u,
    .bind_draw=0x30d94u, .texture_upload=0x35e90u, .quad_upload=0x36428u, .game_draw=0x37cd4u, .overlay_draw=0x37e98u, .swap=0x37d28u, .key=0x55238u,
    .set_input=0x1bdd8u, .cut_start=0x3845cu, .cut_finish=0x544ecu,
    .reset_capture=0x5f594u, .free_checkpoint=0x3f264u, .poll_a=0x29800u,
    .poll_b=0x298c4u, .sram_gate=0x59720u, .guest_unload=0x64b48u, .screenshot_movw=0xe30caed4u, .reset_movw=0xe30c5ed4u,
};
static int screenshot(const char *path)
{
    /* Stock F7 and --save-screenshot-on-quit call
       screenshot(core, filename). Core is manager+8; the native
       routine reads the 256x240 palette-index framebuffer. */
    uintptr_t core=word((uintptr_t)manager+8);
    if(!mapped(core,5320,0)) {
        report("Unexpected screenshot core pointer",0);
        return 0;
    }
    uintptr_t pix=word(core+5316);
    if(!mapped(pix,256u*240u,0) ||
       !mapped(layout->screenshot,16,0) ||
       word(layout->screenshot)!=0xe92d4ff0u ||
       word(layout->screenshot+4)!=layout->screenshot_movw ||
       word(layout->screenshot+8)!=0xe340a009u ||
       word(layout->screenshot+12)!=0xe30124c4u) {
        report("Unexpected screenshot layout",0);
        return 0;
    }
    report("Calling native guest screenshot",0);
    ((void (*)(void *,const char *))(uintptr_t)layout->screenshot)((void *)core,path);
    return qs_kachi_png_valid(path) && qs_sync_file(path);
}
static int identify(uintptr_t app)
{
    uintptr_t vt, m, mvt;
    /* The two known application vtables share these F8/F9 methods. */
    if (!mapped(app,584,0)) return 0;
    vt=word(app);
    if (vt!=layout->app_vt && vt!=layout->alt_vt) {
        report("Unexpected application vtable", (long)vt);
        return 0;
    }
    if (!mapped(vt,156,0) || word(vt+148)!=layout->f8 ||
        word(vt+152)!=layout->f9) return 0;
    if (layout->queue_save && (!mapped(layout->queue_save,16,0) ||
        word(layout->queue_save)!=0xe92d4070u ||
        word(layout->queue_save+4)!=0xe1a06000u ||
        word(layout->queue_save+8)!=0xe5d04040u ||
        word(layout->queue_save+12)!=0xe3540000u)) return 0;
    m=word(app+120);
    if (!mapped(m,328,1)) return 0;
    mvt=word(m);
    if (mvt!=layout->manager_vt || !mapped(mvt,36,0)) {
        report("Unexpected state manager vtable", (long)mvt);
        return 0;
    }
    /* The F8 slot loader calls this virtual method
       with the manager and a fully qualified state pathname. */
    load_method=word(mvt+20);
    if (load_method!=layout->load_file || word(mvt+4)!=layout->manager_kick ||
        word(mvt+32)!=layout->manager_slot || !mapped(load_method,16,0)) return 0;
    manager=(unsigned char *)m;
    report("Application vtable", (long)vt);
    report("State manager vtable", (long)mvt);
    report("Native explicit-path loader", (long)load_method);
    report("Kachikachi quick save/load ready, PID", (long)getpid());
    return 1;
}
/* Confirm the whole on-disk executable once before using absolute
 * addresses; the known MD5 and this FNV fingerprint identify the same
 * exact file. The native vtable and function signatures are checked too. */
static const struct kachi_layout *supported_binary(void)
{
    FILE *f=fopen("/proc/self/exe","rb");
    if(!f)return 0;
    unsigned char buf[4096];
    size_t total=0,n;
    uint64_t h=UINT64_C(0xcbf29ce484222325);
    while((n=fread(buf,1,sizeof buf,f))!=0){
        total+=n;
        if(total>447104u)break;
        for(size_t j=0;j<n;++j)h=(h^buf[j])*UINT64_C(0x100000001b3);
    }
    int ok=!ferror(f) && total==447104u;
    fclose(f);
    if(!ok)return NULL;
    switch(h){
    case UINT64_C(0x534b7cd247be1268): /* NES 1.0.2 */
    case UINT64_C(0x880b63f8ba3b1538): /* NES 1.0.3 */
        return &nes_102_103;
    case UINT64_C(0x31d8765bd1e6efe8): /* HVC 1.0.5 */
    case UINT64_C(0x13ff6ec4a3047f44): /* NES 1.0.7 */
        return &hvc_105_nes_107;
    default:return NULL;
    }
}
/* Native ROM initialization deliberately zeros the backing-file enable
   flag when either input capture mode is selected. For live recordings
   only, retain the requested flag exactly as on an ordinary launch.
   This runs before main, before any guest or display thread exists.
   Replay must still start from its checkpoint, not the current SRAM. */
static void enable_recording_sram(void)
{
    char dir[QS_PATH];
    const char *ring=getenv("KACHI_RING_DIR");
    if(!ring || !*ring || getenv("KACHI_REPLAY_PROBE"))return;
    if(!qs_kachi_game_directory(dir,sizeof dir)){
        report("SRAM recording fix skipped: unexpected backing path",0);
        return;
    }
    static const uint32_t signature[]={
        0xe35b0000u, /* cmp r11,#0: native capture mode */
        0x13a0a000u, /* movne r10,#0: disable SRAM for capture */
        0x020aa001u, /* andeq r10,r10,#1: ordinary enable flag */
        0xe30b8b80u,0xe3408001u,0xe2890b6eu,
        0xe1a01004u,0xe2800fe1u,0xe7c9a008u
    };
    uintptr_t gate=layout->sram_gate;
    if(!mapped(gate,sizeof signature,0) ||
       memcmp((const void *)gate,signature,sizeof signature)){
        report("SRAM recording fix skipped: unexpected code",0);
        return;
    }
    long page_size=sysconf(_SC_PAGESIZE);
    if(page_size<=0){
        report("SRAM recording fix: invalid page size",0);
        return;
    }
    uintptr_t address=gate+4;
    uintptr_t page=address-address%(uintptr_t)page_size;
    if(mprotect((void *)page,(size_t)page_size,PROT_READ|PROT_WRITE)){
        report("SRAM recording fix: mprotect failed",errno);
        return;
    }
    /* andne r10,r10,#1: preserve opt-in rather than forcing on. */
    *(volatile uint32_t *)address=0x120aa001u;
    __builtin___clear_cache((char *)address,(char *)address+4);
    if(mprotect((void *)page,(size_t)page_size,PROT_READ|PROT_EXEC)){
        report("SRAM recording fix: cannot restore RX page",errno);
        /* Do not run an emulator with an inaccessible code page. */
        _exit(1);
    }
    report("Native SRAM enabled for live recording, PID",getpid());
}
/* Initialize before SDL starts the display thread. The launcher also
 * preloads the library in shell processes, which must just pass through. */
__attribute__((constructor))
static void select_layout(void)
{
    char exe[512];
    ssize_t n=readlink("/proc/self/exe",exe,sizeof exe-1);
    if(n<=0 || n==(ssize_t)(sizeof exe-1))return;
    exe[n]=0;
    const char *name=strrchr(exe,'/');
    if(!name || strcmp(name+1,"kachikachi"))return;
    layout=supported_binary();
    if(layout){
        enable_recording_sram();
        kachi_frame_configure();
    }
    if(!layout)report("Unsupported Kachikachi executable; shortcuts disabled, PID",getpid());
    else report(layout==&nes_102_103 ? "NES 1.0.2/1.0.3 layout, PID" :
                "HVC 1.0.5/NES 1.0.7 layout, PID",getpid());
}
static int join(char *out,size_t cap,const char *dir,const char *name)
{
    int n=snprintf(out,cap,"%s/%s",dir,name);
    return n>=0 && (size_t)n<cap;
}
static int ring_available(uintptr_t app);
static int ring_export_save(uintptr_t app,const char *stage_dir);
static void ring_after_load(uintptr_t app,uint32_t seconds,uint32_t before);
static void ring_tick(uintptr_t app,const char *dir);
static int rewind_game_directory(void);
static int ring_resume(uintptr_t app,uintptr_t rec,uint32_t seconds);
static void ring_fallback(uintptr_t app);
static int recorder_available(uintptr_t app)
{
    if(!mapped(app,584,0))return 0;
    uintptr_t recorder=word(app+580);
    return mapped(recorder,8,0) && (word(recorder+4)==0 || ring_available(app));
}
static void finish_save(uintptr_t app)
{
    int ok=qs_kachi_state_valid(state,word((uintptr_t)manager+16)) &&
        qs_sync_file(state) && screenshot(png);
    char timebuf[16];
    int n=snprintf(timebuf,sizeof timebuf,"%u",snapshot_time);
    ok=ok && n>0 && (size_t)n<sizeof timebuf &&
        qs_write(timepath,timebuf,(size_t)n);
    if(ok && getenv("KACHI_RING_DIR") && !ring_available(app)){
        report("Quick save rewind became unavailable; preserving old slot",selected_slot);
        ok=0;
    }
    if(ok && ring_available(app)){
        if(!ring_export_save(app,stage)){
            report("Quick save rewind export failed; preserving old slot",selected_slot);
            ok=0;
        }
    }
    if(ok){
        int rc=qs_commit(game,selected_slot,stage);
        if(rc>0){
            report("Quick save complete, slot",selected_slot);
            report("Snapshot playtime seconds",snapshot_time);
            if(rc==2)report("Previous slot retained in .qsave-backup-slotN-*",selected_slot);
            return;
        }
        if(rc==-1){
            report("Quick save visible but disk sync failed; backup retained, slot",selected_slot);
            return;
        }
        report("Commit refused/failed; old slot preserved or in .qsave-backup-slotN-*",selected_slot);
    }
    (void)qs_discard(stage);
    report("Quick save not committed",selected_slot);
}
/* On HVC 1.0.5 / NES 1.0.7 the quit handler builds the request inline.
 * Reproduce only its running-VM path on the emulator thread. The manager
 * still writes the state and clears the pending flag at its safe point. */
static int queue_running_save(unsigned char *m,const char *path)
{
    size_t n=strlen(path);
    if(!n || n>=256 || !mapped((uintptr_t)m,380,1) ||
       word((uintptr_t)m)!=layout->manager_vt ||
       !mapped(layout->manager_vt,8,0) ||
       word(layout->manager_vt+4)!=layout->manager_kick ||
       !mapped(layout->manager_kick,16,0) ||
       word((uintptr_t)m+4)!=2 || m[64])return 0;
    memcpy(m+66,path,n+1);
    m[64]=1; /* pending */
    m[65]=1; /* running when requested */
    if(!m[32]){
        m[32]=1;
        ((void (*)(void *))layout->manager_kick)(m);
    }
    return 1;
}
static void queue_save(unsigned slot)
{
    uint32_t now;
    if(!kachi_playtime_get(&now) || !qs_stage(game,stage,sizeof stage)){
        report("Cannot stage suspend point or get playtime",slot);
        return;
    }
    if(!join(state,sizeof state,stage,"rollback/0.break") ||
       !join(png,sizeof png,stage,"state.png") ||
       !join(timepath,sizeof timepath,stage,"state.time") ||
       strlen(state)>=256){
        (void)qs_discard(stage);
        report("Suspend point path too long",slot);
        return;
    }
    selected_slot=slot;
    snapshot_time=now;
    report("Queuing native save, slot",slot);
    if(layout->queue_save){
        ((void (*)(void *,const char *))layout->queue_save)(manager,state);
    }else if(!queue_running_save(manager,state)){
        report("Native save refused: unexpected manager or VM not running",slot);
        (void)qs_discard(stage);
        return;
    }
    waiting=1;
    wait_polls=0;
}
static void load_slot(uintptr_t app,unsigned slot)
{
    char path[QS_PATH], name[32];
    uint32_t seconds;
    snprintf(name,sizeof name,"suspendpoint%u/rollback/0.break",slot);
    if(!join(path,sizeof path,game,name) || !qs_read_time(game,slot,&seconds) ||
       !qs_kachi_state_valid(path,word((uintptr_t)manager+16))){
        report("No valid NES suspend point or playtime in slot",slot);
        return;
    }
    uint32_t before=ring_available(app)?word(app+628):UINT32_MAX;
    report("Calling native live load, slot",slot);
    int rc=((int (*)(void *,const char *))load_method)(manager,path);
    report("Native live load returned",rc);
    if(rc!=1)return;
    if(kachi_playtime_set(seconds))report("Restored playtime seconds",seconds);
    else report("State restored but playtime reset failed",slot);
    ring_after_load(app,seconds,before);
    report("Quick load complete, slot",slot);
}
static void poll_actions(uintptr_t app)
{
    /* Keep the shortcut latch updated even while a native save is queued.
       Do not allow a subsequent quick load to race an incomplete write. */
    enum qs_action action=qs_poll_shortcut();
    if(waiting){
        if(!*(volatile unsigned char *)(manager+64)){
            waiting=0;
            finish_save(app);
        }else{
            if(action!=QS_NONE)report("Shortcut ignored: native save pending",action);
            if(wait_polls<600 && ++wait_polls==600)
                report("Native save still pending; leaving stage intact",selected_slot);
            return;
        }
        if(action!=QS_NONE)report("Shortcut ignored: save just completed",action);
        return;
    }
    if(unlink(SAVE_REQUEST)==0)action=QS_SAVE;
    else if(unlink(LOAD_REQUEST)==0)action=QS_LOAD;
    if(action==QS_NONE)return;
    if(!recorder_available(app) || *(volatile unsigned char *)(manager+64)){
        report("Shortcut ignored: native capture/replay or save active",action);
        return;
    }
    unsigned slot=0;
    int locked=1;
    if(!qs_current_slot(game,&slot,&locked)){
        report("Refusing: cannot determine active slot/lock",0);
        return;
    }
    report(action==QS_SAVE?"Quick save requested, slot":"Quick load requested, slot",slot);
    if(action==QS_SAVE){
        if(locked){report("Quick save refused: slot locked",slot);return;}
        queue_save(slot);
    }else load_slot(app,slot);
}

/* Development-only test, enabled by KACHI_REPLAY_PROBE=1 for a single
 * replay launch. No slot writes or persistent configuration changes.
 * The emulator is fingerprinted by the existing v7 checks before use.
 * Calls the native keyboard handler on the same main SDL poll boundary. */
#define REPLAY_LOG "/tmp/kachi-replay-probe.log"
#define REPLAY_PREV "/tmp/kachi-replay-prev.request"
#define REPLAY_NEXT "/tmp/kachi-replay-next.request"
#define REPLAY_PAUSE "/tmp/kachi-replay-pause.request"
#define REPLAY_RESUME "/tmp/kachi-replay-resume.request"
#define REPLAY_STATUS "/tmp/kachi-replay-status.request"
#define REPLAY_FRAME 628u
#define REPLAY_APP_MODE 620u
#define REPLAY_RECORDER 580u
#define REPLAY_INPUT_OBJ 584u
#define REPLAY_CACHE_COUNT 644u
static int replay_started, replay_finished, replay_paused;
static int replay_pad_armed, replay_cancelled;
static unsigned resume_mask;
static uint32_t replay_frames, replay_base_time;
/* Native guest texture uploader and renderer use separate threads.
   Track the last completed guest upload, and freeze only the selection
   of the displayed texture while paused, never the GL upload itself.
   Exact call sites are tied to supported_binary() above. */
static unsigned display_active, display_paused, upload_texture, latest_texture;
static unsigned display_frame,display_epoch,display_draws,display_uploads,display_substitutions;
static unsigned display_wait_step;
static unsigned hud_total_frames,hud_base_seconds,hud_frames_per_second;
#define DISPLAY_SETTLE_PASSES 3u
/* Owned solely by the renderer. The poll thread publishes a new epoch
   whenever replay changes frame or run/pause state. */
struct display_gate {
    unsigned epoch, passes;
    int engaged;
};
static int display_present(struct display_gate *gate,int paused,unsigned epoch)
{
    if(!paused){
        gate->engaged=0;
        return 1;
    }
    if(!gate->engaged || gate->epoch!=epoch){
        gate->engaged=1;
        gate->epoch=epoch;
        gate->passes=0;
    }
    if(gate->passes>=DISPLAY_SETTLE_PASSES)return 0;
    ++gate->passes;
    /* Draw the first two passes to the backbuffer without presenting
       them. Present only the third, then freeze that image. */
    return gate->passes==DISPLAY_SETTLE_PASSES;
}
static void display_log(const char *label,unsigned caller,unsigned presented)
{
    FILE *f=fopen(REPLAY_LOG,"a");
    if(!f)return;
    fprintf(f,"%s: caller=0x%x frame=%u paused=%u epoch=%u swaps=%u draws=%u uploads=%u replacements=%u latest=%u\n",
        label,caller,
        __atomic_load_n(&display_frame,__ATOMIC_ACQUIRE),
        __atomic_load_n(&display_paused,__ATOMIC_ACQUIRE),
        __atomic_load_n(&display_epoch,__ATOMIC_ACQUIRE),presented,
        __atomic_load_n(&display_draws,__ATOMIC_RELAXED),
        __atomic_load_n(&display_uploads,__ATOMIC_RELAXED),
        __atomic_load_n(&display_substitutions,__ATOMIC_RELAXED),
        __atomic_load_n(&latest_texture,__ATOMIC_ACQUIRE));
    fclose(f);
}
#define GL_TEXTURE_2D 0x0de1u
__attribute__((noinline))
void glBindTexture(unsigned target,unsigned texture)
{
    typedef void (*bind_fn)(unsigned,unsigned);
    static bind_fn cached;
    bind_fn real=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
    if(!real){
        real=(bind_fn)kachi_dlsym(RTLD_NEXT,"glBindTexture");
        if(!real)return;
        __atomic_store_n(&cached,real,__ATOMIC_RELEASE);
    }
    uintptr_t caller=(uintptr_t)__builtin_return_address(0);
    if(layout && target==GL_TEXTURE_2D && __atomic_load_n(&display_active,__ATOMIC_ACQUIRE)){
        if(caller==layout->bind_upload){
            __atomic_store_n(&upload_texture,texture,__ATOMIC_RELEASE);
        }else if(caller==layout->bind_draw){
            __atomic_add_fetch(&display_draws,1,__ATOMIC_RELAXED);
            if(__atomic_load_n(&display_paused,__ATOMIC_ACQUIRE)){
                unsigned last=__atomic_load_n(&latest_texture,__ATOMIC_ACQUIRE);
                if(last && texture!=last){
                    texture=last;
                    __atomic_add_fetch(&display_substitutions,1,__ATOMIC_RELAXED);
                }
            }
        }
    }
    real(target,texture);
}
__attribute__((noinline))
void glTexImage2D(unsigned target,int level,int internalformat,int width,int height,
                  int border,unsigned format,unsigned type,const void *pixels)
{
    typedef void (*image_fn)(unsigned,int,int,int,int,int,unsigned,unsigned,const void *);
    static image_fn cached;
    image_fn real=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
    if(!real){
        real=(image_fn)kachi_dlsym(RTLD_NEXT,"glTexImage2D");
        if(!real)return;
        __atomic_store_n(&cached,real,__ATOMIC_RELEASE);
    }
    uintptr_t caller=(uintptr_t)__builtin_return_address(0);
    real(target,level,internalformat,width,height,border,format,type,pixels);
    if(layout && target==GL_TEXTURE_2D && level==0 && caller==layout->texture_upload)
        kachi_frame_sample(width,height,format,type,pixels);
    if(layout && target==GL_TEXTURE_2D && caller==layout->texture_upload &&
       __atomic_load_n(&display_active,__ATOMIC_ACQUIRE)){
        unsigned tex=__atomic_load_n(&upload_texture,__ATOMIC_ACQUIRE);
        if(tex)__atomic_store_n(&latest_texture,tex,__ATOMIC_RELEASE);
        __atomic_add_fetch(&display_uploads,1,__ATOMIC_RELAXED);
    }
}
/* Both verified layouts upload the game rectangle as four interleaved
 * XY/UV vertices. Capture only that native quad, never other VBO uploads. */
__attribute__((noinline))
void glBufferData(unsigned target,intptr_t size,const void *data,unsigned usage)
{
    typedef void (*buffer_fn)(unsigned,intptr_t,const void *,unsigned);
    static buffer_fn cached;
    buffer_fn real=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
    if(!real){
        real=(buffer_fn)kachi_dlsym(RTLD_NEXT,"glBufferData");
        if(!real)return;
        __atomic_store_n(&cached,real,__ATOMIC_RELEASE);
    }
    if(layout && target==0x8892u && size==64 && data &&
       (uintptr_t)__builtin_return_address(0)==layout->quad_upload)
        kachi_frame_quad(data);
    real(target,size,data,usage);
}
/* Only the actual guest draw (tail-called by the native renderer) and
 * its optional TV overlay are fitted. Restore the viewport immediately;
 * rewind, other UI draws and the emulator's game VBO stay untouched. */
__attribute__((noinline))
void glDrawArrays(unsigned mode,int first,int count)
{
    typedef void (*draw_fn)(unsigned,int,int);
    static draw_fn cached;
    draw_fn real=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
    if(!real){
        real=(draw_fn)kachi_dlsym(RTLD_NEXT,"glDrawArrays");
        if(!real)return;
        __atomic_store_n(&cached,real,__ATOMIC_RELEASE);
    }
    uintptr_t caller=(uintptr_t)__builtin_return_address(0);
    int viewport[4];
    int fitted=layout && mode==5 && first==0 && count==4 &&
        (caller==layout->game_draw || caller==layout->overlay_draw) &&
        !__atomic_load_n(&display_active,__ATOMIC_ACQUIRE) &&
        kachi_frame_begin_guest(viewport);
    real(mode,first,count);
    if(fitted)kachi_frame_end_guest(viewport);
}
/* PNG atlas and fallback GLES2 rewind HUD.
 * Compiled inside the preload, never links to a newer GLES or SDL ABI.
 * A single small draw batch is issued before a real replay presentation.
 * All modified GL state is restored before returning to the native renderer.
 */
struct hud_api {
    void (*GetIntegerv)(unsigned,int *);
    void (*GetBooleanv)(unsigned,unsigned char *);
    unsigned char (*IsEnabled)(unsigned);
    void (*Enable)(unsigned);
    void (*Disable)(unsigned);
    void (*ColorMask)(unsigned char,unsigned char,unsigned char,unsigned char);
    void (*Viewport)(int,int,int,int);
    void (*BindFramebuffer)(unsigned,unsigned);
    unsigned (*CreateShader)(unsigned);
    void (*ShaderSource)(unsigned,int,const char *const *,const int *);
    void (*CompileShader)(unsigned);
    void (*GetShaderiv)(unsigned,unsigned,int *);
    void (*DeleteShader)(unsigned);
    unsigned (*CreateProgram)(void);
    void (*AttachShader)(unsigned,unsigned);
    void (*BindAttribLocation)(unsigned,unsigned,const char *);
    void (*LinkProgram)(unsigned);
    void (*GetProgramiv)(unsigned,unsigned,int *);
    void (*DeleteProgram)(unsigned);
    void (*UseProgram)(unsigned);
    void (*GenBuffers)(int,unsigned *);
    void (*BindBuffer)(unsigned,unsigned);
    void (*BufferData)(unsigned,intptr_t,const void *,unsigned);
    void (*EnableVertexAttribArray)(unsigned);
    void (*DisableVertexAttribArray)(unsigned);
    void (*VertexAttribPointer)(unsigned,int,unsigned,unsigned char,int,const void *);
    void (*GetVertexAttribiv)(unsigned,unsigned,int *);
    void (*GetVertexAttribPointerv)(unsigned,unsigned,void **);
    void (*DrawArrays)(unsigned,int,int);
};
static struct hud_api hg;
static unsigned hud_program,hud_buffer;
static int hud_loaded,hud_failed,hud_announced;
static void *hud_context;
static void hud_message(const char *message)
{
    FILE *f=fopen(REPLAY_LOG,"a");
    if(f){fprintf(f,"%s\n",message);fclose(f);}
}
static int hud_resolve(void)
{
    if(hud_loaded)return !hud_failed;
    hud_loaded=1;
#define HG(name) do { \
    hg.name=(__typeof__(hg.name))kachi_dlsym(RTLD_NEXT,"gl" #name); \
    if(!hg.name){hud_failed=1;hud_message("Rewind HUD unavailable: gl" #name);return 0;} \
} while(0)
    HG(GetIntegerv);HG(GetBooleanv);HG(IsEnabled);HG(Enable);HG(Disable);HG(ColorMask);
    HG(Viewport);HG(BindFramebuffer);HG(CreateShader);HG(ShaderSource);HG(CompileShader);
    HG(GetShaderiv);HG(DeleteShader);HG(CreateProgram);HG(AttachShader);HG(BindAttribLocation);
    HG(LinkProgram);HG(GetProgramiv);HG(DeleteProgram);HG(UseProgram);HG(GenBuffers);
    HG(BindBuffer);HG(BufferData);HG(EnableVertexAttribArray);HG(DisableVertexAttribArray);
    HG(VertexAttribPointer);HG(GetVertexAttribiv);HG(GetVertexAttribPointerv);HG(DrawArrays);
#undef HG
    return 1;
}
static unsigned hud_shader(unsigned type,const char *source)
{
    unsigned shader=hg.CreateShader(type);
    int ok=0;
    if(!shader)return 0;
    hg.ShaderSource(shader,1,&source,NULL);
    hg.CompileShader(shader);
    hg.GetShaderiv(shader,0x8b81,&ok); /* GL_COMPILE_STATUS */
    if(!ok){hg.DeleteShader(shader);return 0;}
    return shader;
}
static int hud_initialize(void *context)
{
    if(!hud_resolve() || !context)return 0;
    if(context==hud_context && hud_program && hud_buffer)return 1;
    /* An EGL context change invalidates the old objects. Never delete
       another context's resources. */
    if(context!=hud_context){
        hud_context=context;
        hud_program=0;hud_buffer=0;
    }
    if(hud_failed)return 0;
    static const char vs[]=
        "attribute vec3 v; varying lowp vec4 c;"
        "void main(){gl_Position=vec4(v.xy,0.0,1.0);"
        "if(v.z<0.0){highp float rgb=-v.z;"
        "c=vec4(mod(floor(vec3(rgb/65536.0,rgb/256.0,rgb)),256.0)/255.0,1.0);}"
        "else if(v.z<0.5)c=vec4(0.0,0.0,0.0,1.0);"
        "else if(v.z<1.5)c=vec4(0.96,0.97,0.98,1.0);"
        "else if(v.z<2.5)c=vec4(0.29,0.80,0.86,1.0);"
        "else if(v.z<3.5)c=vec4(0.46,0.53,0.62,1.0);"
        "else c=vec4(0.12,0.18,0.25,1.0);}";
    static const char fs[]=
        "precision mediump float; varying lowp vec4 c;"
        "void main(){gl_FragColor=c;}";
    unsigned vert=hud_shader(0x8b31,vs),frag=hud_shader(0x8b30,fs);
    int ok=0;
    if(vert && frag){
        hud_program=hg.CreateProgram();
        if(hud_program){
            hg.AttachShader(hud_program,vert);hg.AttachShader(hud_program,frag);
            hg.BindAttribLocation(hud_program,0,"v");
            hg.LinkProgram(hud_program);
            hg.GetProgramiv(hud_program,0x8b82,&ok); /* GL_LINK_STATUS */
        }
    }
    if(vert)hg.DeleteShader(vert);
    if(frag)hg.DeleteShader(frag);
    if(!ok){
        if(hud_program)hg.DeleteProgram(hud_program);
        hud_program=0;hud_failed=1;
        hud_message("Rewind HUD unavailable: GLES2 shader compilation/link failed");
        return 0;
    }
    hg.GenBuffers(1,&hud_buffer);
    if(!hud_buffer){
        hg.DeleteProgram(hud_program);hud_program=0;hud_failed=1;
        hud_message("Rewind HUD unavailable: could not allocate vertex buffer");
        return 0;
    }
    if(!hud_announced){hud_announced=1;hud_message("Rewind HUD ready");}
    return 1;
}

/* 5x7 bitmap alphabet designed for the overlay, not copied from the stock UI.
   Each row contains five low-order bits. Adjacent pixels in a row become
   one rectangle, keeping the number of vertices small. */
static const unsigned char hud_font[39][7]={
    {14,17,17,31,17,17,17}, /* A */
    {30,17,17,30,17,17,30}, /* B */
    {14,17,16,16,16,17,14},
    {30,17,17,17,17,17,30},
    {31,16,16,30,16,16,31},
    {31,16,16,30,16,16,16},
    {14,17,16,23,17,17,15},
    {17,17,17,31,17,17,17},
    {14,4,4,4,4,4,14},
    {7,2,2,2,18,18,12},
    {17,18,20,24,20,18,17},
    {16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17},
    {17,25,21,19,17,17,17},
    {14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16},
    {14,17,17,17,21,18,13},
    {30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30},
    {31,4,4,4,4,4,4},
    {17,17,17,17,17,17,14},
    {17,17,17,17,17,10,4},
    {17,17,17,21,21,27,17},
    {17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4},
    {31,1,2,4,8,16,31},
    {14,17,19,21,25,17,14}, /* 0 */
    {4,12,4,4,4,4,14},
    {14,17,1,2,4,8,31},
    {30,1,1,14,1,1,30},
    {2,6,10,18,31,2,2},
    {31,16,16,30,1,1,30},
    {14,16,16,30,17,17,14},
    {31,1,2,4,8,8,8},
    {14,17,17,14,17,17,14},
    {14,17,17,15,1,1,14},
    {0,4,4,0,4,4,0}, /* : */
    {0,0,0,0,0,4,4}, /* . */
    {1,1,2,4,8,16,16} /* / */
};
enum {HUD_BG,HUD_WHITE,HUD_ACCENT,HUD_MUTED,HUD_BORDER};
struct hud_vertex {float x,y,c;};
#define HUD_MAX_VERTS 24576u
static struct hud_vertex hud_verts[HUD_MAX_VERTS];
static unsigned hud_count;
static void hud_rect(int x,int y,int w,int h,float color)
{
    if(w<=0 || h<=0 || x<0 || y<0 || x+w>1280 || y+h>720 ||
       hud_count>HUD_MAX_VERTS-6)return;
    float l=(float)x/640.0f-1.0f,r=(float)(x+w)/640.0f-1.0f;
    float t=1.0f-(float)y/360.0f,b=1.0f-(float)(y+h)/360.0f;
    const struct hud_vertex v[6]={{l,t,color},{l,b,color},{r,t,color},
                                  {r,t,color},{l,b,color},{r,b,color}};
    memcpy(hud_verts+hud_count,v,sizeof v);hud_count+=6;
}
static const unsigned char *hud_glyph(char c)
{
    if(c>='A' && c<='Z')return hud_font[(unsigned)(c-'A')];
    if(c>='0' && c<='9')return hud_font[26u+(unsigned)(c-'0')];
    if(c==':')return hud_font[36];
    if(c=='.')return hud_font[37];
    if(c=='/')return hud_font[38];
    return NULL;
}
static void hud_text_scaled(int x,int y,const char *text,int sx,int sy,unsigned color)
{
    for(;*text;++text,x+=6*sx){
        const unsigned char *g=hud_glyph(*text);
        if(!g)continue;
        for(int row=0;row<7;++row){
            int start=-1;
            for(int col=0;col<=5;++col){
                int set=col<5 && (g[row]&(1u<<(4-col)));
                if(set && start<0)start=col;
                else if(!set && start>=0){
                    hud_rect(x+start*sx,y+row*sy,(col-start)*sx,sy,color);
                    start=-1;
                }
            }
        }
    }
}
static void hud_center_scaled(int x,int y,int width,const char *text,int sx,int sy,unsigned color)
{
    int tw=(int)strlen(text)*6*sx-sx;
    if(tw>width)return;
    hud_text_scaled(x+(width-tw)/2,y,text,sx,sy,color);
}
static void hud_center(int x,int y,int width,const char *text,int scale,unsigned color)
{
    hud_center_scaled(x,y,width,text,scale,scale,color);
}
static void hud_chevron(int cx,int cy,int right)
{
    /* Single large original chevron with no surrounding card. */
    for(int i=-4;i<=4;++i){
        int distance=i<0?-i:i;
        int dx=right?18-6*distance:6*distance-18;
        hud_rect(cx+dx-5,cy+i*6,10,6,HUD_WHITE);
    }
}
/* Fractional horizontal scaling for narrow letterbox text, rounded
   onto physical pixels. A normal-height 14px legend fits the 5% safe
   region without the excessively tall/narrow appearance of 21px. */
static void hud_text_quarters(int x,int y,const char *text,int sx4,int sy)
{
    int x4=x*4;
    for(;*text;++text,x4+=6*sx4){
        const unsigned char *g=hud_glyph(*text);
        if(!g)continue;
        for(int row=0;row<7;++row){
            int start=-1;
            for(int col=0;col<=5;++col){
                int set=col<5 && (g[row]&(1u<<(4-col)));
                if(set && start<0)start=col;
                else if(!set && start>=0){
                    int l=(x4+sx4*start)/4;
                    int r=(x4+sx4*col)/4;
                    hud_rect(l,y+row*sy,r-l,sy,HUD_WHITE);
                    start=-1;
                }
            }
        }
    }
}
static void hud_timer(char out[16],unsigned base,unsigned frame,unsigned fps)
{
    if(!fps)fps=60;
    uint64_t cs=(uint64_t)base*100+(uint64_t)frame*100/fps;
    uint64_t sec=cs/100;
    if(sec<6000)
        snprintf(out,16,"%02u:%02u.%02u",(unsigned)(sec/60),
                 (unsigned)(sec%60),(unsigned)(cs%100));
    else
        snprintf(out,16,"%02u:%02u:%02u",(unsigned)((sec/3600)%100),
                 (unsigned)((sec/60)%60),(unsigned)(sec%60));
}
/* Coordinates from the supplied Canoe ui.json. Keep edited PNGs in the
   same 122x848 layout. png_image v1 is the public libpng16 simplified ABI.
   Resolve it lazily, so the preload also works in processes without PNG. */
struct hud_png {
    void *opaque;
    uint32_t version,width,height,format,flags,colormap_entries,warning_or_error;
    char message[64];
};
static unsigned char sheet[848][122][4];
static int sheet_status,sheet_overflow;
#ifndef HUD_OVERRIDE
#define HUD_OVERRIDE "/var/lib/clover/nes-rewind.png"
#endif
#ifndef HUD_STOCK
#define HUD_STOCK "/usr/share/canoe/rollback-ui/ui.png"
#endif
static int sheet_load(void)
{
    if(sheet_status)return sheet_status>0;
    sheet_status=-1;
    int (*begin)(struct hud_png *,const char *)=kachi_dlsym(RTLD_DEFAULT,"png_image_begin_read_from_file");
    int (*finish)(struct hud_png *,const void *,void *,int32_t,void *)=kachi_dlsym(RTLD_DEFAULT,"png_image_finish_read");
    void (*release)(struct hud_png *)=kachi_dlsym(RTLD_DEFAULT,"png_image_free");
    if(!begin || !finish || !release){
        hud_message("NES atlas: libpng simplified API unavailable, using built-in HUD");
        return 0;
    }
    const char *paths[]={HUD_OVERRIDE,HUD_STOCK};
    for(unsigned i=0;i<2;i++){
        struct hud_png p={0};
        p.version=1;
        int ok=begin(&p,paths[i]) && p.width==122 && p.height==848;
        if(ok){
            p.format=3; /* 8-bit RGBA */
            ok=finish(&p,NULL,sheet,0,NULL);
        }
        release(&p);
        if(!ok)continue;
        /* Replace only the original Y interior, preserving an edited
           glyph. The button outline and the source file remain intact. */
        static const unsigned yrows[]={51,51,30,12,12,12};
        static const unsigned arows[]={12,30,51,63,51,51};
        int stock_y=1;
        for(unsigned y=0;y<18;y++)for(unsigned x=0;x<18;x++){
            unsigned char *v=sheet[230+y][10+x];
            if((v[0]>127 && v[3]>127)!=!!(yrows[y/3]&(32u>>(x/3))))stock_y=0;
        }
        if(stock_y)for(unsigned y=0;y<18;y++)for(unsigned x=0;x<18;x++){
            unsigned char *v=sheet[230+y][10+x];
            v[0]=v[1]=v[2]=(arows[y/3]&(32u>>(x/3)))?255:0;
            v[3]=255;
        }
        sheet_status=1;
        hud_message(i?"NES atlas: Canoe ui.png":"NES atlas: custom nes-rewind.png");
        return 1;
    }
    hud_message("NES atlas: no valid 122x848 PNG, using built-in HUD");
    return 0;
}
/* Composite against black. Encode RGB as an exact 24-bit integer for
   the existing GLES vertex batch. Zero means a transparent/black run. */
static unsigned sheet_color(int x,int y)
{
    const unsigned char *v=sheet[y][x];
    return ((v[0]*v[3]/255u)<<16)|((v[1]*v[3]/255u)<<8)|(v[2]*v[3]/255u);
}
static void sprite(int x,int y,int u,int v,int w,int h)
{
    for(int j=0;j<h;){
        int rows=1;
        while(j+rows<h && !memcmp(&sheet[v+j][u],&sheet[v+j+rows][u],(size_t)w*4))
            ++rows;
        int start=0;
        unsigned prev=0;
        for(int i=0;i<=w;i++){
            unsigned c=i<w?sheet_color(u+i,v+j):0;
            if(c==prev)continue;
            if(prev){
                if(hud_count>HUD_MAX_VERTS-6){sheet_overflow=1;return;}
                hud_rect(x+start,y+j,i-start,rows,-(float)prev);
            }
            prev=c;start=i;
        }
        j+=rows;
    }
}
/* Native sprites use a three-pixel grid. Keep both aliases on one line
   inside each 201px gutter, including the 64px overscan margin. */
static void hud_seek_keys(int center,int y,int right,int atlas)
{
    int x=center-(atlas?63:39);
    float white=atlas?-16777215.0f:HUD_WHITE;
    for(int row=0;row<7;row++){
        int d=row<3?3-row:row-3;
        int col=right?7-d:d;
        hud_rect(x+col*3,y+row*3,6,3,white);
        hud_rect(x+33+(3-row/2)*3,y+row*3,6,3,white);
    }
    hud_rect(x,y+9,27,3,white);
    if(atlas)sprite(x+54,y-7,39,right?221:183,72,36);
    else hud_center(x+54,y-3,24,right?"R":"L",4,HUD_WHITE);
}
static void sheet_draw(const char *clock,unsigned frame,unsigned total,unsigned fps,int paused)
{
    static const unsigned char digits[][2]={{37,87},{61,55},{41,55},{21,55},{1,55},
                                           {81,55},{9,87},{57,87},{101,55},{77,87}};
    int x=1092;
    for(const char *q=clock;*q;q++){
        if(*q>='0' && *q<='9'){
            const unsigned char *uv=digits[*q-'0'];
            sprite(x,66,uv[0],uv[1],18,30);x+=18;
        }else{
            sprite(x,66,*q==':'?29:1,87,6,30);x+=6;
        }
    }
    sprite(82,272,1,543,96,96);
    sprite(1102,272,1,445,96,96);
    hud_seek_keys(130,397,0,1);
    hud_seek_keys(1150,397,1,1);
    sprite(69,566,33,151,84,30);
    sprite(117,603,1,221,36,36);
    sprite(117,645,1,183,36,36);
    for(int i=0;i<3;i++)sprite(154,572+41*i,39,9,6,18);
    sprite(162,565,33,119,30,30);
    sprite(162,606,1,paused?151:119,30,30);
    sprite(162,647,65,119,30,30);
    sprite(1093,106,1,1,114,6);
    if(!total)return;
    if(frame>total)frame=total;
    int fill=(int)((uint64_t)frame*114/total);
    for(int i=0;i<fill;i+=3)sprite(1093+i,103,34,9,fill-i<3?fill-i:3,12);
    unsigned period=fps==50?500:600;
    for(unsigned i=0;i<=32 && i*period<total;i++)
        sprite(1090+(int)((uint64_t)i*period*114/total),103,26,9,6,12);
    sprite(1084+fill,116,1,9,18,12);
}

static void hud_geometry(unsigned frame,unsigned total,unsigned base,unsigned fps,int paused)
{
    hud_count=0;
    char clock[16];
    hud_timer(clock,base,frame,fps);
    if(sheet_load()){
        sheet_overflow=0;
        sheet_draw(clock,frame,total,fps,paused);
        if(!sheet_overflow)return;
        sheet_status=-1;hud_count=0;
        hud_message("NES atlas: too many color runs, using built-in HUD");
    }
    /* 720p action-safe area: 64px horizontal and 36px vertical insets.
       Keep all foreground geometry inside the side gutters observed on
       the Mini. Native black letterboxes are left untouched. */
    const int rx=1090,w=126;
    int tw=((int)strlen(clock)*6*10-10)/4;
    hud_text_quarters(rx+(w-tw)/2,66,clock,10,3);
    int barx=rx+8,bary=108,barw=w-16;
    hud_rect(barx,bary,barw,5,HUD_MUTED);
    if(total){
        if(frame>total)frame=total;
        int fill=(int)((uint64_t)frame*barw/total);
        hud_rect(barx,bary,fill,5,HUD_ACCENT);
        /* Checkpoint ticks relative to the recorded clip. */
        unsigned period=fps?fps*10u:600u;
        unsigned count=0;
        for(unsigned f=period;f<total && count<32;f+=period,++count){
            int dx=(int)((uint64_t)f*barw/total);
            hud_rect(barx+dx,bary-3,2,11,HUD_WHITE);
            if(f>UINT32_MAX-period)break;
        }
        int marker=fill>=barw?barw-2:fill;
        hud_rect(barx+marker,bary-4,2,13,HUD_WHITE);
    }
    /* Inward seek controls with the same D-pad aliases as the PNG HUD. */
    hud_chevron(132,310,0);
    hud_seek_keys(132,354,0,0);
    hud_chevron(1148,310,1);
    hud_seek_keys(1148,354,1,0);

    hud_text_quarters(64,577,"START: RESUME HERE",5,2);
    hud_text_quarters(64,603,"A: PLAY/PAUSE",5,2);
    hud_text_quarters(64,629,"B: BACK",5,2);
}

/* Save and restore the complete subset of GL state touched by the HUD:
   framebuffer, viewport, shader, colour mask, relevant enables, VBO,
   attribute 0's source/format/pointer and enabled state. No texture or
   blend-function state is modified. */
static void hud_draw_surface(void *context,int width,int height,
        unsigned frame,unsigned total,unsigned base,unsigned fps,int paused)
{
    if(width<320 || height<180 || width>3840 || height>2160)return;
    if(!hud_initialize(context))return;
    int program,buffer,framebuffer,viewport[4],asize,atype,anorm,astride,abuffer,aenabled;
    unsigned char color_mask[4];
    void *apointer=NULL;
    static const unsigned caps[]={0x0be2,0x0b71,0x0b44,0x0c11,0x0b90};
    unsigned char enabled_caps[sizeof caps/sizeof caps[0]];
    hg.GetIntegerv(0x8b8d,&program); /* GL_CURRENT_PROGRAM */
    hg.GetIntegerv(0x8894,&buffer);  /* GL_ARRAY_BUFFER_BINDING */
    hg.GetIntegerv(0x8ca6,&framebuffer); /* GL_FRAMEBUFFER_BINDING */
    hg.GetIntegerv(0x0ba2,viewport); /* GL_VIEWPORT */
    hg.GetBooleanv(0x0c23,color_mask); /* GL_COLOR_WRITEMASK */
    hg.GetVertexAttribiv(0,0x8622,&aenabled);
    hg.GetVertexAttribiv(0,0x8623,&asize);
    hg.GetVertexAttribiv(0,0x8625,&atype);
    hg.GetVertexAttribiv(0,0x886a,&anorm);
    hg.GetVertexAttribiv(0,0x8624,&astride);
    hg.GetVertexAttribiv(0,0x889f,&abuffer);
    hg.GetVertexAttribPointerv(0,0x8645,&apointer);
    for(unsigned i=0;i<sizeof caps/sizeof caps[0];++i){
        enabled_caps[i]=hg.IsEnabled(caps[i]);
        if(enabled_caps[i])hg.Disable(caps[i]);
    }
    /* Defensive: not a framebuffer layout we can safely restore. */
    if(asize<1 || asize>4 || astride<0){
        for(unsigned i=0;i<sizeof caps/sizeof caps[0];++i)
            if(enabled_caps[i])hg.Enable(caps[i]);
        return;
    }
    hg.BindFramebuffer(0x8d40,0); /* GL_FRAMEBUFFER */
    hg.Viewport(0,0,width,height);
    hg.ColorMask(1,1,1,1);
    hud_geometry(frame,total,base,fps,paused);
    hg.UseProgram(hud_program);
    hg.BindBuffer(0x8892,hud_buffer);
    hg.BufferData(0x8892,(intptr_t)(hud_count*sizeof hud_verts[0]),hud_verts,0x88e8);
    hg.EnableVertexAttribArray(0);
    hg.VertexAttribPointer(0,3,0x1406,0,sizeof hud_verts[0],NULL);
    hg.DrawArrays(0x0004,0,(int)hud_count); /* GL_TRIANGLES */
    hg.BindBuffer(0x8892,(unsigned)abuffer);
    hg.VertexAttribPointer(0,asize,(unsigned)atype,(unsigned char)anorm,astride,apointer);
    if(!aenabled)hg.DisableVertexAttribArray(0);
    hg.BindBuffer(0x8892,(unsigned)buffer);
    hg.UseProgram((unsigned)program);
    hg.ColorMask(color_mask[0],color_mask[1],color_mask[2],color_mask[3]);
    hg.Viewport(viewport[0],viewport[1],viewport[2],viewport[3]);
    hg.BindFramebuffer(0x8d40,(unsigned)framebuffer);
    for(unsigned i=0;i<sizeof caps/sizeof caps[0];++i)
        if(enabled_caps[i])hg.Enable(caps[i]);
}
static void rewind_hud(void *window,unsigned frame,unsigned total,
                       unsigned base,unsigned fps,int paused)
{
    typedef void (*size_fn)(void *,int *,int *);
    typedef void *(*context_fn)(void);
    static size_fn size;
    static context_fn getcontext;
    static int tried;
    if(!tried){
        tried=1;
        size=(size_fn)kachi_dlsym(RTLD_NEXT,"SDL_GL_GetDrawableSize");
        getcontext=(context_fn)kachi_dlsym(RTLD_NEXT,"SDL_GL_GetCurrentContext");
        if(!size || !getcontext)hud_message("Rewind HUD unavailable: SDL GL context API");
    }
    if(!size || !getcontext)return;
    int w=0,h=0;
    size(window,&w,&h);
    hud_draw_surface(getcontext(),w,h,frame,total,base,fps,paused);
}

/* Allow native rendering to settle into the backbuffer before presenting
   a single paused image, then leave the front buffer untouched. A native
   one-frame step briefly runs the VM; keep that intermediate presentation
   hidden until the VM pauses again. Resume/play always swaps normally. */
__attribute__((noinline))
void SDL_GL_SwapWindow(void *window)
{
    typedef void (*swap_fn)(void *);
    static swap_fn cached;
    static struct display_gate gate;
    static unsigned announced;
    swap_fn real=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
    if(!real){
        real=(swap_fn)kachi_dlsym(RTLD_NEXT,"SDL_GL_SwapWindow");
        if(!real)return;
        __atomic_store_n(&cached,real,__ATOMIC_RELEASE);
    }
    uintptr_t caller=(uintptr_t)__builtin_return_address(0);
    int active=__atomic_load_n(&display_active,__ATOMIC_ACQUIRE);
    if(active && !__atomic_load_n(&announced,__ATOMIC_RELAXED) &&
       !__atomic_exchange_n(&announced,1,__ATOMIC_RELAXED)){
        display_log("Replay presentation hook",caller,0);
    }
    if(!layout || caller!=layout->swap){
        real(window);
        return;
    }
    if(!active){
        gate.engaged=0;
        kachi_frame_draw(window);
        real(window);
        return;
    }
    kachi_frame_skip();
    unsigned epoch=__atomic_load_n(&display_epoch,__ATOMIC_ACQUIRE);
    int paused=__atomic_load_n(&display_paused,__ATOMIC_ACQUIRE)!=0;
    int stepping=__atomic_load_n(&display_wait_step,__ATOMIC_ACQUIRE)!=0;
    if(!stepping && display_present(&gate,paused,epoch)){
        rewind_hud(window,
                   __atomic_load_n(&display_frame,__ATOMIC_ACQUIRE),
                   __atomic_load_n(&hud_total_frames,__ATOMIC_RELAXED),
                   __atomic_load_n(&hud_base_seconds,__ATOMIC_RELAXED),
                   __atomic_load_n(&hud_frames_per_second,__ATOMIC_RELAXED),
                   paused);
        real(window);
        if(paused){
            display_log("Paused presentation frozen",caller,1);
        }
        return;
    }
    /* The real swap may normally wait for vsync. Don't busy-spin when
       it is suppressed; the native poll still services the controller. */
    /* Resolve SDL's existing delay routine instead of adding a libc
       time64 symbol that may require GLIBC_2.34 on newer ARM toolchains. */
    typedef void (*delay_fn)(uint32_t);
    static delay_fn delay;
    if(!delay)delay=(delay_fn)kachi_dlsym(RTLD_NEXT,"SDL_Delay");
    if(delay)delay(8);
    else real(window); /* No delay routine: fail open, don't busy-spin. */
}
static void display_state(uintptr_t app)
{
    unsigned frame=word(app+REPLAY_FRAME);
    unsigned paused=word((uintptr_t)manager+4)==1;
    unsigned before=__atomic_load_n(&display_frame,__ATOMIC_RELAXED);
    unsigned was_paused=__atomic_load_n(&display_paused,__ATOMIC_RELAXED);
    __atomic_store_n(&display_frame,frame,__ATOMIC_RELAXED);
    __atomic_store_n(&display_paused,paused,__ATOMIC_RELEASE);
    if(paused!=was_paused || frame!=before)
        __atomic_add_fetch(&display_epoch,1,__ATOMIC_RELEASE);
    /* Native P requests temporarily run exactly one frame. Publish the
       resulting paused epoch before releasing its presentation hold. */
    if(paused)
        __atomic_store_n(&display_wait_step,0,__ATOMIC_RELEASE);
}

enum replay_action {
    RP_NONE, RP_PREV, RP_NEXT, RP_STEP, RP_PAUSE, RP_RESUME, RP_CANCEL, RP_CUT
};
/* Physical labels, independent of the in-game mapping. Require a complete
   release between actions, including the menu's launch button. */
static enum replay_action replay_pad_action(unsigned held)
{
    if(!held){replay_pad_armed=1;return RP_NONE;}
    if(!replay_pad_armed)return RP_NONE;
    replay_pad_armed=0;
    switch(held){
        case 1u<<9:                   /* L */
        case 1u<<13: return RP_PREV;   /* Left (NES pad) */
        case 1u<<10:                  /* R */
        case 1u<<14: return RP_NEXT;   /* Right (NES pad) */
        case 1u<<11: return RP_STEP;   /* Up */
        case 1u<<3:                   /* Y */
        case 1u<<0:  return RP_PAUSE;  /* A (NES pad) */
        case 1u<<6:  return RP_RESUME; /* Start */
        case 1u<<1:  return RP_CANCEL; /* B */
        default: return RP_NONE;
    }
}
/* Kachikachi v6 INPU header: big-endian frame count at offset 12.
   Used conservatively to pause a little before auto-exit. */
static uint32_t replay_total_frames(void)
{
    char cmd[16384];
    FILE *f=fopen("/proc/self/cmdline","rb");
    if(!f)return 0;
    size_t n=fread(cmd,1,sizeof cmd,f);
    int ok=!ferror(f) && n<sizeof cmd;
    fclose(f);
    if(!ok)return 0;
    for(size_t i=0;i<n;){
        size_t len=strnlen(cmd+i,n-i);
        if(len==n-i)break;
        const char *prefix="--replay-inputs=";
        size_t plen=strlen(prefix);
        if(len>plen && !memcmp(cmd+i,prefix,plen)){
            unsigned char h[16];
            f=fopen(cmd+i+plen,"rb");
            if(!f)return 0;
            ok=fread(h,1,sizeof h,f)==sizeof h;
            fclose(f);
            if(!ok || memcmp(h,"INPU",4) ||
               h[4] || h[5] || h[6] || h[7]!=6)return 0;
            return ((uint32_t)h[12]<<24)|((uint32_t)h[13]<<16)|
                   ((uint32_t)h[14]<<8)|h[15];
        }
        i+=len+1;
    }
    return 0;
}
static uint32_t replay_start_time(void)
{
    const char *path=getenv("KACHI_LOAD_TIME");
    unsigned seconds=0;
    FILE *f=path&&*path?fopen(path,"r"):NULL;
    if(f){if(fscanf(f,"%u",&seconds)!=1)seconds=0;fclose(f);}
    return seconds;
}
static void rlog(const char *label,uintptr_t app,uintptr_t recorder)
{
    FILE *f=fopen(REPLAY_LOG,"a");
    if(!f)return;
    fprintf(f,"%s: frame=%u recorder=%u appmode=%u vm=%u checkpoints=%u\n",
        label,word(app+REPLAY_FRAME),word(recorder+4),
        word(app+REPLAY_APP_MODE),word((uintptr_t)manager+4),
        word(app+REPLAY_CACHE_COUNT));
    fclose(f);
}
static void rmsg(const char *msg)
{
    FILE *f=fopen(REPLAY_LOG,"a");
    if(f){fprintf(f,"%s\n",msg);fclose(f);}
}
static int replay_key(uintptr_t app,unsigned scan)
{
    /* Kachikachi's own keyboard handler (vtable slot +76), not a
       simulated guest input. SDL_KeyboardEvent.sym is at byte 20. */
    uintptr_t vt=word(app);
    if(vt!=layout->app_vt || !mapped(vt,80,0) ||
       word(vt+76)!=layout->key || !mapped(layout->key,16,0) ||
       word(layout->key)!=0xe92d4ff0u ||
       word(layout->key+4)!=0xe3a0204bu ||
       word(layout->key+8)!=0xe5913014u)return 0;
    uint32_t ev[14]={0};
    ev[0]=0x300u; /* SDL_KEYDOWN; handler is invoked directly */
    ev[3]=1u;
    ev[4]=scan;
    ev[5]=(scan==19u) ? 'p' : (scan==41u ? 27u : (0x40000000u|scan));
    /* P runs a single frame before pausing again. Keep swap suppression
       armed even during this brief native running state. Any other
       key (including ordinary playback/resume) cancels the hold. */
    __atomic_store_n(&display_wait_step,scan==19u,__ATOMIC_RELEASE);
    ((void (*)(void *,void *))(uintptr_t)layout->key)((void *)app,ev);
    display_state(app);
    return 1;
}
/* Clover considers an invalid volatile/rollback suspend point a rewind
   cancellation. Leave the directory itself present so Clover identifies
   this as a rewind return, but remove the temporary thumbnail/state after
   Kachikachi's native quit path has finished writing them. Never touch the
   persistent slot or the pre-existing per-title floating suspend point. */
#define CANCEL_SCREENSHOT "/var/cache/clover/volatile/rollback/state.png"
#define CANCEL_STATE "/var/cache/clover/volatile/rollback/rollback/0.break"
static int same_path(const char *a,const char *b)
{
    for(;;){
        if(*a!=*b)return 0;
        if(!*a)return 1;
        if(*a=='/'){
            do{++a;}while(*a=='/');
            do{++b;}while(*b=='/');
        }else{++a;++b;}
    }
}
static int cancel_paths_ok(void)
{
    char cmd[16384];
    FILE *f=fopen("/proc/self/cmdline","rb");
    if(!f)return 0;
    size_t n=fread(cmd,1,sizeof cmd,f);
    int ok=!ferror(f) && n && n<sizeof cmd && !cmd[n-1];
    fclose(f);
    if(!ok)return 0;
    int png=0,state=0;
    for(size_t i=0;i<n;){
        const char *arg=cmd+i;
        i+=strlen(arg)+1;
        if(!strcmp(arg,"--save-screenshot-on-quit")){
            if(png || i>=n || !same_path(cmd+i,CANCEL_SCREENSHOT))return 0;
            png=1; i+=strlen(cmd+i)+1;
        }else if(!strcmp(arg,"--save-on-quit")){
            if(state || i>=n || !same_path(cmd+i,CANCEL_STATE))return 0;
            state=1; i+=strlen(cmd+i)+1;
        }
    }
    return png && state;
}
/* The replay wrapper redirects only the emulator's backing-file argument
   to a private directory. Preserve the original validated title identity
   for shortcut slot selection; never trust an arbitrary environment path. */
static char replay_work[QS_PATH],replay_sram[QS_PATH];
static int replay_sram_enabled;
static int rewind_game_directory(void)
{
    const char *work=getenv("KACHI_REPLAY_WORK");
    const char *src=getenv("KACHI_REPLAY_SRAM_WORK");
    const char *orig=getenv("KACHI_REPLAY_SRAM_ORIGINAL");
    if(!work && !src && !orig)return qs_kachi_game_directory(game,sizeof game);
    const char *prefix="/tmp/kachi-rewind-replay.";
    size_t pn=strlen(prefix);
    if(!work || !src || !orig || strncmp(work,prefix,pn) ||
       strlen(work)!=pn+6 || strlen(orig)>=QS_PATH)return 0;
    for(const char *q=work+pn;*q;++q)
        if(!((*q>='a' && *q<='z') || (*q>='A' && *q<='Z') ||
             (*q>='0' && *q<='9')))return 0;
    if(!join(replay_sram,sizeof replay_sram,work,"cartridge.sram") ||
       strcmp(src,replay_sram))return 0;
    char cmd[16384];
    FILE *f=fopen("/proc/self/cmdline","rb");
    if(!f)return 0;
    size_t n=fread(cmd,1,sizeof cmd,f);
    int ok=!ferror(f) && n>0 && n<sizeof cmd && !cmd[n-1];
    fclose(f);
    if(!ok)return 0;
    unsigned found=0;
    for(size_t i=0;i<n;){
        const char *arg=cmd+i;
        i+=strlen(arg)+1;
        if(!strcmp(arg,"--save-data-backing-file")){
            if(found++ || i>=n || strcmp(cmd+i,src))return 0;
            i+=strlen(cmd+i)+1;
        }
    }
    if(found!=1)return 0;
    static const char key[]="--save-data-backing-file";
    char fake[sizeof key+QS_PATH];
    memcpy(fake,key,sizeof key);
    memcpy(fake+sizeof key,orig,strlen(orig)+1);
    if(!qs_game_directory_from_cmdline(fake,sizeof key+strlen(orig)+1,key,game,sizeof game))return 0;
    memcpy(replay_work,work,strlen(work)+1);
    return 1;
}

/* Native guest unload checks this byte, then saves to the backing
   filename which ROM initialization has already copied into the guest.
   Do not load the backing file now: the selected checkpoint is authoritative.
   Its private file will be published by replay_sram_cleanup on normal exit. */
static int enable_resumed_sram(uintptr_t app)
{
    enum { SRAM_ENABLE=0x1c7d0, SRAM_FILENAME=0x1c7d4 };
    uintptr_t unload=layout->guest_unload;
    if(!replay_work[0] || !mapped(app,SRAM_FILENAME+4,1) ||
       word(app)!=layout->app_vt ||
       !mapped(layout->app_vt,44,0) ||
       word(layout->app_vt+40)!=unload ||
       !mapped(unload,44,0) ||
       word(unload)!=0xe5903c60u ||
       word(unload+24)!=0xe30c37d0u ||
       word(unload+28)!=0xe3403001u ||
       word(unload+32)!=0xe7d03003u)return 0;
    uintptr_t filename=word(app+SRAM_FILENAME);
    size_t length=strlen(replay_sram)+1;
    if(!mapped(filename,length,0) ||
       memcmp((const void *)filename,replay_sram,length))return 0;
    *(volatile unsigned char *)(app+SRAM_ENABLE)=1;
    return 1;
}

__attribute__((destructor))
static void replay_sram_cleanup(void)
{
    if(!replay_work[0])return;
    if(replay_finished && !replay_cancelled){
        if(!replay_sram_enabled){
            rmsg("Rewind backing file not published: SRAM enable failed; private copy retained");
            return;
        }
        int rc=qs_publish_backing_file(replay_sram,game);
        if(rc<=0){
            rmsg(rc<0?"Rewind backing file published but directory sync failed; private copy retained":
                      "Rewind backing file not published; private copy retained");
            return;
        }
        if(rc==1)rmsg("Rewind backing file published after live resume");
    }
    /* Scratch belongs only to this launch. Remove the known files
       first; then the same strict rewind-directory cleanup as slots. */
    char path[QS_PATH];
    if(join(path,sizeof path,replay_work,"0.break"))unlink(path);
    unlink(replay_sram);
    (void)qs_discard_rewind(replay_work);
}

__attribute__((destructor))
static void replay_cancel_cleanup(void)
{
    if(!replay_cancelled)return;
    /* The playtime helper may still create state.time during its own
       destructor; without state.png the result stays invalid either way. */
    int png=unlink(CANCEL_SCREENSHOT)==0 || errno==ENOENT;
    int state=unlink(CANCEL_STATE)==0 || errno==ENOENT;
    const char *ring=getenv("KACHI_RING_DIR");
    if(ring && same_path(ring,"/var/cache/clover/volatile/rollback/rollback/nes-rewind"))
        (void)qs_discard_rewind(ring);
    rmsg(png && state?"Cancel: volatile rewind state discarded":
                     "Cancel: could not discard all volatile rewind output");
}
/* Pausing before a seek and stepping once afterward refreshes the
   guest framebuffer. Avoid advancing off the end of the capture. */
static int replay_can_step(uintptr_t app)
{
    return replay_frames>3u && word(app+REPLAY_FRAME)<replay_frames-3u;
}
static int replay_ensure_paused(uintptr_t app)
{
    unsigned vm=word((uintptr_t)manager+4);
    if(vm==2 && !replay_key(app,62u))return 0;
    return word((uintptr_t)manager+4)==1;
}
static void replay_probe(uintptr_t app)
{
    /* Enter only on a launch with native replay enabled. */
    if(!mapped(app,648,0))return;
    uintptr_t rec=word(app+REPLAY_RECORDER);
    if(!mapped(rec,40,1) || !mapped((uintptr_t)manager,380,1))return;
    if(!replay_started){
        if(word(rec+4)!=2 || word(app+REPLAY_APP_MODE)!=1)return;
        replay_started=1;
        replay_frames=replay_total_frames();
        replay_base_time=replay_start_time();
        __atomic_store_n(&hud_total_frames,replay_frames,__ATOMIC_RELAXED);
        __atomic_store_n(&hud_base_seconds,replay_base_time,__ATOMIC_RELAXED);
        __atomic_store_n(&hud_frames_per_second,rewind_fps,__ATOMIC_RELAXED);
        __atomic_store_n(&display_active,1,__ATOMIC_RELEASE);
        report("Replay capture frames",replay_frames);
        rlog("Replay probe ready",app,rec);
        rmsg("P1: L/R or Left/Right seek, Up step, Y/A pause/play, Start resume live, B cancel");
    }
    if(unlink(REPLAY_STATUS)==0)rlog("Status",app,rec);
    if(replay_cancelled)return;
    display_state(app);
    unsigned held=qs_raw_mask();
    if(replay_finished){
        /* The Start used to confirm rewind must not become an in-game Start.
           Clear suppression and rearm the old shortcut path on release. */
        resume_mask&=held;
        qs_suppress(resume_mask);
        if(!resume_mask){
            const char *dir=getenv("KACHI_RING_DIR");
            if(dir && *dir)ring_tick(app,dir);
            ring_fallback(app);
            poll_actions(app);
        }
        return;
    }
    if(word(rec+4)!=2 || word(app+REPLAY_APP_MODE)!=1)return;
    qs_suppress(held);
    enum replay_action action=replay_pad_action(held);
    /* Retain all SSH requests for debugging, with priority over pad input. */
    if(unlink(REPLAY_PAUSE)==0)action=RP_PAUSE;
    else if(unlink(REPLAY_PREV)==0)action=RP_PREV;
    else if(unlink(REPLAY_NEXT)==0)action=RP_NEXT;
    else if(unlink("/tmp/kachi-replay-step.request")==0)action=RP_STEP;
    else if(unlink(REPLAY_RESUME)==0)action=RP_RESUME;
    else if(unlink("/tmp/kachi-replay-cut.request")==0)action=RP_CUT;

    if(getenv("KACHI_REPLAY_AUTOPAUSE") && !replay_paused && word(app+REPLAY_FRAME)>=750u){
        replay_paused=1;
        if(!replay_ensure_paused(app)){rmsg("Native F5 handler check failed");return;}
        rlog("Automatic pause requested",app,rec);
    }
    if(word((uintptr_t)manager+4)==2 && replay_frames>3u &&
       word(app+REPLAY_FRAME)>=replay_frames-3u){
        if(replay_ensure_paused(app))rlog("Paused before end of recording",app,rec);
    }
    if(action==RP_NONE)return;
    replay_paused=1;
    if(action==RP_PAUSE){
        if(word((uintptr_t)manager+4)==1 && !replay_can_step(app)){
            rmsg("At end of recording or unknown duration; seek backward first");
        }else if(replay_key(app,62u))rlog("F5 pause/resume",app,rec);
        else rmsg("F5 handler refused");
        return;
    }
    if(action==RP_PREV || action==RP_NEXT){
        if(!replay_ensure_paused(app)){rmsg("Seek refused: not paused");return;}
        uint32_t before=word(app+REPLAY_FRAME);
        if(!replay_key(app,action==RP_PREV?78u:75u)){
            rmsg("Seek handler refused");return;
        }
        rlog(action==RP_PREV?"Page Down (previous)":"Page Up (next)",app,rec);
        if(word(app+REPLAY_FRAME)!=before && replay_can_step(app) &&
           word((uintptr_t)manager+4)==1 && replay_key(app,19u))
            rlog("Seek refresh frame requested",app,rec);
        return;
    }
    if(action==RP_STEP){
        if(!replay_can_step(app)){
            rmsg("Step refused: end of recording or unknown duration");return;
        }
        if(replay_ensure_paused(app) && replay_key(app,19u))
            rlog("Single frame requested",app,rec);
        return;
    }
    if(action==RP_CUT){
        /* Native F6 starts a cut at the current replay frame, then
           exports its initial state and input stream on the next F6.
           The wrapper supplies an isolated output directory. */
        if(!mapped(app+784u,8,0) || !replay_ensure_paused(app)){
            rmsg("Cut refused: unsafe or unpaused application");return;
        }
        unsigned active=*(const unsigned char *)(app+784u);
        rlog(active?"F6 cut finish requested":"F6 cut start requested",app,rec);
        if(!replay_key(app,63u)){rmsg("F6 handler refused");return;}
        rlog(*(const unsigned char *)(app+784u)?"F6 cut active":"F6 cut inactive",app,rec);
        return;
    }
    if(action==RP_CANCEL){
        if(!cancel_paths_ok()){
            rmsg("Cancel refused: unexpected rewind output paths");
            return;
        }
        rlog("Cancel: native Escape requested",app,rec);
        replay_cancelled=1;
        __atomic_store_n(&display_active,0,__ATOMIC_RELEASE);
        if(!replay_key(app,41u)){
            replay_cancelled=0;
            __atomic_store_n(&display_active,1,__ATOMIC_RELEASE);
            rmsg("Cancel refused: native Escape handler unavailable");
        }
        return;
    }
    if(action==RP_RESUME){
        /* Leave native replay mode, then initialize the same fresh
           input capture used by --record-inputs. Never append to the
           old stream, since it contains the abandoned future. */
        uintptr_t input=word(app+REPLAY_INPUT_OBJ);
        if(!mapped(app+REPLAY_APP_MODE,4,1) ||
           !mapped(input,4,0) ||
           !mapped(input+0x1c98du,1,1)){
            rmsg("Refusing live resume: unexpected application layout");return;
        }
        uintptr_t vt=word(input);
        if(vt!=layout->app_vt || !mapped(vt,36,0) ||
           word(vt+32)!=layout->set_input ||
           !mapped(layout->set_input,16,0) ||
           word(layout->set_input)!=0xe30c398du ||
           word(layout->set_input+4)!=0xe3403001u ||
           word(layout->set_input+8)!=0xe7c01003u){
            rmsg("Refusing live resume: input-mode setter check failed");return;
        }
        if(word(app)!=layout->app_vt ||
           word(word(app)+76)!=layout->key){
            rmsg("Refusing live resume: unexpected keyboard handler");return;
        }
        unsigned vm=word((uintptr_t)manager+4);
        if(vm!=1 && vm!=2){
            rmsg("Refusing live resume: emulator not in running/paused mode");return;
        }
        rlog("Resuming live control",app,rec);
        ((void (*)(void *,unsigned))(uintptr_t)layout->set_input)((void *)input,0);
        *(volatile uint32_t *)(rec+4)=0;
        *(volatile uint32_t *)(app+REPLAY_APP_MODE)=0;
        replay_sram_enabled=enable_resumed_sram(app);
        rmsg(replay_sram_enabled?"Native SRAM enabled after live resume":
             "Native SRAM could not be enabled after live resume");
        replay_finished=1;
        __atomic_store_n(&display_active,0,__ATOMIC_RELEASE);
        resume_mask=held;
        /* Resume its counter at the selected
           replay frame instead of counting real time spent paused. */
        uint64_t restored=(uint64_t)replay_base_time+word(app+REPLAY_FRAME)/rewind_fps;
        if(restored<=UINT32_MAX && kachi_playtime_set((uint32_t)restored))
            report("Rewind restored playtime seconds",(long)restored);
        else rmsg("Rewind playtime reset failed");
        if(restored>UINT32_MAX || !ring_resume(app,rec,(uint32_t)restored)){
            /* Fallback to the tested v8 state-only live resume. */
            if(mapped(app+784,1,1))*(volatile unsigned char *)(app+784)=0;
            unsetenv("KACHI_RING_DIR");
            rmsg("Rewind resume: state-only fallback");
        }
        if(vm==1 && !replay_key(app,62u))
            rmsg("Replay ended but F5 handler failed; try returning to menu");
        rlog("Live resume complete",app,rec);
    }
}

/* F6 normally gates these two native routines on replay mode. Test the
   same routines on a live recorder, without changing its mode. Only the
   one-shot debug wrapper enables this path, and exports go into /tmp. */
static void record_cut_probe(uintptr_t app)
{
    static int announced;
    if(!announced){
        announced=1;
        rmsg("Live recording cut probe ready");
    }
    if(unlink("/tmp/kachi-record-cut.request")!=0)return;
    if(!mapped(app,816,1) || !mapped((uintptr_t)manager,380,1) ||
       word(app+584)!=app || word(app+120)!=(uintptr_t)manager ||
       !mapped(layout->cut_start,12,0) || !mapped(layout->cut_finish,12,0) ||
       word(layout->cut_start)!=0xe5903004u ||
       word(layout->cut_start+4)!=0xe92d4ff0u ||
       word(layout->cut_start+8)!=0xe1a09000u ||
       word(layout->cut_finish)!=0xe92d4ff0u ||
       word(layout->cut_finish+4)!=0xe1a07000u ||
       word(layout->cut_finish+8)!=0xe590b0d0u){
        rmsg("Live cut refused: unexpected native layout");
        return;
    }
    uintptr_t rec=word(app+REPLAY_RECORDER);
    if(!mapped(rec,40,0) || word(rec+4)!=1 ||
       word((uintptr_t)manager+4)!=2 ||
       *(volatile unsigned char *)(manager+64)){
        rmsg("Live cut refused: not recording/running, or state save pending");
        return;
    }
    unsigned active=*(volatile unsigned char *)(app+784);
    if(active==0){
        rlog("Live cut start requested",app,rec);
        int ok=((int (*)(void *,void *))(uintptr_t)layout->cut_start)
            ((void *)(app+580),(void *)(app+792));
        report("Live cut start native returned",ok);
        if(ok){
            /* Same fields and update order as the stock F6 handler. */
            *(volatile unsigned char *)(app+784)=1;
            *(volatile uint32_t *)(app+788)=word(app+REPLAY_FRAME);
            rlog("Live cut active",app,rec);
        }else rmsg("Live cut start failed");
    }else if(active==1){
        if(word(app+788)>=word(app+REPLAY_FRAME)){
            rmsg("Live cut refused: no frames elapsed");
            return;
        }
        rlog("Live cut finish requested",app,rec);
        int ok=((int (*)(void *))(uintptr_t)layout->cut_finish)((void *)(app+580));
        report("Live cut finish native returned",ok);
        rlog(*(volatile unsigned char *)(app+784)?
            "Live cut still active":"Live cut inactive",app,rec);
    }else rmsg("Live cut refused: unexpected active flag");
}

/* Automatic rolling cut. The native recorder writes a full input stream
   to scratch and periodic checkpoints to the volatile suspend-point folder.
   Its quit path finalizes the active cut (verified with the manual probe).
   Advance that cut's origin using exact native checkpoint bytes. Keep at
   most five periodic checkpoints, plus the native final checkpoint on quit.
   No persistent slot is edited by the hook. */
/* State capacity comes from the native manager. Do not assume a
   mapper-specific state size, or allocate more than eight MiB for one
   NES state. Native HANASTATE file lengths may differ within capacity. */
#define RING_MAX_STATE (8u*1024u*1024u)
static uint32_t ring_state_capacity(void)
{
    uint32_t cap=word((uintptr_t)manager+16);
    return cap>54 && cap<=RING_MAX_STATE?cap:0;
}
static int ring_state_length(uint32_t length)
{
    return length>54 && length<=ring_state_capacity();
}
static uint32_t ring_origin=UINT32_MAX;
static uint32_t ring_anchor_frame,ring_anchor_seconds;
static int ring_anchor_set;
static uint32_t ring_retry_frame=UINT32_MAX;
static int ring_failed,ring_verified;
static unsigned char *ring_checkpoint;
static uint32_t checkpoint_capacity;

static int ring_cache_path(char *path,size_t cap,const char *dir,uint32_t frame)
{
    int n=snprintf(path,cap,"%s/cache/%u.checkpoint",dir,frame);
    return n>0 && (size_t)n<cap;
}

static uint32_t ring_origin_seconds(uint32_t frame)
{
    uint64_t n=ring_anchor_seconds;
    if(frame>=ring_anchor_frame)n+=(frame-ring_anchor_frame)/rewind_fps;
    return n>UINT32_MAX?UINT32_MAX:(uint32_t)n;
}
static int ring_write_number(const char *dir,const char *name,uint32_t value)
{
    char path[QS_PATH],tmp[QS_PATH],tempname[64],text[32];
    int n=snprintf(tempname,sizeof tempname,"%s.tmp",name);
    if(n<0 || (size_t)n>=sizeof tempname ||
       !join(path,sizeof path,dir,name) ||
       !join(tmp,sizeof tmp,dir,tempname))return 0;
    n=snprintf(text,sizeof text,"%u",value);
    if(n<=0 || (size_t)n>=sizeof text || !qs_write(tmp,text,(size_t)n)){
        unlink(tmp);return 0;
    }
    if(rename(tmp,path)==0)return 1;
    unlink(tmp);return 0;
}
static int ring_record_origin(const char *dir,uint32_t frame)
{
    return ring_write_number(dir,"origin.time",ring_origin_seconds(frame)) &&
           ring_write_number(dir,"origin.frame",frame);
}

static void ring_tick(uintptr_t app,const char *dir)
{
    if(ring_failed || !dir)return;
    /* Never follow a capture path into a persistent suspend point.
       The exact title must match the validated original SRAM path. */
    const char *title=strrchr(game,'/');
    char expected[QS_PATH];
    if(!title || snprintf(expected,sizeof expected,
       "/var/cache/clover/volatile%s/suspendpoint0/rollback/nes-rewind",title)<0 ||
       (!same_path(dir,expected) &&
       !same_path(dir,"/var/cache/clover/volatile/rollback/rollback/nes-rewind"))){
        rmsg("Rolling capture refused: unexpected output path");
        ring_failed=1;return;
    }
    if(!ring_verified){
        if(!mapped(app,816,1))return;
        ring_verified=1;
    }
    /* Cheap frame checks first; avoid /proc/maps and I/O per SDL poll. */
    uint32_t frame=word(app+REPLAY_FRAME);
    uint32_t boundary=frame-frame%ring_period;
    uint32_t origin=boundary>ring_history?boundary-ring_history:0;
    if(ring_origin!=UINT32_MAX && origin<=ring_origin)return;
    if(frame==ring_retry_frame)return;
    ring_retry_frame=frame;
    if(!mapped(app,816,1) || !mapped((uintptr_t)manager,380,1) ||
       word(app+584)!=app || word(app+120)!=(uintptr_t)manager ||
       !mapped(layout->cut_start,12,0) ||
       word(layout->cut_start)!=0xe5903004u ||
       word(layout->cut_start+4)!=0xe92d4ff0u ||
       word(layout->cut_start+8)!=0xe1a09000u){
        rmsg("Rolling capture refused: unexpected native layout");
        ring_failed=1;return;
    }
    uintptr_t rec=word(app+REPLAY_RECORDER);
    if(!mapped(rec,40,0) || word(rec+4)!=1 ||
       word((uintptr_t)manager+4)!=2 ||
       *(volatile unsigned char *)(manager+64))return;

    char path[QS_PATH];
    if(!ring_cache_path(path,sizeof path,dir,origin)){
        ring_failed=1;return;
    }
    uint32_t cap=ring_state_capacity();
    if(!cap){ring_failed=1;rmsg("Rolling capture: unsupported state capacity");return;}
    if(!qs_kachi_state_valid(path,cap))return;
    if(checkpoint_capacity<cap){
        void *mem=realloc(ring_checkpoint,cap);
        if(!mem){ring_failed=1;return;}
        ring_checkpoint=mem;checkpoint_capacity=cap;
    }
    FILE *f=fopen(path,"rb");
    if(!f)return; /* Native recorder may not have published it yet. */
    size_t n=fread(ring_checkpoint,1,cap,f);
    int ok=n>54 && fgetc(f)==EOF &&
           !ferror(f) && !memcmp(ring_checkpoint,"HANASTATEv001",14);
    fclose(f);
    if(!ok)return;

    unsigned char *active=(unsigned char *)(app+784);
    if(ring_origin==UINT32_MAX){
        if(*active){
            rmsg("Rolling capture refused: unexpected active cut");
            ring_failed=1;return;
        }
        /* Native allocation/initialization exactly as in successful v6. */
        int started=((int (*)(void *,void *))(uintptr_t)layout->cut_start)
            ((void *)(app+580),(void *)(app+792));
        if(!started){
            rmsg("Rolling capture: native start failed");
            ring_failed=1;return;
        }
        report("Rolling native cut started",started);
    }else if(*active!=1 || word(app+788)!=ring_origin){
        rmsg("Rolling capture: native cut unexpectedly changed");
        ring_failed=1;return;
    }
    uintptr_t buffer=word(app+800);
    uint32_t length=word(app+804),capacity=word(app+808);
    if(!ring_state_length(length) || capacity<length || capacity<n ||
       !mapped(buffer,n>length?n:length,1) ||
       memcmp((void *)buffer,"HANASTATEv001",14)){
        rmsg("Rolling capture: unexpected cut buffer");
        ring_failed=1;return;
    }
    if(!ring_anchor_set){
        ring_anchor_seconds=replay_start_time();
        ring_anchor_frame=0;
        ring_anchor_set=1;
    }
    if(!ring_record_origin(dir,origin)){
        rmsg("Rolling capture: could not write origin metadata");
        ring_failed=1;return;
    }
    memcpy((void *)buffer,ring_checkpoint,n);
    *(volatile uint32_t *)(app+804)=(uint32_t)n;
    *(volatile uint32_t *)(app+788)=origin;
    *active=1;
    uint32_t previous=ring_origin;
    ring_origin=origin;
    report("Rolling rewind origin frame",origin);
    if(previous!=UINT32_MAX){
        uint32_t old=previous;
        if(old%ring_period)old+=ring_period-old%ring_period;
        for(;old<origin;old+=ring_period){
            if(ring_cache_path(path,sizeof path,dir,old))unlink(path);
        }
    }
}

static void ring_fallback(uintptr_t app)
{
    if(!ring_failed || !getenv("KACHI_RING_DIR"))return;
    if(!mapped(app,816,1) || word(app+584)!=app ||
       word(app+120)!=(uintptr_t)manager)return;
    uintptr_t rec=word(app+REPLAY_RECORDER);
    if(!mapped(rec,40,1) || word(rec+4)>1)return;
    *(volatile unsigned char *)(app+784)=0;
    *(volatile uint32_t *)(rec+4)=0;
    unsetenv("KACHI_RING_DIR");
    rmsg("Rolling capture disabled; state-only shortcuts remain available");
}
/* A live recorder is eligible only when our own native cut is active.
   Ordinary (non-recording) quicksave/load keeps the prior behavior. */
static int ring_available(uintptr_t app)
{
    const char *dir=getenv("KACHI_RING_DIR");
    return dir && *dir && !ring_failed && ring_verified &&
           ring_origin!=UINT32_MAX && mapped(app,816,0) &&
           word(app+788)==ring_origin &&
           *(const unsigned char *)(app+784)==1;
}
static int ring_copy(const char *from,const char *to,size_t limit)
{
    FILE *f=fopen(from,"rb");
    if(!f)return 0;
    long len;
    if(fseek(f,0,SEEK_END) || (len=ftell(f))<=0 ||
       (unsigned long)len>limit || fseek(f,0,SEEK_SET)){
        fclose(f);return 0;
    }
    void *buf=malloc((size_t)len);
    if(!buf){fclose(f);return 0;}
    int ok=fread(buf,1,(size_t)len,f)==(size_t)len && !ferror(f);
    fclose(f);
    if(ok)ok=qs_write(to,buf,(size_t)len);
    free(buf);return ok;
}
static int ring_cut_name(const char *name)
{
    const char *q=name;
    for(unsigned i=0;i<40;++i){
        char c=*q++;
        if(!((c>='0' && c<='9') || (c>='a' && c<='f') ||
             (c>='A' && c<='F')))return 0;
    }
    if(*q++!='_')return 0;
    const char *first=q;
    while(*q>='0' && *q<='9')++q;
    return q>first && q-first<=10 && !strcmp(q,".inputs");
}
/* Ensure that the native cut directory is empty before invoking its writer,
   then accept exactly the pair generated by that invocation. */
static int ring_find_cut(const char *dir,int empty,char *clip,size_t cap)
{
    DIR *d=opendir(dir);
    if(!d)return 0;
    struct dirent *e;
    unsigned count=0,inputs=0;
    int ok=1;
    for(;;){
        errno=0;e=readdir(d);
        if(!e){if(errno)ok=0;break;}
        if(!strcmp(e->d_name,".") || !strcmp(e->d_name,".."))continue;
        ++count;
        if(!empty && ring_cut_name(e->d_name)){
            ++inputs;
            ok=ok && join(clip,cap,dir,e->d_name);
        }
    }
    closedir(d);
    return ok && (empty?count==0:count==2 && inputs==1);
}
static uint32_t ring_clip_frames(const char *path)
{
    unsigned char h[16];
    FILE *f=fopen(path,"rb");
    if(!f)return 0;
    int ok=fread(h,1,sizeof h,f)==sizeof h &&
        !memcmp(h,"INPU",4) && h[4]==0 && h[5]==0 && h[6]==0 && h[7]==6;
    fclose(f);
    return ok?((uint32_t)h[12]<<24)|((uint32_t)h[13]<<16)|
        ((uint32_t)h[14]<<8)|h[15]:0;
}
static int ring_export_save(uintptr_t app,const char *stage_dir)
{
    const char *dir=getenv("KACHI_RING_DIR");
    char cuts[QS_PATH],clip[QS_PATH],initial[QS_PATH],out[QS_PATH],
         cache[QS_PATH],src[QS_PATH],dst[QS_PATH],name[48];
    if(!ring_available(app) || !dir ||
       !join(cuts,sizeof cuts,dir,"cuts") ||
       !ring_find_cut(cuts,1,clip,sizeof clip))return 0;
    uint32_t end=word(app+REPLAY_FRAME);
    if(end<=ring_origin)return 1; /* No history yet: valid state-only save. */
    uintptr_t buffer=word(app+800);
    uint32_t length=word(app+804),capacity=word(app+808);
    if(!ring_state_length(length) || capacity<length ||
       !mapped(buffer,length,1) || memcmp((void *)buffer,"HANASTATEv001",14) ||
       !mapped(layout->cut_finish,12,0) || word(layout->cut_finish)!=0xe92d4ff0u ||
       word(layout->cut_finish+4)!=0xe1a07000u || word(layout->cut_finish+8)!=0xe590b0d0u)return 0;
    unsigned char *ring_saved_origin=malloc(length);
    if(!ring_saved_origin)return 0;
    memcpy(ring_saved_origin,(void *)buffer,length);
    int rc=((int (*)(void *))(uintptr_t)layout->cut_finish)((void *)(app+580));
    report("Quick save native cut returned",rc);
    /* Native finish clears length and active flag but keeps its allocation.
       Restore the exact previous origin so the live ring keeps recording. */
    if(word(app+800)!=buffer || word(app+808)<length || !mapped(buffer,length,1)){
        ring_failed=1;
        *(volatile unsigned char *)(app+784)=0;
        rmsg("Quick save: could not restore native cut origin");
        free(ring_saved_origin);
        return 0;
    }
    memcpy((void *)buffer,ring_saved_origin,length);
    free(ring_saved_origin);
    *(volatile uint32_t *)(app+804)=length;
    *(volatile uint32_t *)(app+788)=ring_origin;
    *(volatile unsigned char *)(app+784)=1;
    if(rc!=1 || !ring_find_cut(cuts,0,clip,sizeof clip))return 0;
    int n=snprintf(initial,sizeof initial,"%s.state",clip);
    if(n<=0 || (size_t)n>=sizeof initial ||
       !qs_kachi_state_valid(initial,ring_state_capacity()))return 0;
    uint32_t frames=ring_clip_frames(clip);
    int ok=frames==end-ring_origin && frames<=ring_history+ring_period+60u &&
        join(out,sizeof out,stage_dir,"rollback/nes-rewind") &&
        mkdir(out,0700)==0 && join(cache,sizeof cache,out,"cache") &&
        mkdir(cache,0700)==0 &&
        join(dst,sizeof dst,out,"capture.inputs") && ring_copy(clip,dst,4u*1024u*1024u) &&
        join(dst,sizeof dst,cache,"0.checkpoint") && ring_copy(initial,dst,ring_state_capacity()) &&
        ring_write_number(out,"start.time",ring_origin_seconds(ring_origin));
    /* Rebase periodic checkpoints. After a quickload the first origin may
       not be on the 600-frame grid: let replay build those checkpoints
       itself until the rolling start catches up to the grid. */
    if(ok && ring_origin%ring_period==0){
        for(uint32_t rel=ring_period;rel<frames;rel+=ring_period){
            if(!ring_cache_path(src,sizeof src,dir,ring_origin+rel)) {ok=0;break;}
            if(access(src,F_OK)!=0)continue;
            snprintf(name,sizeof name,"%u.checkpoint",rel);
            if(!join(dst,sizeof dst,cache,name) ||
               !qs_kachi_state_valid(src,ring_state_capacity()) ||
               !ring_copy(src,dst,ring_state_capacity())){ok=0;break;}
        }
    }
    if(ok)ok=qs_sync_dir(cache) && qs_sync_dir(out);
    /* These exact two files were generated in an initially empty volatile
       directory, not in a persistent slot. Remove them even on stage failure
       so the native quit path can publish its final rolling cut. */
    int removed=unlink(clip)==0;
    if(unlink(initial))removed=0;
    if(!removed)rmsg("Quick save: could not clear temporary cut");
    if(ok && removed)report("Quick save rewind frames",frames);
    return ok && removed;
}
/* Rewind continuation is a NEW recording, not an append to replay.
   Native stream is embedded at app+660 (rec+32); its virtual +12
   reset releases input arrays and zeros the capture
   counters. Native duplicate-checkpoint cleanup calls
   the checkpoint destructor. Apply that same operation
   to each entry in the private replay checkpoint vector. */
static int ring_resume(uintptr_t app,uintptr_t rec,uint32_t seconds)
{
    const char *dir=getenv("KACHI_RING_DIR");
    char cache[QS_PATH],cuts[QS_PATH],path[QS_PATH],unused[QS_PATH];
    if(!dir || !same_path(dir,"/var/cache/clover/volatile/rollback/rollback/nes-rewind")
       || !cancel_paths_ok() || !mapped(app,816,1) || !mapped(rec,40,1) ||
       word(rec+4)!=0 || word(app+REPLAY_APP_MODE)!=0 ||
       word(rec+32)!=app+660 || word(app+660)!=layout->stream_vt ||
       !mapped(layout->stream_vt,24,0) || word(layout->stream_vt+12)!=layout->reset_capture ||
       !mapped(layout->reset_capture,12,0) || word(layout->reset_capture)!=0xe92d4ff0u ||
       word(layout->reset_capture+4)!=layout->reset_movw || word(layout->reset_capture+8)!=0xe3405009u ||
       !mapped(layout->free_checkpoint,12,0) || word(layout->free_checkpoint)!=0xe590100cu ||
       word(layout->free_checkpoint+4)!=0xe92d4038u || word(layout->free_checkpoint+8)!=0xe1a04000u ||
       !mapped(layout->cut_start,12,0) || word(layout->cut_start)!=0xe5903004u ||
       word(layout->cut_start+4)!=0xe92d4ff0u || word(layout->cut_start+8)!=0xe1a09000u ||
       !join(cache,sizeof cache,dir,"cache") ||
       !join(cuts,sizeof cuts,dir,"cuts") ||
       !ring_find_cut(cuts,1,unused,sizeof unused)){
        rmsg("Rewind resume: unexpected recording layout or nonempty cut directory");
        return 0;
    }
    unsigned count=word(app+644),capacity=word(app+648);
    uintptr_t entries=word(app+640);
    if(count>capacity || count>1024u ||
       (count && !mapped(entries,(size_t)count*24u,1)))return 0;
    if(*(volatile unsigned char *)(app+784)){
        rmsg("Rewind resume: debug cut still active");
        /* Never let a replay-only cut finalize over the new state. */
        *(volatile unsigned char *)(app+784)=0;
        return 0;
    }
    /* Clear only native checkpoint files inside the private volatile
       cache. Original slot/cache and private replay source are untouched. */
    DIR *d=opendir(cache);
    if(!d)return 0;
    int ok=1;
    struct dirent *e;
    for(;;){
        errno=0;e=readdir(d);
        if(!e){if(errno)ok=0;break;}
        if(!strcmp(e->d_name,".") || !strcmp(e->d_name,".."))continue;
        const char *q=e->d_name;
        while(*q>='0' && *q<='9')++q;
        if(q==e->d_name || strcmp(q,".checkpoint") ||
           !join(path,sizeof path,cache,e->d_name) || unlink(path)){
            ok=0;break;
        }
    }
    closedir(d);
    if(!ok)return 0;
    /* Snapshot the selected state before resetting frame counters.
       The native routine handles both paused and running VM states. */
    if(!((int (*)(void *,void *))(uintptr_t)layout->cut_start)
         ((void *)(app+580),(void *)(app+792)))return 0;
    uintptr_t buf=word(app+800);
    uint32_t len=word(app+804);
    if(!ring_state_length(len) || word(app+808)<len ||
       !mapped(buf,len,0) ||
       memcmp((void *)buf,"HANASTATEv001",14))return 0;
    ring_anchor_set=1;
    ring_anchor_frame=0;
    ring_anchor_seconds=seconds;
    if(!ring_record_origin(dir,0) || !ring_write_number(dir,"start.time",seconds) ||
       !ring_cache_path(path,sizeof path,dir,0) ||
       !qs_write(path,(const void *)buf,len))return 0;
    /* Use native reset rather than poking the capture's dynamic arrays.
       Destroy old checkpoint entries before setting their count to zero. */
    ((void (*)(void *))(uintptr_t)layout->reset_capture)((void *)(app+660));
    for(unsigned i=count;i>0;--i)
        ((void (*)(void *))(uintptr_t)layout->free_checkpoint)((void *)(entries+(i-1)*24u));
    *(volatile uint32_t *)(app+644)=0;
    *(volatile uint32_t *)(app+REPLAY_FRAME)=0;
    *(volatile uint32_t *)(app+788)=0;
    *(volatile unsigned char *)(app+784)=1;
    *(volatile uint32_t *)(rec+4)=1;
    ring_origin=0;
    ring_retry_frame=UINT32_MAX;
    ring_failed=0;
    ring_verified=1;
    rmsg("Rewind resume: fresh rolling recording started");
    report("Rewind resume playtime anchor",seconds);
    return 1;
}

/* A live load is a timeline discontinuity. Keep the native recorder's
   absolute frame counter but start the active native cut at the newly
   restored state; old checkpoints must not cross that discontinuity. */
static void ring_after_load(uintptr_t app,uint32_t seconds,uint32_t before)
{
    const char *dir=getenv("KACHI_RING_DIR");
    if(!dir || !*dir || !ring_verified || ring_failed)return;
    if(!mapped(app,816,1))return;
    uintptr_t rec=word(app+REPLAY_RECORDER);
    if(!mapped(rec,40,0) || word(rec+4)!=1){
        *(volatile unsigned char *)(app+784)=0;ring_failed=1;
        rmsg("Quick load: native recorder stopped; rewind disabled");return;
    }
    uint32_t previous=ring_origin,frame=word(app+REPLAY_FRAME);
    /* Restore uses the manager, not the recorder: fail closed if this
       firmware unexpectedly rewinds the absolute recording frame counter. */
    *(volatile unsigned char *)(app+784)=0;
    if(before==UINT32_MAX || previous==UINT32_MAX || frame<before || frame<previous ||
       word((uintptr_t)manager+4)!=2 ||
       !((int (*)(void *,void *))(uintptr_t)layout->cut_start)
           ((void *)(app+580),(void *)(app+792))){
        ring_failed=1;rmsg("Quick load: could not start new rewind origin");return;
    }
    uint32_t len=word(app+804);
    if(!ring_state_length(len) || word(app+808)<len ||
       !mapped(word(app+800),len,0) ||
       memcmp((void *)(uintptr_t)word(app+800),"HANASTATEv001",14)){
        ring_failed=1;rmsg("Quick load: unexpected new origin buffer");return;
    }
    ring_anchor_set=1;
    ring_anchor_frame=frame;
    ring_anchor_seconds=seconds;
    if(!ring_record_origin(dir,frame)){
        ring_failed=1;rmsg("Quick load: could not publish new rewind origin");return;
    }
    *(volatile uint32_t *)(app+788)=frame;
    *(volatile unsigned char *)(app+784)=1;
    ring_origin=frame;
    ring_retry_frame=UINT32_MAX;
    char path[QS_PATH];
    uint32_t old=previous-previous%ring_period;
    for(;old<=frame;old+=ring_period){
        if(ring_cache_path(path,sizeof path,dir,old))unlink(path);
        if(old>UINT32_MAX-ring_period)break;
    }
    report("Quick load new rewind origin frame",frame);
}

/* Full input stream is scratch only. The native cut written on quit is
   the sole persisted input stream. Never follow an arbitrary env path. */
__attribute__((destructor))
static void ring_cleanup(void)
{
    const char *dir=getenv("KACHI_RING_SCRATCH");
    const char *prefix="/tmp/kachi-ring-stream.";
    if(!dir || strncmp(dir,prefix,strlen(prefix)) ||
       strlen(dir)!=strlen(prefix)+6 || strchr(dir+strlen(prefix),'/'))return;
    char path[QS_PATH];
    if(join(path,sizeof path,dir,"full.inputs"))unlink(path);
    rmdir(dir);
}

/* Capture the original caller's r4 (application this pointer) and LR
   before a compiler-generated prologue can reuse them. On normal SDL
   callers, dispatch simply forwards the event. */
__asm__(
    ".text\n"
    ".align 2\n"
    ".arm\n"
    ".global SDL_PollEvent\n"
    ".type SDL_PollEvent,%function\n"
    "SDL_PollEvent:\n"
    "mov r1,r4\n"
    "mov r2,lr\n"
    "b kachi_poll_dispatch\n"
    ".size SDL_PollEvent,.-SDL_PollEvent\n"
);
__attribute__((used,noinline,visibility("hidden")))
int kachi_poll_dispatch(void *event,uintptr_t app,uintptr_t caller)
{
    int rc=kachi_poll(event);
    if(rc || !layout || (caller!=layout->poll_a && caller!=layout->poll_b)) return rc;
    if(!initialized){
        initialized=1;
        uint32_t seconds;
        if(!kachi_playtime_get(&seconds) ||
           !rewind_game_directory()){
            report("Missing updated playtime helper or SNES slot layout; shortcuts disabled, PID",getpid());
            return rc;
        }
        enabled=1;
        const char *fps=getenv("KACHI_REWIND_FPS");
        rewind_fps=fps && !strcmp(fps,"50")?50u:60u;
        ring_period=rewind_fps*10u;
        ring_history=ring_period*4u;
        report("Kachikachi poll hook ready, PID",getpid());
        report("Initial playtime seconds",seconds);
    }
    if(enabled && !ready){
        /* The first native poll can occur before state-manager setup. */
        if(!identify(app)){
            if(++identify_polls>=120){
                enabled=0;
                report("State manager could not be identified; shortcuts disabled",0);
            }
            return rc;
        }
        ready=1;
    }
    if(enabled && ready){
        const char *probe_mode=getenv("KACHI_REPLAY_PROBE");
        if(probe_mode && !strcmp(probe_mode,"1"))replay_probe(app);
        else {
            const char *ring_dir=getenv("KACHI_RING_DIR");
            const char *record_mode=getenv("KACHI_RECORD_CUT_PROBE");
            if(ring_dir && *ring_dir)ring_tick(app,ring_dir);
            else if(record_mode && !strcmp(record_mode,"1"))record_cut_probe(app);
            ring_fallback(app);
            poll_actions(app);
        }
    }
    return rc;
}
#else
/* Allows ordinary host compilation of the non-ARM fallback. */
int SDL_PollEvent(void *event)
{
    return kachi_poll(event);
}
#endif
