/*
 * orphan1282 -- tests for the #1282 fix: a file truncated while some of its
 * file cache pages are wired. VMCache::_FreePageRange() removes such a page
 * from the cache as an "orphan" (still mapped, never written back) and the
 * last unwire frees it (VMCache::FreeOrphanedPage()).
 *
 * These are the follow-up tests from the #1282 design comment. They need a
 * fixed kernel: on trunk each of them panics in KDL on
 *   ASSERT(page->WiredCount() == 0)  (VMCache.cpp, _FreePageRange)
 * in its first round. The plain reproducer is wiredtrunc1282.c.
 *
 * Every wiring here is a process-shared sem_t inside a MAP_SHARED mapping of
 * the file: sem_timedwait() blocks in _user_mutex_sem_acquire() with the
 * sem's page wired by vm_wire_page() (user_mutex.cpp) until it times out.
 * Nothing needs privileges.
 *
 * Usage: orphan1282 <test> <dir> [rounds]
 *   leak  <dir> [rounds=100]  16 sem waiters, each on its own page, and
 *         ftruncate() to 0 once all 16 are blocked in the kernel (so their
 *         pages are wired). Each page must then still read its old fill byte
 *         through the mapping -- proof it was orphaned, not freed -- before
 *         the sems are posted. An orphan that is not freed at its last unwire
 *         leaks a page, so a leaking kernel ends 16 pages up per round. The
 *         used page count is noisy (on c9g.metal-48xl the thread churn alone
 *         adds about 5 pages a round), so the growth over the rounds is
 *         compared with two control phases of as many rounds that truncate
 *         only after the unwire (no orphans), one before and one after. FAIL
 *         if the excess is above a quarter of 16 per round, or if any round
 *         made no orphan.
 *   wao   <dir> [rounds=50]    wire-after-orphan: one waiter wires the page,
 *         the file is truncated, then a second waiter in the same process and
 *         a third one in a child process (which touched the page before the
 *         truncate, so it still maps it) wire the orphan again. All three
 *         time out; the last one to unwire frees it.
 *   dirty <dir> [rounds=5]     modified orphan + re-extend: the sem's page is
 *         dirtied through the mapping, truncated away while wired, and the
 *         file is grown back while the page is still wired. Then 3 s for the
 *         page writer and a sync(), before anything reads the range again:
 *         an orphan left on the modified queue would be written to the
 *         file's new blocks there. read() must return zeros, never the
 *         orphan's bytes, and after the last unwire the mapping reads zeros.
 *   iobusy <dir> [rounds=300]  a page wired and busy with I/O at once: one
 *         thread pwrite()s into the sem's page and fsync()s it in a loop (the
 *         page writer marks it busy_io while it writes), one mlock()s it in a
 *         loop (wire, unwire, wire again through the mapping), and the file is
 *         truncated while a sem waiter holds it wired. Exercises the orphan
 *         freed by its I/O owner, by its last unwirer, and wired again from 0
 *         while its I/O is still in flight. FAIL if no round had the waiter
 *         wired when the truncate came (nothing was orphaned). The used page
 *         growth is printed for information only: on c9g.metal-48xl it moves
 *         by thousands of pages between runs of a correct kernel, far more
 *         than the at most one page per round an orphan could leak. The real
 *         check for an orphan that is never freed is structural: it stays on
 *         its cache's fOrphanedWiredPages list, and every round unmaps,
 *         closes and unlinks its file, so VMCache::Delete() panics ("still
 *         has orphaned wired pages") when the cache goes. A run that
 *         finishes without a panic has freed every orphan it made.
 *
 * Exit status 0 = PASS, 1 = FAIL, 2 = setup error.
 * Builds on Haiku: gcc -O2 -Wall -o orphan1282 orphan1282.c
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <OS.h>

#define PAGE		4096
#define WAITERS		16

static volatile int sStop;

static const char* sDir;
static char sPath[1024];


static void
die(const char* what)
{
	fprintf(stderr, "%s: %s\n", what, strerror(errno));
	exit(2);
}


static void
msleep(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
}


/* Waits until the thread is blocked in the kernel (in the sem wait, with its
 * page wired). Returns 0 on success. */
static int
wait_blocked(pthread_t thread, int timeoutMs)
{
	thread_id id = get_pthread_thread_id(thread);
	for (int i = 0; i < timeoutMs * 10; i++) {
		thread_info info;
		if (get_thread_info(id, &info) != B_OK)
			return -1;
		if (info.state == B_THREAD_WAITING)
			return 0;
		usleep(100);
	}
	return -1;
}


static uint64_t
used_pages(void)
{
	system_info info;
	if (get_system_info(&info) != B_OK)
		die("get_system_info");
	return info.used_pages;
}


/* Creates the file with `pages` pages of 'A'.. and maps it MAP_SHARED. */
static int
make_mapped_file(int round, size_t pages, char** _map)
{
	snprintf(sPath, sizeof(sPath), "%s/orphan1282.%d.%d", sDir,
		(int)getpid(), round);
	int fd = open(sPath, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		die("open");

	char buffer[PAGE];
	for (size_t i = 0; i < pages; i++) {
		memset(buffer, 'A' + (int)(i % 26), PAGE);
		if (pwrite(fd, buffer, PAGE, (off_t)i * PAGE) != PAGE)
			die("pwrite (fill)");
	}

	char* map = mmap(NULL, pages * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED,
		fd, 0);
	if (map == MAP_FAILED)
		die("mmap");
	*_map = map;
	return fd;
}


static void
finish_round(int fd, char* map, size_t pages)
{
	munmap(map, pages * PAGE);
	close(fd);
	unlink(sPath);
}


struct waiter {
	sem_t*		sem;
	int			timeoutMs;
	int			result;
};


static void*
sem_waiter(void* _waiter)
{
	struct waiter* waiter = _waiter;
	struct timespec deadline;
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_sec += waiter->timeoutMs / 1000;
	deadline.tv_nsec += (waiter->timeoutMs % 1000) * 1000000L;
	if (deadline.tv_nsec >= 1000000000L) {
		deadline.tv_sec++;
		deadline.tv_nsec -= 1000000000L;
	}
	/* Nobody posts: the waiter times out, with the page wired until then. */
	waiter->result = sem_timedwait(waiter->sem, &deadline) == 0 ? 0 : errno;
	return NULL;
}


/* #pragma mark - leak */


/* One phase of rounds; stores the used page growth over it (which can be
 * negative) in *_growth. Returns 0, or -1 if the phase failed. */
static int
leak_phase(int rounds, int control, long* _orphans, long* _posted,
	long long* _growth)
{
	const size_t pages = WAITERS + 1;
	sync();
	msleep(500);
	uint64_t before = used_pages();

	for (int round = 1; round <= rounds; round++) {
		char* map;
		int fd = make_mapped_file(round, pages, &map);

		pthread_t threads[WAITERS];
		struct waiter waiters[WAITERS];
		for (int i = 0; i < WAITERS; i++) {
			waiters[i].sem = (sem_t*)(map + (size_t)(i + 1) * PAGE);
			waiters[i].timeoutMs = 5000;
			if (sem_init(waiters[i].sem, 1, 0) != 0)
				die("sem_init");
			pthread_create(&threads[i], NULL, sem_waiter, &waiters[i]);
		}
		for (int i = 0; i < WAITERS; i++) {
			if (wait_blocked(threads[i], 1000) != 0) {
				fprintf(stderr, "round %d: waiter %d did not block\n", round, i);
				return -1;
			}
		}
			/* all 16 pages are wired now */

		if (!control && ftruncate(fd, 0) != 0)
			die("ftruncate");

		/* Still mapped: an orphan, not a freed page. (A freed, unmapped page
		 * would fault past EOF here.) A control phase truncates only after
		 * the unwire below, so these are still the file's pages. */
		int roundOrphans = 0;
		for (int i = 0; i < WAITERS; i++) {
			char expected = 'A' + (char)((i + 1) % 26);
			if (map[(size_t)(i + 2) * PAGE - 1] == expected)
				roundOrphans++;
		}
		if (!control)
			*_orphans += roundOrphans;

		/* wake them: the post wires the orphan once more, through the
		 * mapping, and wakes its waiter */
		for (int i = 0; i < WAITERS; i++)
			sem_post(waiters[i].sem);
		for (int i = 0; i < WAITERS; i++) {
			pthread_join(threads[i], NULL);
			if (waiters[i].result == 0 && !control)
				(*_posted)++;
		}
		/* the control's truncate: the same pages freed, none wired */
		if (control && ftruncate(fd, 0) != 0)
			die("ftruncate");
		finish_round(fd, map, pages);

		if (roundOrphans != WAITERS) {
			printf("round %d: FAIL, %d of %d pages %s\n", round,
				roundOrphans, WAITERS,
				control ? "kept their data" : "orphaned");
			return -1;
		}
		if (round % 100 == 0 && !control)
			debug_printf("orphan1282 leak round %d\n", round);
	}

	sync();
	msleep(500);
	*_growth = (long long)used_pages() - (long long)before;
	return 0;
}


/* The used page count is noisy: on c9g.metal-48xl it grows by about 5 pages
 * a round with this thread churn alone, no truncate (seen on hardware). So
 * the orphan phase is compared with control phases of the same rounds that
 * truncate only after the unwire, one before and one after it. */
static long long
nonneg(long long value)
{
	return value > 0 ? value : 0;
}


static int
run_leak(int rounds)
{
	long orphans = 0, posted = 0, unused = 0;
	long long warmup, control1, growth, control2;
	if (leak_phase(10, 1, &unused, &unused, &warmup) != 0
		|| leak_phase(rounds, 1, &unused, &unused, &control1) != 0
		|| leak_phase(rounds, 0, &orphans, &posted, &growth) != 0
		|| leak_phase(rounds, 1, &unused, &unused, &control2) != 0) {
		printf("leak: FAIL\n");
		return 1;
	}
	/* A control phase whose used pages went down (other activity freed
	 * pages meanwhile) counts as 0: it must not raise the test's margin. */
	long long excess = growth - (nonneg(control1) + nonneg(control2)) / 2;
	long long leakIfBroken = (long long)rounds * WAITERS;
	printf("leak: %ld orphans made, %ld waiters woken by sem_post\n",
		orphans, posted);
	printf("leak: used page growth over %d rounds: control %lld, orphans "
		"%lld, control %lld; excess %lld (a kernel that never frees "
		"orphans: +%lld)\n", rounds, control1, growth, control2, excess,
		leakIfBroken);
	if (excess > leakIfBroken / 4) {
		printf("leak: FAIL\n");
		return 1;
	}
	printf("leak: PASS\n");
	return 0;
}


/* #pragma mark - wire after orphan */


static int
run_wao_round(int round)
{
	char* map;
	int fd = make_mapped_file(round, 4, &map);
	sem_t* sem = (sem_t*)(map + 2 * PAGE);
	if (sem_init(sem, 1, 0) != 0)
		die("sem_init");

	int toChild[2], toParent[2];
	if (pipe(toChild) != 0 || pipe(toParent) != 0)
		die("pipe");

	pid_t child = fork();
	if (child < 0)
		die("fork");
	if (child == 0) {
		/* Touch the page, so the child maps it before the truncate. */
		volatile char c = map[2 * PAGE + PAGE - 1];
		(void)c;
		char go = 1;
		write(toParent[1], &go, 1);
		if (read(toChild[0], &go, 1) != 1)
			_exit(2);
		/* The page is an orphan now; wire it again from here. */
		struct waiter waiter = { sem, 200, 0 };
		sem_waiter(&waiter);
		/* Do not exit before the parent's waiters are done: the kernel
		 * interrupts them for the SIGCHLD even when it is blocked
		 * (signal.cpp, send_signal_to_team_locked()), and a retry would
		 * touch the mapping after the orphan may be gone. */
		go = waiter.result == ETIMEDOUT ? 0 : 3;
		write(toParent[1], &go, 1);
		read(toChild[0], &go, 1);
		_exit(0);
	}

	char go;
	if (read(toParent[0], &go, 1) != 1)
		die("read (child ready)");

	struct waiter first = { sem, 300, 0 };
	pthread_t firstThread;
	pthread_create(&firstThread, NULL, sem_waiter, &first);
	if (wait_blocked(firstThread, 200) != 0) {
		fprintf(stderr, "round %d: waiter did not block\n", round);
		return 2;
	}

	debug_printf("orphan1282 wao round %d: truncating\n", round);
	if (ftruncate(fd, 0) != 0)
		die("ftruncate");

	/* wire the orphan again: a second thread here, and the child */
	struct waiter second = { sem, 100, 0 };
	pthread_t secondThread;
	pthread_create(&secondThread, NULL, sem_waiter, &second);
	write(toChild[1], &go, 1);

	pthread_join(secondThread, NULL);
	pthread_join(firstThread, NULL);
	char childResult = 4;
	if (read(toParent[0], &childResult, 1) != 1)
		childResult = 4;
	write(toChild[1], &go, 1);
	int status;
	if (waitpid(child, &status, 0) != child)
		die("waitpid");

	close(toChild[0]); close(toChild[1]);
	close(toParent[0]); close(toParent[1]);
	finish_round(fd, map, 4);

	if (first.result != ETIMEDOUT || second.result != ETIMEDOUT
		|| childResult != 0 || !WIFEXITED(status)
		|| WEXITSTATUS(status) != 0) {
		printf("round %d: FAIL (first %s, second %s, child result %d, "
			"child status %#x)\n", round, strerror(first.result),
			strerror(second.result), childResult, status);
		return 1;
	}
	printf("round %d ok\n", round);
	return 0;
}


/* #pragma mark - modified orphan, re-extend */


static int
all_zero(const char* data, size_t size)
{
	for (size_t i = 0; i < size; i++) {
		if (data[i] != 0)
			return 0;
	}
	return 1;
}


static int
run_dirty_round(int round)
{
	char* map;
	int fd = make_mapped_file(round, 4, &map);

	/* dirty page 2 through the mapping, the sem at its start */
	memset(map + 2 * PAGE, 'Z', PAGE);
	sem_t* sem = (sem_t*)(map + 2 * PAGE);
	if (sem_init(sem, 1, 0) != 0)
		die("sem_init");

	struct waiter waiter = { sem, 20000, 0 };
	pthread_t thread;
	pthread_create(&thread, NULL, sem_waiter, &waiter);
	if (wait_blocked(thread, 1000) != 0) {
		fprintf(stderr, "round %d: waiter did not block\n", round);
		return 2;
	}

	debug_printf("orphan1282 dirty round %d: truncating\n", round);
	if (ftruncate(fd, 0) != 0)
		die("ftruncate");

	/* grow the file back while the orphan is still wired */
	if (ftruncate(fd, 4 * PAGE) != 0)
		die("ftruncate (grow)");

	/* Give the page writer time, then sync(), before anything reads the
	 * range: an orphan written back would land in the new blocks, and the
	 * first read below would then fetch it from disk. */
	sleep(3);
	sync();

	int failed = 0;
	char buffer[PAGE];
	if (pread(fd, buffer, PAGE, 2 * PAGE) != PAGE)
		die("pread");
	if (!all_zero(buffer, PAGE)) {
		printf("round %d: FAIL, read() while wired sees the orphan's "
			"bytes (%#x)\n", round, (unsigned char)buffer[PAGE - 1]);
		failed = 1;
	}
	/* Informational: until its last unwire, this process still maps the
	 * orphan, not the file's new page. */
	char mappedWhileWired = map[2 * PAGE + PAGE - 1];

	sem_post(sem);
	pthread_join(thread, NULL);
	if (waiter.result != 0) {
		printf("round %d: FAIL, sem_timedwait: %s\n", round,
			strerror(waiter.result));
		failed = 1;
	}

	sync();
	if (pread(fd, buffer, PAGE, 2 * PAGE) != PAGE)
		die("pread");
	if (!all_zero(buffer, PAGE)) {
		printf("round %d: FAIL, read() after unwire sees %#x\n", round,
			(unsigned char)buffer[PAGE - 1]);
		failed = 1;
	}
	/* The orphan was unmapped when it was freed: this faults in the file's
	 * own (zero) page now. */
	if (!all_zero(map + 2 * PAGE, PAGE)) {
		printf("round %d: FAIL, the mapping after unwire sees %#x\n", round,
			(unsigned char)map[2 * PAGE + PAGE - 1]);
		failed = 1;
	}

	finish_round(fd, map, 4);
	if (failed)
		return 1;
	printf("round %d ok (mapping while wired: %#x)\n", round,
		(unsigned char)mappedWhileWired);
	return 0;
}


/* #pragma mark - wired and busy with I/O */


struct iobusy_args {
	int			fd;
	char*		map;
	long		count;
};


static void*
io_loop(void* _args)
{
	struct iobusy_args* args = _args;
	char data[64];
	memset(data, 'D', sizeof(data));
	while (!sStop) {
		/* dirties the sem's page from the kernel side (no user access to
		 * the mapping, which may be past EOF), then has the page writer
		 * write it: busy_io for the duration */
		pwrite(args->fd, data, sizeof(data), 2 * PAGE + 1024);
		fsync(args->fd);
		args->count++;
	}
	return NULL;
}


static void*
wire_loop(void* _args)
{
	struct iobusy_args* args = _args;
	while (!sStop) {
		/* wires the page through the mapping and unwires it; fails
		 * harmlessly once the page is gone and past EOF */
		mlock(args->map + 2 * PAGE, PAGE);
		args->count++;
	}
	return NULL;
}


static volatile int sTruncating;


static void*
short_waiter(void* _sem)
{
	/* Short waits, until the truncate is coming: the user-space part of
	 * sem_timedwait() touches the mapping, so do not start another one
	 * after it. */
	long waits = 0;
	while (!sTruncating) {
		struct waiter waiter = { _sem, 3, 0 };
		sem_waiter(&waiter);
		waits++;
	}
	return (void*)(intptr_t)waits;
}


struct iobusy_counts {
	long ios, wires, waits, wiredAtTruncate;
};


/* One phase of rounds; returns the used page growth over it. */
static long long
iobusy_phase(int rounds, int control, struct iobusy_counts* counts)
{
	sync();
	msleep(500);
	uint64_t before = used_pages();

	for (int round = 1; round <= rounds; round++) {
		char* map;
		int fd = make_mapped_file(round, 4, &map);
		sem_t* sem = (sem_t*)(map + 2 * PAGE);
		if (sem_init(sem, 1, 0) != 0)
			die("sem_init");

		sStop = 0;
		sTruncating = 0;
		struct iobusy_args io = { fd, map, 0 }, wire = { fd, map, 0 };
		/* A control phase has the I/O and the truncate, but nothing wires
		 * the page, so nothing is orphaned. */
		pthread_t ioThread, wireThread, waitThread;
		pthread_create(&ioThread, NULL, io_loop, &io);
		if (!control) {
			pthread_create(&wireThread, NULL, wire_loop, &wire);
			pthread_create(&waitThread, NULL, short_waiter, sem);
		}

		msleep(2 + rand() % 8);
		sTruncating = 1;
		if (!control && wait_blocked(waitThread, 20) == 0)
			counts->wiredAtTruncate++;
		if (!control && round % 50 == 1)
			debug_printf("orphan1282 iobusy round %d: truncating\n", round);
		if (ftruncate(fd, 0) != 0)
			die("ftruncate");

		msleep(5);
		sStop = 1;
		void* result = NULL;
		if (!control) {
			pthread_join(waitThread, &result);
			pthread_join(wireThread, NULL);
		}
		pthread_join(ioThread, NULL);
		if (!control) {
			counts->waits += (long)(intptr_t)result;
			counts->ios += io.count;
			counts->wires += wire.count;
		}
		finish_round(fd, map, 4);

		if (round % 50 == 0 && !control) {
			printf("round %d ok (write+fsync %ld, mlock %ld, sem waits %ld, "
				"waiter wired at truncate %ld)\n", round, counts->ios,
				counts->wires, counts->waits, counts->wiredAtTruncate);
		}
	}

	sync();
	msleep(500);
	return (long long)used_pages() - (long long)before;
}


/* The page count is information only (see the header); the gate is that
 * orphans were made and that the kernel did not panic in VMCache::Delete(). */
static int
run_iobusy(int rounds)
{
	struct iobusy_counts counts = { 0, 0, 0, 0 };
	long long growth = iobusy_phase(rounds, 0, &counts);
	printf("iobusy: used page growth over %d rounds: %lld (information "
		"only); waiter wired at truncate %ld of %d rounds\n", rounds, growth,
		counts.wiredAtTruncate, rounds);
	if (counts.wiredAtTruncate == 0) {
		printf("iobusy: FAIL (no round truncated a wired page)\n");
		return 1;
	}
	printf("iobusy: PASS\n");
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s leak|wao|dirty|iobusy <dir> [rounds]\n",
			argv[0]);
		return 2;
	}
	const char* test = argv[1];
	sDir = argv[2];
	int rounds = argc > 3 ? atoi(argv[3]) : 0;
	setvbuf(stdout, NULL, _IOLBF, 0);
	srand((unsigned)time(NULL) ^ (unsigned)getpid());

	if (strcmp(test, "leak") == 0)
		return run_leak(rounds > 0 ? rounds : 100);
	if (strcmp(test, "iobusy") == 0)
		return run_iobusy(rounds > 0 ? rounds : 300);

	int (*run)(int);
	if (strcmp(test, "wao") == 0)
		run = run_wao_round;
	else if (strcmp(test, "dirty") == 0)
		run = run_dirty_round;
	else {
		fprintf(stderr, "unknown test %s\n", test);
		return 2;
	}
	if (rounds <= 0)
		rounds = strcmp(test, "dirty") == 0 ? 5 : 50;
	printf("orphan1282 %s, %d rounds\n", test, rounds);
	for (int round = 1; round <= rounds; round++) {
		if (run(round) != 0) {
			printf("%s: FAIL\n", test);
			return 1;
		}
	}
	printf("%s: PASS, %d rounds\n", test, rounds);
	return 0;
}
