/* Controller enhancements: native Canoe quick save/load.
 * Link with controller-remap.c, pad.c and quick-slot.c.
 * Native entry points are selected by the exact executable revision.
 * Quicksave uses the selected native slot and preserves locked slots.
 * The old live rewind timeline is discarded after a successful restore.
 */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "quick-slot.h"

#ifdef __arm__
extern void *probe_dlsym(void *, const char *);
__asm__(".symver probe_dlsym,dlsym@GLIBC_2.4");
#else
#define probe_dlsym dlsym
#endif
static int (*real_poll)(void *);

#ifdef __arm__
#define LOG QS_LOG
#define RING_START 976u
#define ENTRY_SIZE 0x753f0u
#define META 479232u
#define RING_COUNT 0x2bfb70u
#define RING_NEXT 0x2bfb74u
#define PACK_MAX 524288u
static int armed;
static void report(const char *msg, long value)
{
    FILE *f = fopen(LOG, "a");
    if (f) { fprintf(f, "%s %ld\n", msg, value); fclose(f); }
}
static void report_path(const char *path)
{
    FILE *f = fopen(LOG, "a");
    if (f) { fprintf(f, "Persistent snapshot: %s\n", path); fclose(f); }
}
static uint32_t word(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}
static void put_word(unsigned char *p, uint32_t v)
{
    memcpy(p, &v, sizeof v);
}
static int mapped(const void *p, size_t size, int writing)
{
    uintptr_t a = (uintptr_t)p;
    if (!a || !size || size > UINTPTR_MAX - a) return 0;
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[256], flags[5];
    unsigned long lo, hi;
    int ok = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%lx-%lx %4s", &lo, &hi, flags) == 3 &&
            flags[0] == 'r' && (!writing || flags[1] == 'w') &&
            a >= lo && a + size <= hi) { ok = 1; break; }
    }
    fclose(f);
    return ok;
}

/* The fixed mappings are valid only for the three audited non-PIE ARM
 * executables. The size/FNV-1a fingerprint identifies the whole file; also
 * compare native entry-point bytes with the executable before using them. */
struct canoe_profile {
    const char *name;
    unsigned size;
    uint64_t fingerprint;
    uintptr_t poll_return, mode_code, context, core, settings;
    uintptr_t shot, ticks, checkpoint, reset, pack, hash, load, next, capture;
    int pack_six_args;
};
static const struct canoe_profile profiles[] = {
    {
        "USA/EUR 2.0.13/14", 1836012, UINT64_C(0x3dbdb051edd4da6a),
        0xfd860, 0x1df2c, 0x223670, 0x1dff84, 0x1e20b4,
        0x175fc, 0x16e0c, 0x20c40, 0x19eb94, 0x51e6c, 0x2c008,
        0x51dd4, 0x37a08, 0x54d98, 0
    }, {
        "USA/EUR 2.0.7", 1863836, UINT64_C(0xb51ef72901909b9a),
        0x103150, 0x1f104, 0x1e7420, 0x1e7424, 0x2d9af8,
        0x175a4, 0x16db0, 0x22484, 0x1a58cc, 0x53764, 0x329c8,
        0x536cc, 0x3bff4, 0x5678c, 0
    }, {
        "SHVC 2.0.12", 1863500, UINT64_C(0xb1a356324c106d56),
        0x103294, 0x1f104, 0x1e8d04, 0x1e6ae0, 0x1e8bf8,
        0x175a4, 0x16db0, 0x224a4, 0x1a566c, 0x4cb0c, 0x32bd8,
        0x52f28, 0x3c1ac, 0x52fc0, 1
    }
};
static const struct canoe_profile *profile;
const unsigned canoe_profiles_abi_v1 = 1;

static int code_matches(FILE *f, uintptr_t address, size_t len)
{
    unsigned char code[20];
    return len <= sizeof code && mapped((void *)address,len,0) &&
        !fseek(f,(long)(address-0x10000u),SEEK_SET) &&
        fread(code,1,len,f)==len && !memcmp(code,(void *)address,len);
}

static int select_profile(void)
{
    static int checked;
    if(checked)return profile!=NULL;
    checked=1;
    FILE *f=fopen("/proc/self/exe","rb");
    if(!f)return 0;
    uint64_t fingerprint=UINT64_C(14695981039346656037);
    unsigned char block[4096];
    size_t n, size=0;
    while((n=fread(block,1,sizeof block,f))!=0) {
        size+=n;
        if(size>1863836u)goto done;
        for(size_t i=0;i<n;++i)
            fingerprint=(fingerprint^block[i])*UINT64_C(1099511628211);
    }
    if(ferror(f))goto done;
    for(unsigned i=0;i<sizeof profiles/sizeof profiles[0];++i) {
        const struct canoe_profile *p=&profiles[i];
        if(size!=p->size || fingerprint!=p->fingerprint)continue;
        const uintptr_t functions[]={p->poll_return,p->mode_code,p->shot,
            p->checkpoint,p->reset,p->pack,p->hash,p->load,p->next,p->capture};
        for(unsigned j=0;j<sizeof functions/sizeof functions[0];++j)
            if(!code_matches(f,functions[j],16))goto done;
        if(!code_matches(f,p->ticks,12) ||
            !mapped((void *)p->context,4,0) ||
            !mapped((void *)p->core,4,0) ||
            !mapped((void *)p->settings,0x94,1))goto done;
        profile=p;
        report(p->name,getpid());
        break;
    }
done:
    fclose(f);
    if(!profile)report("Unsupported Canoe executable or runtime signatures, PID",getpid());
    return profile!=NULL;
}

/* The same native rollback context controls gameplay and the rewind UI.
 * Read the live mode, not the initial command line. */
int qs_native_controls_active(void)
{
    static int ctx_readable;
    static uintptr_t checked_ctx;
    if(!select_profile())return 1; /* unknown revision: preserve native controls */
    uintptr_t ctx=*(const volatile uint32_t *)profile->context;
    if(!ctx) {
        checked_ctx=0;
        return 0; /* no rollback context means ordinary gameplay */
    }
    if(ctx!=checked_ctx) {
        checked_ctx=ctx;
        ctx_readable=!(ctx&3u) && mapped((const void *)ctx,976,0);
    }
    if(!ctx_readable)return 1;
    return *(const volatile uint32_t *)(ctx+972)>1u;
}

static int screenshot(const char *path)
{
    static const unsigned char magic[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    unsigned char header[8];
    void (*native_shot)(const char *, int) =
        (void (*)(const char *, int))(profile->shot);

    report("Calling native screenshot", 0);
    native_shot(path, 1);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int ok = fread(header, 1, sizeof header, f) == sizeof header &&
             !memcmp(header, magic, sizeof magic);
    long size = -1;
    if (ok && fseek(f, 0, SEEK_END) == 0) size = ftell(f);
    fclose(f);
    if (size <= 8) {
        unlink(path);
        return 0;
    }
    report("Screenshot PNG size", size);
    return qs_sync_file(path);
}


static int playtime(const char *path)
{
    uint32_t (*get_ticks)(void)=(uint32_t (*)(void))(profile->ticks);
    const volatile uint32_t *base=(const volatile uint32_t *)(profile->settings);
    const volatile unsigned char *tracking=(const volatile unsigned char *)(profile->settings+0x90);
    if(!*tracking){report("Playtime tracking not active",0);return 0;}
    uint32_t elapsed=base[34]+(uint32_t)(get_ticks()-base[35])/1000;
    char time[32];int n=snprintf(time,sizeof time,"%u",(unsigned)elapsed);
    report("Playtime seconds",elapsed);
    return n>0 && (size_t)n<sizeof time && qs_write(path,time,(size_t)n);
}
static void restore_time(uint32_t seconds)
{
    uint32_t (*get_ticks)(void)=(uint32_t (*)(void))(profile->ticks);
    volatile uint32_t *base=(volatile uint32_t *)(profile->settings);
    if (*(const volatile unsigned char *)(profile->settings+0x90)) {
        base[34]=seconds;
        base[35]=get_ticks();
        report("Restored playtime seconds",seconds);
    }
}
enum {
    RING_SLOTS = 6,
    ENTRY_DATA = 24,
    PACK_CAPACITY = PACK_MAX,
    META_BASE = 479232,
    RAW_FLAG = META_BASE + 953,
    INPUT_PTR = META_BASE + 964,
    INPUT_SIZE = META_BASE + 968,
    INPUT_CAPACITY = META_BASE + 972
};

static unsigned physical_index(unsigned next, unsigned count, unsigned i)
{
    return (next + RING_SLOTS - count + i) % RING_SLOTS;
}

static uint32_t read_word(const unsigned char *ptr)
{
    uint32_t value;
    memcpy(&value, ptr, sizeof value);
    return value;
}

/* Refuse to read an invalid heap range if a field is not as expected. */
static int readable(const void *memory, size_t size)
{
    uintptr_t address = (uintptr_t)memory;
    if (!address || !size || size > UINTPTR_MAX - address) return 0;
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[256], permissions[5];
    unsigned long lo, hi;
    int ok = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%lx-%lx %4s", &lo, &hi, permissions) == 3 &&
            permissions[0] == 'r' && address >= lo &&
            address + size <= hi) {
            ok = 1;
            break;
        }
    }
    fclose(f);
    return ok;
}

/* SHVC has the same v3 checkpoint format but exposes two metadata
 * pointers and the core explicitly in its native six-argument packer.
 * Mirror its stock compression wrapper without changing the ring entry. */
static unsigned pack_entry(unsigned char *entry, unsigned char *encoded)
{
    unsigned char *data=entry+ENTRY_DATA;
    if(profile->pack_six_args) {
        typedef unsigned (*pack6_fn)(void *,void *,void *,void *,void *,unsigned);
        void *core=(void *)(uintptr_t)*(const volatile uint32_t *)profile->core;
        return ((pack6_fn)profile->pack)(data,core,data+META+372,
                                       entry+475136+3696,encoded,PACK_CAPACITY);
    }
    typedef unsigned (*pack_fn)(void *,void *,unsigned);
    return ((pack_fn)profile->pack)(data,encoded,PACK_CAPACITY);
}

static int export_ring(uintptr_t rollback, unsigned count, unsigned next,
                       const unsigned char hash[20],
                       unsigned char *encoded, const char *directory)
{
    static const unsigned char magic[] = {
        0xf3,0x99,0x0d,0xe4,0x03,0x00,0x00,0x00
    };
    if (count < 2 || count > RING_SLOTS || next >= RING_SLOTS) return 0;
    char path[QS_PATH+32];

    for (unsigned i = 0; i < count; ++i) {
        unsigned index = physical_index(next, count, i);
        unsigned char *entry = (unsigned char *)(rollback + 976 +
                                                index * ENTRY_SIZE);
        report("Export logical snapshot", i);
        report("Export physical ring index", index);
        unsigned size;
        const unsigned char *data;
        /* The stock compression wrapper caches packed data when raw
         * flag is set. We pack into our own buffer instead, so the ring
         * flags and its compressed buffers are left unchanged. */
        if (entry[RAW_FLAG] == 1) {
            report("Serializing raw snapshot", i);
            size = pack_entry(entry, encoded);
            data = encoded;
        } else if (entry[RAW_FLAG] == 0) {
            report("Copying cached compressed snapshot", i);
            data = (const unsigned char *)(uintptr_t)read_word(entry + 8);
            size = read_word(entry + 12);
            if (size > PACK_CAPACITY || !readable(data, size)) goto fail;
        } else {
            report("Unexpected raw snapshot flag", entry[RAW_FLAG]);
            goto fail;
        }
        report("Snapshot bytes", size);
        if (size < sizeof magic || size > PACK_CAPACITY ||
            memcmp(data, magic, sizeof magic)) goto fail;
        snprintf(path, sizeof path, "%s/rollback/%u.break", directory, i);
        if (!qs_write(path, data, size)) goto fail;

        /* The final checkpoint has no input segment after it. Earlier
         * segments are produced and finalized by the native recorder. */
        if (i + 1 < count) {
            data = (const unsigned char *)(uintptr_t)read_word(entry + INPUT_PTR);
            size = read_word(entry + INPUT_SIZE);
            unsigned capacity = read_word(entry + INPUT_CAPACITY);
            report("Input recording bytes", size);
            if (size < 48 || size > capacity || size > 4194304 ||
                !readable(data, size) || memcmp(data, "# Sha1 ", 7)) goto fail;
            snprintf(path, sizeof path, "%s/rollback/%u.inputs", directory, i);
            if (!qs_write(path, data, size)) goto fail;
        }
    }
    snprintf(path, sizeof path, "%s/rollback/sram.hash", directory);
    if (!qs_write(path, hash, 20)) goto fail;
    report("Exported total checkpoints", count);
    return 1;

fail:
    report("Incomplete export discarded", 0);
    return 0;
}

static int rollback_snapshot(const char *stage)
{
    void (*checkpoint)(void *) = (void (*)(void *))profile->checkpoint;
    void (*reset_recording)(void *) = (void (*)(void *))profile->reset;
    void (*sram_hash)(void *, const void *) =
        (void (*)(void *, const void *))profile->hash;

    uintptr_t core = *(const volatile uint32_t *)(profile->core);
    uintptr_t rollback = *(const volatile uint32_t *)(profile->context);
    if (!core || (core & 3) || !rollback || (rollback & 3) ||
        !mapped((void *)rollback, RING_NEXT+4, 1) ||
        !mapped((void *)(core+311296+3528),4,0) ||
        *(const volatile uint32_t *)(rollback + 972) != 1) {
        report("Refusing: native recorder not active", 0);
        return 0;
    }

    /* Rewind ring: six entries starting at context+976. The index is the
     * next insertion position (not the most recently captured entry). */
    volatile uint32_t *count = (volatile uint32_t *)(rollback + 0x2bfb70);
    volatile uint32_t *next = (volatile uint32_t *)(rollback + 0x2bfb74);
    uint32_t old_count = *count, old_next = *next;
    uint32_t frames = *(const volatile uint32_t *)(rollback + 4);
    uint32_t phase = *(const volatile uint32_t *)(rollback + 24);
    report("Ring count", old_count);
    report("Ring next index", old_next);
    report("Recorder frames", frames);
    report("Recorder phase", phase);
    if (old_count < 1 || old_count > 6 || old_next >= 6 ||
        phase != 1 || frames == 0) {
        report("Refusing: recorder not in normal recording phase", 0);
        return 0;
    }

    unsigned char *entry = (unsigned char *)(rollback + 976 +
                           old_next * 0x753f0);
    /* The capture routine reads this field as a pointer at 0x5635c.
     * Report it for diagnosis; unlike the fabricated zero-filled v1
     * structure, this is an actual ring entry managed by Canoe. */
    report("Native entry pointer field", (long)
           *(const volatile uint32_t *)(entry + 24 + 0x72648));

    unsigned char *encoded = malloc(524288);
    unsigned char hash[20];
    int ok = 0;
    if (!encoded) goto done;
    if (!*(const volatile unsigned char *)(profile->settings+0x55)) {
        report("Refusing: native SRAM hashing not enabled", 0);
        goto done;
    }

    /* Mirror the normal periodic checkpoint path.
     * The first call finalizes the previous input segment, then captures
     * the present state in the native ring; the second starts a new segment. */
    report("Calling native checkpoint", 0);
    checkpoint((void *)rollback);
    report("Native checkpoint returned", 0);
    reset_recording((void *)rollback);
    report("Native recorder reset returned", 0);

    if (*next != (old_next + 1) % 6 ||
        *count != (old_count < 6 ? old_count + 1 : 6) ||
        entry[479232 + 952] != 1 || entry[479232 + 953] != 1) {
        report("Refusing: unexpected ring state after checkpoint", *next);
        goto done;
    }

    /* Match the stock writer's SRAM hash calculation for the latest
     * checkpoint. The native input segments carry their own
     * native metadata; there is only one sram.hash file in the directory. */
    const void *sram = (const void *)(uintptr_t)
        *(const volatile uint32_t *)(core + 311296 + 3528);
    report("Calling native SRAM hash", 0);
    sram_hash(hash, sram);
    report("Native SRAM hash size", (long)sizeof hash);
    ok = export_ring(rollback, *count, *next, hash, encoded, stage);

done:
    free(encoded);
    return ok;
}

static unsigned char *latest_snapshot(const char *game, unsigned slot, unsigned *size)
{
    char dir[QS_PATH+32], path[QS_PATH+64], latest[QS_PATH+64] = {0};
    snprintf(dir, sizeof dir, "%s/suspendpoint%u/rollback", game, slot);
    unsigned char *data = malloc(PACK_MAX + 1u);
    if (!data) return NULL;
    static const unsigned char magic[] = {0xf3,0x99,0x0d,0xe4,3,0,0,0};
    int gap = 0;
    /* Avoid stat() and its newer glibc ABI on modern ARM toolchains.
     * The last contiguous checkpoint (rather than 0.break) is the state
     * the native menu would restore in normal, non-replay mode. */
    for (unsigned i = 0; i <= 6; ++i) {
        snprintf(path, sizeof path, "%s/%u.break", dir, i);
        FILE *f = fopen(path, "rb");
        if (!f) {
            if (errno != ENOENT) { report("Cannot open checkpoint", i); goto fail; }
            gap = 1;
            continue;
        }
        if (i == 6 || gap) {
            fclose(f);
            report("Refusing: invalid checkpoint sequence", i);
            goto fail;
        }
        size_t n = fread(data, 1, PACK_MAX + 1u, f);
        int valid = !ferror(f) && n >= 64 && n <= PACK_MAX;
        fclose(f);
        if (!valid || memcmp(data, magic, sizeof magic)) {
            report("Refusing: not a version-3 native checkpoint", i);
            goto fail;
        }
        memcpy(latest, path, strlen(path)+1);
        *size = (unsigned)n;
    }
    if (!latest[0]) { report("No suspend point in slot", slot); goto fail; }
    report_path(latest);
    return data;
fail:
    free(data);
    return NULL;
}

static void load_slot(const char *game, unsigned slot)
{
    /* Normal mode-1 startup uses this exact packed-state decoder. Its third argument is NULL, meaning restore the live core.
     * It also performs the native payload integrity check. */
    int (*native_load)(const void *, unsigned, void *) =
        (int (*)(const void *, unsigned, void *))(profile->load);
    /* The same reset/reseed sequence used by the native debug loader. */
    unsigned char *(*next_entry)(void *) =
        (unsigned char *(*)(void *))(profile->next);
    void (*capture)(void *) = (void (*)(void *))(profile->capture);
    void (*reset_inputs)(void *) = (void (*)(void *))(profile->reset);

    report("Requested slot", slot);
    if (!mapped((const void *)(profile->context), 4, 0)) return;
    unsigned char *ctx = (unsigned char *)(uintptr_t)
        *(const volatile uint32_t *)(profile->context);
    if (!mapped(ctx, RING_NEXT+4, 1) || word(ctx+972) != 1 ||
        word(ctx+24) != 1) {
        report("Refusing: not in normal recording mode", 0); return;
    }
    unsigned count = word(ctx+RING_COUNT), next = word(ctx+RING_NEXT);
    report("Ring count before restore", count);
    report("Ring next before restore", next);
    if (count < 1 || count > 6 || next >= 6 || (count < 6 && next != count)) {
        report("Refusing: unexpected ring indices", 0); return;
    }

    uint32_t seconds;
    if(!qs_read_time(game,slot,&seconds)){report("Missing or invalid state.time",slot);return;}
    unsigned size = 0;
    unsigned char *data = latest_snapshot(game,slot,&size);
    if (!data) return;
    report("Packed snapshot size", size);
    report("Calling native packed-state loader", 0);
    int rc = native_load(data, size, NULL);
    report("Native packed-state loader returned", rc);
    free(data);
    if (rc != 1) return;

    /* Discard all previous timeline entries, but keep the native buffers
     * allocated. Reset exactly the metadata cleared by debug load. */
    report("Resetting old rewind timeline", 0);
    for (unsigned i = 0; i < 6; ++i) {
        unsigned char *e = ctx+RING_START+i*ENTRY_SIZE;
        put_word(e+12, 0);
        e[META+952] = 0; e[META+953] = 0;
        e[META+1004] = 0;
        put_word(e+META+968, 0);
        e[META+976] = 0;
        put_word(e+META+980, 0);
    }
    put_word(ctx+RING_COUNT, 0);
    put_word(ctx+RING_NEXT, 0);
    unsigned char *e = next_entry(ctx+RING_START);
    if (e != ctx+RING_START || word(ctx+RING_COUNT) != 1 ||
        word(ctx+RING_NEXT) != 1) {
        report("Unexpected native ring allocation", 0); return;
    }
    report("Capturing new rewind origin", 0);
    capture(e+24);
    e[META+952] = 1;
    e[META+953] = 1;
    report("Resetting input recorder", 0);
    reset_inputs(ctx);
    restore_time(seconds);
    report("Persistent live load complete", 1);
}


static void save_slot(const char *game,unsigned slot)
{
    char stage[QS_PATH],path[QS_PATH+32];
    if(!qs_stage(game,stage,sizeof stage)){
        report("Cannot stage suspend point",slot);return;
    }
    snprintf(path,sizeof path,"%s/state.png",stage);
    int ok=screenshot(path);
    snprintf(path,sizeof path,"%s/state.time",stage);
    ok=ok && playtime(path);
    ok=ok && rollback_snapshot(stage);
    if(ok){
        int rc=qs_commit(game,slot,stage);
        if(rc>0){report("Quick save complete, slot",slot);
            if(rc==2)report("Previous slot retained in .qsave-backup-slotN-*",slot);
            return;}
        if(rc==-1){report("Quick save visible but disk sync failed; backup retained, slot",slot);return;}
        report("Commit refused/failed; old slot preserved or in .qsave-backup-slotN-*",slot);
    }
    (void)qs_discard(stage);
    report("Quick save not committed",slot);
}
static int recorder_active(void)
{
    if(!mapped((const void *)(profile->context),4,0))return 0;
    unsigned char *ctx=(unsigned char *)(uintptr_t)
        *(const volatile uint32_t *)(profile->context);
    return mapped(ctx,RING_NEXT+4,1) && word(ctx+972)==1 && word(ctx+24)==1;
}
static void probe(void)
{
    const char *platform=getenv("CLOVER_CONTROLLER_PLATFORM");
    if(!platform || strcmp(platform,"snes"))return;
    if(!armed){
        armed=select_profile()?1:-1;
        report(armed==1?"Canoe quick save/load ready, PID":"Unsupported Canoe signatures, PID",getpid());
    }
    if(armed!=1)return;
    enum qs_action action=qs_poll_shortcut();
    /* SSH-driven request remains useful for diagnosis, but uses exactly
     * the same active slot, lock guard and commit path as the shortcut. */
    if(unlink("/tmp/canoe-qsave.request")==0) action=QS_SAVE;
    else if(unlink("/tmp/canoe-qload.request")==0) action=QS_LOAD;
    if(action==QS_NONE)return;
    if(!recorder_active()){report("Shortcut ignored: recorder not active",action);return;}
    char game[QS_PATH];unsigned slot=0;int locked=1;
    if(!qs_game_directory(game,sizeof game)||!qs_current_slot(game,&slot,&locked)){
        report("Refusing: cannot determine active slot/lock",0);return;
    }
    report(action==QS_SAVE?"Quick save requested, slot":"Quick load requested, slot",slot);
    if(action==QS_SAVE){
        if(locked){report("Quick save refused: slot locked",slot);return;}
        save_slot(game,slot);
    }else load_slot(game,slot);
}
#endif

int SDL_PollEvent(void *event)
{
#ifdef __arm__
    uintptr_t caller=(uintptr_t)__builtin_extract_return_addr(__builtin_return_address(0));
#endif
    if(!real_poll)real_poll=(int (*)(void *))probe_dlsym(RTLD_NEXT,"SDL_PollEvent");
    if(!real_poll)return 0;
    int rc=real_poll(event);
#ifdef __arm__
    if(!rc && select_profile() && caller==profile->poll_return)probe();
#endif
    return rc;
}
