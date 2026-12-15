/* pollstat.c -- LD_PRELOAD poll() interposer. Records total poll() calls (tick
 * count) and the max nfds ever passed (the live concurrent descriptor count of
 * the aws-c-io poll event loop) during a real aws CLI transfer. #1203. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>

static int (*real_poll)(struct pollfd *, nfds_t, int) = 0;
static atomic_ulong g_calls = 0;
static atomic_uint  g_maxn  = 0;

__attribute__((constructor)) static void ps_init(void) {
    real_poll = (int (*)(struct pollfd *, nfds_t, int))dlsym(RTLD_NEXT, "poll");
}

int poll(struct pollfd *fds, nfds_t n, int timeout) {
    atomic_fetch_add(&g_calls, 1);
    unsigned cur = atomic_load(&g_maxn);
    while ((unsigned)n > cur && !atomic_compare_exchange_weak(&g_maxn, &cur, (unsigned)n)) {}
    if (!real_poll) real_poll = (int (*)(struct pollfd *, nfds_t, int))dlsym(RTLD_NEXT, "poll");
    return real_poll(fds, n, timeout);
}

__attribute__((destructor)) static void ps_fini(void) {
    const char *p = getenv("POLLSTAT_FILE");
    FILE *f = fopen(p ? p : "/boot/home/exp/pollstat.txt", "a");
    if (f) {
        fprintf(f, "%s poll_calls=%lu max_nfds=%u\n",
                getenv("POLLSTAT_TAG") ? getenv("POLLSTAT_TAG") : "?",
                (unsigned long)atomic_load(&g_calls), atomic_load(&g_maxn));
        fclose(f);
    }
}
