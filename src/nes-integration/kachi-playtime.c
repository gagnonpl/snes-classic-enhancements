#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct timespec started;
static unsigned initial;
static const char *output;

__attribute__((constructor))
static void begin_playtime(void)
{
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n < 0)
        return;
    exe[n] = '\0';

    /* LD_PRELOAD also affects the shell launcher; measure only Kachikachi. */
    const char *name = strrchr(exe, '/');
    if (!name || strcmp(name + 1, "kachikachi") != 0)
        return;

    const char *path = getenv("KACHI_SAVE_TIME");
    if (!path || !*path)
        return;

    const char *input = getenv("KACHI_LOAD_TIME");
    if (input && *input) {
        FILE *f = fopen(input, "r");
        if (f) {
            if (fscanf(f, "%u", &initial) != 1)
                initial = 0;
            fclose(f);
        }
    }

    if (clock_gettime(CLOCK_MONOTONIC, &started) == 0)
        output = path;
}

__attribute__((destructor))
static void save_playtime(void)
{
    if (!output)
        return;

    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return;
    long elapsed = now.tv_sec - started.tv_sec;
    if (now.tv_nsec < started.tv_nsec)
        --elapsed;
    if (elapsed < 0)
        elapsed = 0;
    unsigned total = initial + (unsigned)elapsed;

    FILE *f = fopen(output, "w");
    if (!f) {
        perror("save playtime");
        return;
    }
    fprintf(f, "%u", total);
    fclose(f);
    fprintf(stderr, "Playtime: %u + %ld = %u seconds\n",
            initial, elapsed, total);
}
