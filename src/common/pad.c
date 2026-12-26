#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quick-slot.h"
/* On 32-bit ARM, link dlsym against the old libdl ABI on the Mini. */
#ifdef __arm__
extern void *compat_dlsym(void *, const char *);
__asm__(".symver compat_dlsym,dlsym@GLIBC_2.4");
#else
#define compat_dlsym dlsym
#endif
#define COUNT COUNT_PAD_BUTTONS
#pragma weak clover_controller_settings_v1
/* Canoe provides this optional runtime policy. NES rewind reads raw buttons
 * independently and does not provide this symbol. */
extern int qs_native_controls_active(void);
#pragma weak qs_native_controls_active
typedef void Pad;
static uint8_t (*real_get)(Pad *,int);
static Pad *(*real_open)(int);
static void *(*joystick)(Pad *);
static const char *(*joyname)(void *);
static int mapping[2][COUNT], ready;
static Pad *port1_pad;
static void (*real_close)(Pad *);
static int (*real_attached)(Pad *);
static unsigned load_combo, save_combo, suppressed;
/* One latch per shortcut. Treat both as initially down: a combination
 * already held when the game starts must be released before it can fire. */
static unsigned combo_down=3u;
static int native_controls(void) {
    if(!qs_native_controls_active || !qs_native_controls_active())return 0;
    /* Do not suppress native rewind controls or fire a chord held when
       leaving rewind. Require each shortcut to be released again. */
    combo_down=3u;
    suppressed=0;
    return 1;
}
static void init(void) {
    if (ready) return;
    real_close=compat_dlsym(RTLD_NEXT,"SDL_GameControllerClose");
    real_attached=compat_dlsym(RTLD_NEXT,"SDL_GameControllerGetAttached");
    real_get=compat_dlsym(RTLD_NEXT,"SDL_GameControllerGetButton");
    real_open=compat_dlsym(RTLD_NEXT,"SDL_GameControllerOpen");
    joystick=compat_dlsym(RTLD_NEXT,"SDL_GameControllerGetJoystick");
    joyname=compat_dlsym(RTLD_NEXT,"SDL_JoystickName");
    for (int p=0;p<2;p++) for(int i=0;i<COUNT;i++)mapping[p][i]=i;
    /* No provider means identity gameplay and no shortcuts, even with stale settings. */
    if(clover_controller_settings_v1)
        clover_controller_settings_v1(mapping,&load_combo,&save_combo);
    ready=1;
}
static int port(Pad *pad) {
    if(!pad || !joystick || !joyname)return -1;
    void *j=joystick(pad);
    const char *n=j?joyname(j):NULL;
    if(!n)return -1;
    if(!strcmp(n,"Nintendo Clovercon - controller1"))return 0;
    if(!strcmp(n,"Nintendo Clovercon - controller2"))return 1;
    return -1;
}
Pad *SDL_GameControllerOpen(int index) {
    init();
    if(!real_open)return NULL;
    Pad *p=real_open(index);
    int n=port(p);
    if(n==0)port1_pad=p;
    if(n>=0 && clover_controller_settings_v1) {
        FILE *f=fopen("/tmp/controller-remap-dev.log","a");
        if(f) {
            fprintf(f,"P%d %s mapping:",n+1,getenv("CLOVER_CONTROLLER_PLATFORM")?getenv("CLOVER_CONTROLLER_PLATFORM"):"none");
            for(int i=0;i<COUNT;i++)if(pad_assignable(i))fprintf(f," %d=%d",i,mapping[n][i]);
            fprintf(f,"\n");
            if(n==0)fprintf(f,"Quick load mask=%u; quick save mask=%u\n",load_combo,save_combo);
            fclose(f);
        }
    }
    return p;
}
uint8_t SDL_GameControllerGetButton(Pad *p,int b) {
    init();
    if(!real_get)return 0;
    int n=port(p);
    if(n==0)port1_pad=p;
    if(native_controls())return real_get(p,b);
    if(n>=0 && pad_assignable(b)) {
        b=mapping[n][b];
        if(b==-1)return 0; /* disabled logical button */
    }
    if(n==0 && b>=0 && b<COUNT && (suppressed&(1u<<b)))return 0;
    return real_get(p,b);
}
void SDL_GameControllerClose(Pad *p) {
    init();
    if(p==port1_pad){port1_pad=NULL;combo_down=3u;suppressed=0;}
    if(real_close)real_close(p);
}
/* Read physical SDL buttons directly, before mapping or suppression. */
unsigned qs_raw_mask(void) {
    init();
    Pad *p=port1_pad;
    if(!p || !real_get || (real_attached && !real_attached(p)))return 0;
    unsigned mask=0;
    for(int b=0;b<COUNT;++b)
        if((QS_BUTTONS&(1u<<b)) && real_get(p,b))mask|=1u<<b;
    return mask;
}
void qs_suppress(unsigned mask){suppressed=mask;}
enum qs_action qs_poll_shortcut(void) {
    init();
    if(native_controls() || (!load_combo&&!save_combo))return QS_NONE;
    if(!port1_pad || !real_get || (real_attached && !real_attached(port1_pad))){
        combo_down=3u;
        qs_suppress(0);
        return QS_NONE;
    }
    unsigned held=qs_raw_mask();
    suppressed&=held; /* released inputs resume normal game mapping */
    unsigned down=0;
    if(load_combo && (held&load_combo)==load_combo)down|=1u;
    if(save_combo && (held&save_combo)==save_combo)down|=2u;
    unsigned pressed=down&~combo_down;
    combo_down=down; /* rearm each chord when any of its own buttons is released */
    /* Do not intercept the complete Hakchi return-to-menu combination. */
    if((held&QS_RESERVED)==QS_RESERVED)return QS_NONE;
    /* Suppress only the newly activated shortcut buttons, not unrelated
       gameplay inputs. If both fire together, load wins; the other is
       consumed until its own button(s) are released and pressed again. */
    if(pressed&1u)suppressed|=load_combo;
    if(pressed&2u)suppressed|=save_combo;
    if(pressed&1u)return QS_LOAD;
    if(pressed&2u)return QS_SAVE;
    return QS_NONE;
}
