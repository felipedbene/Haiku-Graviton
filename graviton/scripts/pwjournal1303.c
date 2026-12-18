/*
 * pwjournal1303 -- reproducer for #1303: a growing BFS write() stalls with
 * the disk idle because the writer holds the journal while it sleeps in the
 * file cache's modified-page quota wait, and the page writer -- the only
 * thread that ends that wait -- is blocked on the journal, dropping the last
 * reference to a file that was just unlinked (bfs_remove_vnode()).
 *
 * Each round mimics `rm -f app.dat; dd of=app.dat bs=8M` with no sync, with
 * the race window made as wide as possible:
 *   - the next append file is created (its own short transaction) BEFORE the
 *     previous one is unlinked, so the first growing write() starts within
 *     microseconds of the unlink;
 *   - optionally NSMALL small dirty files are unlinked at the same moment, so
 *     several page-writer runs may hold a last reference;
 *   - the previous round's append file is the victim, so it is still being
 *     written back when it is removed.
 * Every write() is timed. A write longer than STALL_S seconds is a stall.
 * With KDL_S > 0 a watchdog enters the kernel debugger once per run when the
 * current write() has been in progress for KDL_S seconds, and again at
 * 4 * KDL_S if it is still in progress (4 entries per run at most). The KDL message
 * names the "page writer"/"page daemon" kernel threads and the writing
 * thread. Someone must take the stacks and type "continue" on the serial
 * console: haiku-kdl-continue does both (its STACKS mode).
 *
 * Usage: pwjournal1303 DIR ROUNDS [APPEND_MIB=2048] [BS_MIB=8] [STALL_S=4]
 *                     [KDL_S=0] [NSMALL=0] [STOP_ON_STALL=1]
 * Output: one line per round, "STALL ..." lines, and a final
 * "RESULT stalls=<n> rounds=<r> first_stall_round=<k>" line.
 * Exit status: 0 no stall, 3 a stall was seen, 1 error.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __HAIKU__
#include <OS.h>
extern status_t _kern_kernel_debugger(const char* message);
#endif


static volatile int64_t sWriteStart = 0;	/* ns, 0 = not in a write */
static volatile int sKdlFired = 0;	/* KDL entries in the current write */
static int sKdlTotal = 0;			/* in the whole run, at most 4 */
static volatile int sDone = 0;
static int sKdlAfter = 0;
static int sWriterTid __attribute__((unused)) = 0;


static int64_t
now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}


static void
enter_kdl(double inWrite)
{
#ifdef __HAIKU__
	char msg[500];
	int len = snprintf(msg, sizeof(msg),
		"pwjournal1303: write() in progress %.1f s, threads:", inWrite);
	thread_info info;
	int32 cookie = 0;
	while (get_next_thread_info(B_SYSTEM_TEAM, &cookie, &info) == B_OK
		&& len < (int)sizeof(msg) - 40) {
		if (strncmp(info.name, "page writer", 11) == 0
			|| strncmp(info.name, "page daemon", 11) == 0)
			len += snprintf(msg + len, sizeof(msg) - len, " %d",
				(int)info.thread);
	}
	snprintf(msg + len, sizeof(msg) - len, " writer %d", sWriterTid);
	/* No stdio before entering KDL: stdout/stderr are usually files on the
	   same BFS volume, and a write() there blocks on the very journal the
	   stall is about -- the KDL entry would then land after the stall. */
	status_t err = _kern_kernel_debugger(msg);
	fprintf(stderr, "KDL %s (%s)\n", msg, strerror(err));
#else
	(void)inWrite;
#endif
}


static void*
watchdog(void* arg)
{
	(void)arg;
	while (!sDone) {
		usleep(200000);
		int64_t start = sWriteStart;
		if (start == 0 || sKdlAfter <= 0 || sKdlFired >= 2 || sKdlTotal >= 4)
			continue;
		/* in a stalled write: at KDL_S, and again 3 * KDL_S later */
		double inWrite = (now_ns() - start) / 1e9;
		if (inWrite >= sKdlAfter * (1 + 3 * sKdlFired)) {
			sKdlFired++;
			sKdlTotal++;
			enter_kdl(inWrite);
		}
	}
	return NULL;
}


int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s DIR ROUNDS [APPEND_MIB=2048] [BS_MIB=8]"
			" [STALL_S=4] [KDL_S=0] [NSMALL=0] [STOP_ON_STALL=1]\n", argv[0]);
		return 1;
	}
	const char* dir = argv[1];
	int rounds = atoi(argv[2]);
	long appendMiB = argc > 3 ? atol(argv[3]) : 2048;
	long bsMiB = argc > 4 ? atol(argv[4]) : 8;
	double stallS = argc > 5 ? atof(argv[5]) : 4;
	sKdlAfter = argc > 6 ? atoi(argv[6]) : 0;
	int nsmall = argc > 7 ? atoi(argv[7]) : 0;
	int stopOnStall = argc > 8 ? atoi(argv[8]) : 1;

	size_t bs = (size_t)bsMiB << 20;
	long writes = appendMiB / bsMiB;
	char* buf = malloc(bs);
	if (buf == NULL)
		return 1;
	memset(buf, 0x5a, bs);
	char small[65536];
	memset(small, 0xa5, sizeof(small));

#ifdef __HAIKU__
	sWriterTid = (int)find_thread(NULL);
#endif
	pthread_t wd;
	pthread_create(&wd, NULL, watchdog, NULL);

	char cur[1024], next[1024], sp[1024];
	int stalls = 0, firstStall = 0;
	int which = 0;
	snprintf(cur, sizeof(cur), "%s/pwj.%d", dir, which);
	/* round 0's victim: an append file from a plain first run */
	int r;
	for (r = 1; r <= rounds; r++) {
		int i;
		for (i = 0; i < nsmall; i++) {
			snprintf(sp, sizeof(sp), "%s/pwjs.%d", dir, i);
			int sf = open(sp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
			if (sf < 0 || write(sf, small, sizeof(small)) != sizeof(small)) {
				perror(sp);
				return 1;
			}
			close(sf);
		}
		which ^= 1;
		snprintf(next, sizeof(next), "%s/pwj.%d", dir, which);
		unlink(next);
		int fd = open(next, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd < 0) {
			perror(next);
			return 1;
		}
		/* the race: drop the victim(s) and start growing at once */
		unlink(cur);
		for (i = 0; i < nsmall; i++) {
			snprintf(sp, sizeof(sp), "%s/pwjs.%d", dir, i);
			unlink(sp);
		}
		int64_t t0 = now_ns();
		double maxW = 0;
		long maxAt = -1;
		int roundStall = 0;
		long w;
		for (w = 0; w < writes; w++) {
			sKdlFired = 0;
			int64_t a = now_ns();
			sWriteStart = a;
			ssize_t n = write(fd, buf, bs);
			int64_t b = now_ns();
			sWriteStart = 0;
			if (n != (ssize_t)bs) {
				fprintf(stderr, "write: %zd %s\n", n, strerror(errno));
				return 1;
			}
			double ws = (b - a) / 1e9;
			if (ws > maxW) {
				maxW = ws;
				maxAt = w;
			}
			if (ws > stallS) {
				roundStall = 1;
				printf("STALL round %d write %ld (offset %ld MiB): %.2f s\n",
					r, w, w * bsMiB, ws);
				fflush(stdout);
			}
		}
		close(fd);
		double total = (now_ns() - t0) / 1e9;
		printf("round %d: %ld MiB in %.1f s (%.1f MiB/s), max write %.2f s"
			" at #%ld%s\n", r, appendMiB, total, appendMiB / total, maxW,
			maxAt, roundStall ? " STALLED" : "");
		fflush(stdout);
		if (roundStall) {
			stalls++;
			if (firstStall == 0)
				firstStall = r;
			if (stopOnStall)
				break;
		}
		strcpy(cur, next);
	}
	sDone = 1;
	pthread_join(wd, NULL);
	unlink(cur);
	printf("RESULT stalls=%d rounds=%d first_stall_round=%d\n", stalls,
		r > rounds ? rounds : r, firstStall);
	return stalls ? 3 : 0;
}
