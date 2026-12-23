#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>

int main(int argc, char **argv)
{
    sigset_t sigs;
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <command> [args...]\n", argv[0]);
        return 2;
    }
    sigemptyset(&sigs);
    sigaddset(&sigs, SIGTERM);
    sigaddset(&sigs, SIGQUIT);
    sigaddset(&sigs, SIGINT);
    if (sigprocmask(SIG_UNBLOCK, &sigs, NULL) == -1) {
        perror("sigprocmask");
        return 1;
    }
    execvp(argv[1], argv + 1);
    int err = errno;
    perror(argv[1]);
    return err == ENOENT ? 127 : 126;
}
