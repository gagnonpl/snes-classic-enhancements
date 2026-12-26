/* Optional policy for NES. Linked directly into the Canoe controller helper. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quick-slot.h"
#define COUNT COUNT_PAD_BUTTONS
#ifndef CONFIG_PATH
#define CONFIG_PATH "/var/lib/clover/controller-enhancements.conf"
#endif
int qs_valid_combo(unsigned mask)
{
    if (!mask) return 1; /* disabled */
    if ((mask & ~QS_BUTTONS) || (mask & QS_RESERVED) == QS_RESERVED) return 0;
    unsigned n=0;
    for (unsigned m=mask; m; m &= m-1) ++n;
    return n>=1 && n<=3;
}
int qs_conflict(unsigned a, unsigned b)
{
    return a && b && ((a&b)==a || (a&b)==b);
}

void clover_controller_settings_v1(int mapping[2][COUNT],unsigned *load,unsigned *save)
{
    unsigned load_combo=0,save_combo=0;
    const char *mode=getenv("CLOVER_CONTROLLER_PLATFORM");
    if (mode && (!strcmp(mode,"snes") || !strcmp(mode,"nes"))) {
        FILE *f=fopen(CONFIG_PATH,"r");
        if(f) {
            char line[128], kind[8];
            int p,d,v;
            unsigned platform_combo[2]={0,0}, platform_seen=0;
            while(fgets(line,sizeof(line),f)) {
                char action[8], system[8], extra;
                unsigned mask;
                /* Platform-specific assignments override the legacy common
                   assignments regardless of file order. Zero is an explicit
                   disabled shortcut, not a missing assignment. */
                if(sscanf(line,"shortcut %7s %7s %u %c",system,action,&mask,&extra)==3 &&
                   !strcmp(system,mode) && qs_valid_combo(mask)){
                    int i=!strcmp(action,"load")?0:!strcmp(action,"save")?1:-1;
                    if(i>=0){
                        platform_combo[i]=mask;
                        platform_seen|=1u<<i;
                    }
                }else if(sscanf(line,"shortcut %7s %u %c",action,&mask,&extra)==2 &&
                         qs_valid_combo(mask)){
                    if(!strcmp(action,"load"))load_combo=mask;
                    else if(!strcmp(action,"save"))save_combo=mask;
                }
                if(sscanf(line,"%7s %d %d %d",kind,&p,&d,&v)==4 &&
                    !strcmp(kind,mode) && p>=1 && p<=2 && pad_assignable(d) && (v == -1 || pad_assignable(v)))
                    mapping[p-1][d]=v;
            }
            fclose(f);
            if(platform_seen&1u)load_combo=platform_combo[0];
            if(platform_seen&2u)save_combo=platform_combo[1];
        }
    }
    for (int p=0;p<2;p++) {
        unsigned seen=0;
        int valid=1;
        for(int i=0;i<COUNT;i++) {
            if(mapping[p][i]==-1)continue; /* unassigned targets do not conflict */
            unsigned bit=1u<<mapping[p][i];
            if(seen&bit)valid=0;
            seen|=bit;
        }
        if(!valid)for(int i=0;i<COUNT;i++)mapping[p][i]=i;
    }
    if(qs_conflict(load_combo,save_combo))load_combo=save_combo=0;
    *load=load_combo;
    *save=save_combo;
}
