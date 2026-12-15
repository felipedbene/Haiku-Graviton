/* pollprobe.c -- quantify the per-tick O(N) cost of the aws-c-io Haiku poll()
 * event-loop backend (felipedbene/Haiku-Graviton#1203).
 *
 * Replicates the hot path of source/haiku/poll_event_loop.c's main loop:
 *   each tick s_build_poll_set() rebuilds a contiguous struct pollfd[N] from the
 *   canonical subscription set, then poll(pollfds, N, timeout).
 * N idle descriptors (dup()s of one never-written pipe read end) so poll()
 * returns 0 ready and we measure the fixed per-tick scan+rebuild cost as N grows.
 * O(n) => cost rises linearly with N; O(1) => flat.
 *
 * Controls: poll(NULL,0,0) = fixed poll syscall cost (no scan); a getpid() loop
 * = raw Haiku syscall-trap cost, to say how much of the fixed cost is "any
 * syscall" vs "poll itself".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <time.h>
#include <errno.h>

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int main(int argc, char **argv) {
    int Ns[] = {1, 2, 4, 8, 10, 20, 40, 100, 200, 500};
    int nN = sizeof(Ns)/sizeof(Ns[0]);
    long iters = (argc > 1) ? atol(argv[1]) : 200000;
    int maxN = 500;

    /* one idle pipe; its read end is never written, so POLLIN never fires. */
    int p[2];
    if (pipe(p) != 0) { fprintf(stderr, "pipe failed: %s\n", strerror(errno)); return 1; }

    int *fds = malloc(sizeof(int) * maxN);
    int made = 0;
    fds[made++] = p[0];
    for (int i = 1; i < maxN; ++i) {
        int d = dup(p[0]);               /* 1 fd each, all refer to the idle pipe */
        if (d < 0) { fprintf(stderr, "dup %d failed: %s\n", i, strerror(errno)); break; }
        fds[made++] = d;
    }
    fprintf(stderr, "allocated %d idle fds, iters=%ld\n", made, iters);

    struct pollfd *pollfds = malloc(sizeof(struct pollfd) * maxN);

    /* control 1: fixed poll() syscall cost, zero fds scanned */
    {
        long long t0 = now_ns();
        for (long it = 0; it < iters; ++it) { poll(NULL, 0, 0); }
        long long t1 = now_ns();
        printf("# poll(NULL,0,0) fixed syscall cost: %.1f ns\n", (double)(t1 - t0)/(double)iters);
    }
    /* control 2: raw syscall trap cost (getpid is uncached on most libcs) */
    {
        long long t0 = now_ns();
        volatile long acc = 0;
        for (long it = 0; it < iters; ++it) { acc += getpid(); }
        long long t1 = now_ns();
        printf("# getpid() loop cost: %.1f ns (acc=%ld)\n", (double)(t1 - t0)/(double)iters, acc);
    }

    printf("N\tpoll_ns\trebuild_poll_ns\n");
    for (int k = 0; k < nN; ++k) {
        int N = Ns[k];
        if (N > made) { fprintf(stderr, "skip N=%d (only %d fds)\n", N, made); break; }

        for (int i = 0; i < N; ++i) { pollfds[i].fd = fds[i]; pollfds[i].events = POLLIN; pollfds[i].revents = 0; }
        long long t0 = now_ns();
        for (long it = 0; it < iters; ++it) { poll(pollfds, (nfds_t)N, 0); }
        long long t1 = now_ns();
        double poll_ns = (double)(t1 - t0) / (double)iters;

        long long t2 = now_ns();
        for (long it = 0; it < iters; ++it) {
            for (int i = 0; i < N; ++i) {      /* mimic s_build_poll_set rebuild each tick */
                short req = 0; req |= POLLIN;
                pollfds[i].fd = fds[i]; pollfds[i].events = req; pollfds[i].revents = 0;
            }
            poll(pollfds, (nfds_t)N, 0);
        }
        long long t3 = now_ns();
        double rp_ns = (double)(t3 - t2) / (double)iters;

        printf("%d\t%.1f\t%.1f\n", N, poll_ns, rp_ns);
        fflush(stdout);
    }
    return 0;
}
