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
 *   leak  <dir> [rounds=1000]  16 sem waiters, each on its own page, and
 *         ftruncate() to 0 while they wait, every round. Compares the
 *         system's used pages before and after: an orphan that is not freed
 *         at its last unwire leaks a page, so a leaking kernel ends
 *         16 * rounds pages up. FAIL if the growth is above a quarter of that.
 *   wao   <dir> [rounds=50]    wire-after-orphan: one waiter wires the page,
 *         the file is truncated, then a second waiter in the same process and
 *         a third one in a child process (which touched the page before the
 *         truncate, so it still maps it) wire the orphan again. All three
 *         time out; the last one to unwire frees it.
 *   dirty <dir> [rounds=50]    modified orphan + re-extend: the sem's page is
 *         dirtied through the mapping, truncated away while wired, sync()ed
 *         (the page writer must not write an orphan back), and the file is
 *         grown back while the page is still wired. read() of the range must
 *         be zeros, never the orphan's bytes, and after the last unwire the
 *         mapping reads zeros as well.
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


static int
run_leak(int rounds)
{
	const size_t pages = WAITERS + 1;

	/* warm up, so that allocations made once are not counted */
	for (int round = 0; round < 20; round++) {
		char* map;
		int fd = make_mapped_file(round, pages, &map);
		finish_round(fd, map, pages);
	}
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
			waiters[i].timeoutMs = 30;
			if (sem_init(waiters[i].sem, 1, 0) != 0)
				die("sem_init");
			pthread_create(&threads[i], NULL, sem_waiter, &waiters[i]);
		}
		msleep(10);
			/* the waiters are in the kernel now, their pages wired */

		if (ftruncate(fd, 0) != 0)
			die("ftruncate");

		for (int i = 0; i < WAITERS; i++)
			pthread_join(threads[i], NULL);
		finish_round(fd, map, pages);

		if (round % 100 == 0) {
			debug_printf("orphan1282 leak round %d\n", round);
			printf("round %d: used pages %+lld\n", round,
				(long long)(used_pages() - before));
		}
	}

	sync();
	msleep(500);
	uint64_t after = used_pages();
	long long growth = (long long)(after - before);
	long long leakIfBroken = (long long)rounds * WAITERS;
	printf("leak: used pages before %llu after %llu growth %lld "
		"(a kernel that never frees orphans: +%lld)\n",
		(unsigned long long)before, (unsigned long long)after, growth,
		leakIfBroken);
	if (growth > leakIfBroken / 4) {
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
		_exit(waiter.result == ETIMEDOUT ? 0 : 3);
	}

	char go;
	if (read(toParent[0], &go, 1) != 1)
		die("read (child ready)");

	struct waiter first = { sem, 300, 0 };
	pthread_t firstThread;
	pthread_create(&firstThread, NULL, sem_waiter, &first);
	msleep(50);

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
	int status;
	if (waitpid(child, &status, 0) != child)
		die("waitpid");

	close(toChild[0]); close(toChild[1]);
	close(toParent[0]); close(toParent[1]);
	finish_round(fd, map, 4);

	if (first.result != ETIMEDOUT || second.result != ETIMEDOUT
		|| !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("round %d: FAIL (first %s, second %s, child status %#x)\n",
			round, strerror(first.result), strerror(second.result), status);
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

	struct waiter waiter = { sem, 400, 0 };
	pthread_t thread;
	pthread_create(&thread, NULL, sem_waiter, &waiter);
	msleep(50);

	debug_printf("orphan1282 dirty round %d: truncating\n", round);
	if (ftruncate(fd, 0) != 0)
		die("ftruncate");
	sync();
		/* the page writer must not write the orphan back */

	/* grow the file back while the orphan is still wired */
	if (ftruncate(fd, 4 * PAGE) != 0)
		die("ftruncate (grow)");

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

	pthread_join(thread, NULL);
	if (waiter.result != ETIMEDOUT) {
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


int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s leak|wao|dirty <dir> [rounds]\n", argv[0]);
		return 2;
	}
	const char* test = argv[1];
	sDir = argv[2];
	int rounds = argc > 3 ? atoi(argv[3]) : 0;
	setvbuf(stdout, NULL, _IOLBF, 0);

	if (strcmp(test, "leak") == 0)
		return run_leak(rounds > 0 ? rounds : 1000);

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
		rounds = 50;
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
