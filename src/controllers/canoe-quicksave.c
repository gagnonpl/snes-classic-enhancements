/* Controller enhancements: native Canoe quick save/load (development v6).
 * Link with controller-remap.c, pad.c and quick-slot.c.
 * Tested target executable MD5: 3a9abc86ebb61283dd461adcf87284ee.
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

/* The same native rollback context controls both gameplay recording and
 * the rewind UI. It switches from mode 2 (replay) to mode 1 (record)
 * when resuming at a checkpoint, including within the same process.
 * Read the live flag, not the initial command-line option. */
int qs_native_controls_active(void)
{
    static const unsigned char mode_sig[] = {
        0x70,0x56,0x03,0xe3, 0x22,0x50,0x40,0xe3,
        0x00,0xc0,0x95,0xe5, 0xcc,0xe3,0x9c,0xe5,
        0x02,0x00,0x5e,0xe3
    };
    static int verified, ctx_readable;
    static uintptr_t checked_ctx;
    if(!verified) {
        const void *code=(const void *)(uintptr_t)0x1df2c;
        verified=mapped(code,sizeof mode_sig,0) &&
            !memcmp(code,mode_sig,sizeof mode_sig) &&
            mapped((const void *)(uintptr_t)0x223670,4,0) ? 1 : -1;
    }
    if(verified<0)return 1; /* unknown revision: preserve native controls */
    uintptr_t ctx=*(const volatile uint32_t *)(uintptr_t)0x223670;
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
        (void (*)(const char *, int))(uintptr_t)0x175fc;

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
    uint32_t (*get_ticks)(void)=(uint32_t (*)(void))(uintptr_t)0x16e0c;
    const volatile uint32_t *base=(const volatile uint32_t *)(uintptr_t)0x1e20b4;
    const volatile unsigned char *tracking=(const volatile unsigned char *)(uintptr_t)0x1e2144;
    if(!*tracking){report("Playtime tracking not active",0);return 0;}
    uint32_t elapsed=base[34]+(uint32_t)(get_ticks()-base[35])/1000;
    char time[32];int n=snprintf(time,sizeof time,"%u",(unsigned)elapsed);
    report("Playtime seconds",elapsed);
    return n>0 && (size_t)n<sizeof time && qs_write(path,time,(size_t)n);
}
static void restore_time(uint32_t seconds)
{
    uint32_t (*get_ticks)(void)=(uint32_t (*)(void))(uintptr_t)0x16e0c;
    volatile uint32_t *base=(volatile uint32_t *)(uintptr_t)0x1e20b4;
    if (*(const volatile unsigned char *)(uintptr_t)0x1e2144) {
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

typedef unsigned (*pack_fn)(void *, void *, unsigned);

static int export_ring(uintptr_t rollback, unsigned count, unsigned next,
                       const unsigned char hash[20], pack_fn pack,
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
        /* Stock compression wrapper 0x3771c caches packed data when raw
         * flag is set. We pack into our own buffer instead, so the ring
         * flags and its compressed buffers are left unchanged. */
        if (entry[RAW_FLAG] == 1) {
            report("Serializing raw snapshot", i);
            size = pack(entry + ENTRY_DATA, encoded, PACK_CAPACITY);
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
    static const unsigned char checkpoint_sig[] = {
        0xaf,0x39,0x80,0xe2,0x44,0x19,0x09,0xe3,
        0xf0,0x4f,0x2d,0xe9,0x00,0x60,0xa0,0xe1
    };
    static const unsigned char reset_sig[] = {
        0x38,0x40,0x2d,0xe9,0x00,0x50,0xa0,0xe1,
        0xb0,0x43,0x90,0xe5,0x00,0x00,0x54,0xe3
    };
    static const unsigned char pack_sig[] = {
        0x84,0x3f,0x0f,0xe3,0x02,0x07,0x52,0xe3,
        0x1d,0x30,0x40,0xe3,0x00,0x00,0xa0,0x33
    };
    static const unsigned char hash_sig[] = {
        0x30,0x40,0x2d,0xe9,0x0c,0xd0,0x4d,0xe2,
        0x00,0x50,0xa0,0xe1,0x01,0x40,0xa0,0xe1
    };
    void (*checkpoint)(void *) = (void (*)(void *))(uintptr_t)0x20c40;
    void (*reset_recording)(void *) = (void (*)(void *))(uintptr_t)0x19eb94;
    unsigned (*pack)(void *, void *, unsigned) =
        (unsigned (*)(void *, void *, unsigned))(uintptr_t)0x51e6c;
    void (*sram_hash)(void *, const void *) =
        (void (*)(void *, const void *))(uintptr_t)0x2c008;

    if (memcmp((const void *)(uintptr_t)0x20c40, checkpoint_sig, sizeof checkpoint_sig) ||
        memcmp((const void *)(uintptr_t)0x19eb94, reset_sig, sizeof reset_sig) ||
        memcmp((const void *)(uintptr_t)0x51e6c, pack_sig, sizeof pack_sig) ||
        memcmp((const void *)(uintptr_t)0x2c008, hash_sig, sizeof hash_sig)) {
        report("Refusing: unexpected rollback function signatures", 0);
        return 0;
    }
    uintptr_t core = *(const volatile uint32_t *)(uintptr_t)0x1dff84;
    uintptr_t rollback = *(const volatile uint32_t *)(uintptr_t)0x223670;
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
    if (!*(const volatile unsigned char *)(uintptr_t)0x1e2109) {
        report("Refusing: native SRAM hashing not enabled", 0);
        goto done;
    }

    /* Mirror the normal checkpoint path at 0x15ac00 / 0x15ac08.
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
     * checkpoint (at 0x15ad74). The native input segments carry their own
     * native metadata; there is only one sram.hash file in the directory. */
    const void *sram = (const void *)(uintptr_t)
        *(const volatile uint32_t *)(core + 311296 + 3528);
    report("Calling native SRAM hash", 0);
    sram_hash(hash, sram);
    report("Native SRAM hash size", (long)sizeof hash);
    ok = export_ring(rollback, *count, *next, hash, pack, encoded, stage);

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

static int signatures_ok(void)
{
    static const struct { uintptr_t addr; unsigned char bytes[16]; } sigs[] = {
        {0x175fc, {0x00,0x00,0x51,0xe3,0x00,0x20,0xa0,0xe1,
                   0xf0,0x4f,0x2d,0xe9,0x59,0xdf,0x4d,0xe2}},
        {0x16e0c, {0x01,0xc6,0x8f,0xe2,0xbf,0xca,0x8c,0xe2,
                   0x58,0xfb,0xbc,0xe5,0x00,0x00,0x00,0x00}},
        {0x51dd4, {0x30,0x40,0x2d,0xe9,0x00,0x50,0x52,0xe2,
                   0x2c,0xd0,0x4d,0xe2,0x15,0x00,0x00,0x1a}},
        {0x37a08, {0xaf,0x39,0x80,0xe2,0xf0,0xc3,0x05,0xe3,
                   0x03,0x3a,0x83,0xe2,0x07,0xc0,0x40,0xe3}},
        {0x54d98, {0xf0,0x4f,0x2d,0xe9,0x84,0x4f,0x0f,0xe3,
                   0x1d,0x40,0x40,0xe3,0x00,0x60,0xa0,0xe1}},
        {0x19eb94, {0x38,0x40,0x2d,0xe9,0x00,0x50,0xa0,0xe1,
                    0xb0,0x43,0x90,0xe5,0x00,0x00,0x54,0xe3}}
    };
    for (unsigned i = 0; i < sizeof sigs/sizeof sigs[0]; ++i) {
        const void *p = (const void *)sigs[i].addr;
        size_t len=sigs[i].addr==0x16e0c?12:sizeof sigs[i].bytes;
        if (!mapped(p,len,0) || memcmp(p,sigs[i].bytes,len)) return 0;
    }
    return 1;
}

static void load_slot(const char *game, unsigned slot)
{
    /* Normal mode-1 startup uses this exact packed-state decoder through
     * 0x1dafc. Its third argument is NULL, meaning restore the live core.
     * It also performs the native payload integrity check. */
    int (*native_load)(const void *, unsigned, void *) =
        (int (*)(const void *, unsigned, void *))(uintptr_t)0x51dd4;
    /* The same reset/reseed sequence used by the debug loader 0x20a8c. */
    unsigned char *(*next_entry)(void *) =
        (unsigned char *(*)(void *))(uintptr_t)0x37a08;
    void (*capture)(void *) = (void (*)(void *))(uintptr_t)0x54d98;
    void (*reset_inputs)(void *) = (void (*)(void *))(uintptr_t)0x19eb94;

    report("Requested slot", slot);
    if (!mapped((const void *)(uintptr_t)0x223670, 4, 0)) return;
    unsigned char *ctx = (unsigned char *)(uintptr_t)
        *(const volatile uint32_t *)(uintptr_t)0x223670;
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
            if(rc==2)report("Previous slot retained in .qsave-backup-slotN",slot);
            return;}
        if(rc==-1){report("Quick save visible but disk sync failed; backup retained, slot",slot);return;}
        report("Commit refused/failed; old slot preserved or in .qsave-backup-slotN",slot);
    }
    (void)qs_discard(stage);
    report("Quick save not committed",slot);
}
static int recorder_active(void)
{
    if(!mapped((const void *)(uintptr_t)0x223670,4,0))return 0;
    unsigned char *ctx=(unsigned char *)(uintptr_t)
        *(const volatile uint32_t *)(uintptr_t)0x223670;
    return mapped(ctx,RING_NEXT+4,1) && word(ctx+972)==1 && word(ctx+24)==1;
}
static void probe(void)
{
    const char *platform=getenv("CLOVER_CONTROLLER_PLATFORM");
    if(!platform || strcmp(platform,"snes"))return;
    if(!armed){
        armed=signatures_ok()?1:-1;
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
    if(!rc && caller==0xfd860)probe();
#endif
    return rc;
}
