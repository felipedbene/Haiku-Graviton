/*
 * wiredtrunc1282 -- reproducer for #1282: truncating a file while one of its
 * file cache pages is wired reaches
 *   ASSERT(page->WiredCount() == 0)
 * in VMCache::_FreePageRange() (src/system/kernel/vm/VMCache.cpp:1140).
 * With KDEBUG on (build/config_headers/kernel_debug_config.h:19) that is a
 * kernel panic. Without it, the page is freed while still wired.
 *
 * Every mode maps a file MAP_SHARED, so the mapping's pages are the file's
 * own vnode cache pages, gets the kernel to wire one or more of them, and
 * truncates the file from another thread while they are wired.
 *
 * Usage: wiredtrunc1282 <mode> <dir> <rounds> [args]
 *   sem      <dir> <rounds>         (a) unprivileged. A process-shared
 *            unnamed sem_t lives in the mapping. A thread sem_timedwait()s
 *            on it, so _user_mutex_sem_acquire() holds the page wired with
 *            vm_wire_page() (user_mutex.cpp:486) for the whole wait. The
 *            main thread ftruncate()s the file to 0. Deterministic.
 *   mutex    <dir> <rounds>         (a) unprivileged, same with a
 *            PTHREAD_PROCESS_SHARED mutex: one thread holds it, a second one
 *            blocks in _kern_mutex_lock() with the page wired.
 *   pwrite   <dir> <rounds> [MiB]   (b) unprivileged, PR #1281 path. A
 *            thread pwrite()s each chunk of the file from a MAP_SHARED
 *            mapping of the same chunk (a "self" write). With PR #1281 the
 *            first copy faults on the busy page write_to_cache() just
 *            inserted, and cache_io() retries with lock_memory() over the rest
 *            of the buffer, wiring the file's own pages. Another thread
 *            ftruncate()s the file down and back up. Racy; one round is one
 *            truncate cycle.
 *   mlock    <dir> <rounds>         (c) unprivileged. mlock() of the mapping:
 *            user_set_memory_swappable() wires the range with
 *            lock_memory_etc() (vm.cpp:6464) and unwires it at the end.
 *            Racy, short window.
 *   profiler <dir> <rounds>         (c) root only (geteuid() == 0,
 *            system_profiler.cpp:1713). The mapping's area is passed as the
 *            system profiler buffer; SystemProfiler::Init() clones it and
 *            lock_memory()s it (system_profiler.cpp:402) until the profiler
 *            stops. Deterministic.
 *   rawread  <dir> <rounds> <dev>   (c) needs read access to a raw disk
 *            device (root by default). read() from the raw device into the
 *            mapping: the disk driver LockMemory()s the user buffer for the
 *            I/O (nvme_disk.cpp do_io -> IORequest.cpp:243). Racy, window is
 *            the device I/O.
 *
 * A round that survives prints "round N ok". The process exits 0 if every
 * round survived: on a fixed kernel the expected result. On an affected
 * kernel the box panics in KDL (serial console) before that.
 *
 * Builds on Haiku: gcc -O2 -Wall -o wiredtrunc1282 wiredtrunc1282.c
 * Builds on Linux as a reference (modes sem, mutex, pwrite, mlock):
 *   gcc -O2 -Wall -pthread -o wiredtrunc1282 wiredtrunc1282.c
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __HAIKU__
#include <OS.h>

/* headers/private/system/system_profiler_defs.h */
struct system_profiler_parameters {
	area_id		buffer_area;
	uint32		flags;
	size_t		locking_lookup_size;
	bigtime_t	interval;
	uint32		stack_depth;
	bool		profile_kernel;
};
#define B_SYSTEM_PROFILER_TEAM_EVENTS	0x01

extern status_t _kern_system_profiler_start(
	struct system_profiler_parameters* parameters);
extern status_t _kern_system_profiler_stop(void);
#endif

/* Progress also goes to the serial console (debug_printf() on Haiku), so
 * the round count before a panic is in the KDL capture. */
#ifdef __HAIKU__
#	define MARK(...)	debug_printf(__VA_ARGS__)
#else
#	define MARK(...)	do {} while (0)
#endif

#define PAGE		4096
#define FILE_PAGES	64

static const char* sDir;
static char sPath[1024];
static volatile int sStop;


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


/* Creates the file with `pages` pages of data, written through the file
 * cache, and maps it MAP_SHARED read/write. */
static int
make_mapped_file(int round, size_t pages, char** _map)
{
	snprintf(sPath, sizeof(sPath), "%s/wiredtrunc1282.%d.%d", sDir,
		(int)getpid(), round);
	int fd = open(sPath, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		die("open");

	char* buffer = malloc(PAGE);
	for (size_t i = 0; i < pages; i++) {
		memset(buffer, 'A' + (int)(i % 26), PAGE);
		if (pwrite(fd, buffer, PAGE, (off_t)i * PAGE) != PAGE)
			die("pwrite (fill)");
	}
	free(buffer);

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


/* #pragma mark - (a) sem */


static void*
sem_waiter(void* _sem)
{
	struct timespec deadline;
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_nsec += 300 * 1000000L;
	if (deadline.tv_nsec >= 1000000000L) {
		deadline.tv_sec++;
		deadline.tv_nsec -= 1000000000L;
	}
	/* Blocks in the kernel with the sem's page wired, until the timeout.
	 * Nobody posts: after the truncation the mapping is past EOF. */
	int result = sem_timedwait((sem_t*)_sem, &deadline);
	return (void*)(intptr_t)(result == 0 ? 0 : errno);
}


static int
run_sem(int round)
{
	char* map;
	int fd = make_mapped_file(round, 4, &map);
	sem_t* sem = (sem_t*)(map + 2 * PAGE);
	if (sem_init(sem, 1, 0) != 0)
		die("sem_init");

	pthread_t thread;
	pthread_create(&thread, NULL, sem_waiter, sem);
	msleep(50);
		/* the waiter is in the kernel now */

	MARK("wiredtrunc1282 sem round %d: truncating\n", round);
	if (ftruncate(fd, 0) != 0)
		die("ftruncate");

	void* result;
	pthread_join(thread, &result);
	printf("round %d ok (sem_timedwait: %s)\n", round,
		strerror((int)(intptr_t)result));
	finish_round(fd, map, 4);
	return 0;
}


/* #pragma mark - (a) mutex */


static void*
mutex_waiter(void* _mutex)
{
	struct timespec deadline;
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_nsec += 300 * 1000000L;
	if (deadline.tv_nsec >= 1000000000L) {
		deadline.tv_sec++;
		deadline.tv_nsec -= 1000000000L;
	}
	int result = pthread_mutex_timedlock((pthread_mutex_t*)_mutex, &deadline);
	return (void*)(intptr_t)result;
}


static int
run_mutex(int round)
{
	char* map;
	int fd = make_mapped_file(round, 4, &map);
	pthread_mutex_t* mutex = (pthread_mutex_t*)(map + 2 * PAGE);
	pthread_mutexattr_t attr;
	pthread_mutexattr_init(&attr);
	pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
	if (pthread_mutex_init(mutex, &attr) != 0)
		die("pthread_mutex_init");
	pthread_mutex_lock(mutex);
		/* uncontended: user space only */

	pthread_t thread;
	pthread_create(&thread, NULL, mutex_waiter, mutex);
	msleep(50);
		/* the waiter blocks in _kern_mutex_lock(), the page wired */

	MARK("wiredtrunc1282 mutex round %d: truncating\n", round);
	if (ftruncate(fd, 0) != 0)
		die("ftruncate");

	void* result;
	pthread_join(thread, &result);
	printf("round %d ok (pthread_mutex_timedlock: %s)\n", round,
		strerror((int)(intptr_t)result));
	/* The mutex is past EOF now; do not unlock it. */
	finish_round(fd, map, 4);
	return 0;
}


/* #pragma mark - (b) pwrite from a self-mapping */


struct pwrite_args {
	int		fd;
	char*	map;
	size_t	size;
	size_t	chunk;
	long	writes;
	long	shortWrites;
	long	errors;
};


static void*
self_writer(void* _args)
{
	struct pwrite_args* args = _args;
	while (!sStop) {
		for (size_t offset = 0; offset < args->size && !sStop;
				offset += args->chunk) {
			ssize_t written = pwrite(args->fd, args->map + offset, args->chunk,
				(off_t)offset);
			args->writes++;
			if (written < 0)
				args->errors++;
			else if ((size_t)written != args->chunk)
				args->shortWrites++;
		}
	}
	return NULL;
}


static int
run_pwrite(int rounds, size_t mib)
{
	size_t size = mib * 1024 * 1024;
	size_t chunk = 1024 * 1024;
	char* map;
	int fd = make_mapped_file(0, size / PAGE, &map);
	fsync(fd);

	struct pwrite_args args[2];
	pthread_t threads[2];
	for (int i = 0; i < 2; i++) {
		memset(&args[i], 0, sizeof(args[i]));
		args[i].fd = fd;
		args[i].map = map;
		args[i].size = size;
		args[i].chunk = chunk;
		pthread_create(&threads[i], NULL, self_writer, &args[i]);
	}

	for (int round = 1; round <= rounds; round++) {
		/* Drop the tail from the cache, so the writers' next pass over it
		 * inserts fresh busy pages and their copies fault on them. */
		if (round % 10 == 1)
			MARK("wiredtrunc1282 pwrite round %d\n", round);
		off_t cut = (off_t)PAGE * (1 + (rand() % (int)(size / PAGE / 2)));
		if (ftruncate(fd, cut) != 0)
			die("ftruncate down");
		msleep(1 + rand() % 3);
		if (ftruncate(fd, (off_t)size) != 0)
			die("ftruncate up");
		msleep(1 + rand() % 5);
		if (round % 100 == 0) {
			printf("round %d ok (writes %ld, short %ld, errors %ld)\n", round,
				args[0].writes + args[1].writes,
				args[0].shortWrites + args[1].shortWrites,
				args[0].errors + args[1].errors);
			fflush(stdout);
		}
	}

	sStop = 1;
	for (int i = 0; i < 2; i++)
		pthread_join(threads[i], NULL);
	printf("pwrite: %d rounds ok, writes %ld\n", rounds,
		args[0].writes + args[1].writes);
	finish_round(fd, map, size / PAGE);
	return 0;
}


/* #pragma mark - (c) mlock */


struct wire_args {
	char*	map;
	size_t	size;
	long	calls;
	long	failures;
};


static void*
mlock_loop(void* _args)
{
	struct wire_args* args = _args;
	while (!sStop) {
		if (mlock(args->map, args->size) != 0)
			args->failures++;
		args->calls++;
	}
	return NULL;
}


static int
run_mlock(int rounds)
{
	size_t pages = FILE_PAGES;
	struct wire_args args = { 0 };
	pthread_t thread;
	for (int round = 1; round <= rounds; round++) {
		char* map;
		int fd = make_mapped_file(round, pages, &map);
		args.map = map;
		args.size = pages * PAGE;
		sStop = 0;
		if (round % 10 == 1)
			MARK("wiredtrunc1282 mlock round %d\n", round);
		pthread_create(&thread, NULL, mlock_loop, &args);
		msleep(5);
		if (ftruncate(fd, 0) != 0)
			die("ftruncate");
		sStop = 1;
		pthread_join(thread, NULL);
		if (round % 50 == 0) {
			printf("round %d ok (mlock calls %ld, failures %ld)\n", round,
				args.calls, args.failures);
			fflush(stdout);
		}
		finish_round(fd, map, pages);
	}
	printf("mlock: %d rounds ok\n", rounds);
	return 0;
}


/* #pragma mark - (c) system profiler buffer */


static int
run_profiler(int round)
{
#ifdef __HAIKU__
	size_t pages = FILE_PAGES;
	char* map;
	int fd = make_mapped_file(round, pages, &map);
	for (size_t i = 0; i < pages; i++)
		map[i * PAGE] = 'P';
			/* fault every page in writable */

	struct system_profiler_parameters parameters;
	memset(&parameters, 0, sizeof(parameters));
	parameters.buffer_area = area_for(map);
	parameters.flags = B_SYSTEM_PROFILER_TEAM_EVENTS;
	parameters.locking_lookup_size = 4096;
	parameters.interval = 1000;
	parameters.stack_depth = 1;
	status_t status = _kern_system_profiler_start(&parameters);
	if (status != B_OK) {
		fprintf(stderr, "system_profiler_start: %s\n", strerror(status));
		finish_round(fd, map, pages);
		return 1;
	}

	/* The profiler holds the whole area wired (lock_memory()) now. */
	MARK("wiredtrunc1282 profiler round %d: truncating\n", round);
	if (ftruncate(fd, 0) != 0)
		die("ftruncate");

	_kern_system_profiler_stop();
	printf("round %d ok (profiler)\n", round);
	finish_round(fd, map, pages);
	return 0;
#else
	(void)round;
	fprintf(stderr, "profiler: Haiku only\n");
	return 1;
#endif
}


/* #pragma mark - (c) raw device read */


struct raw_args {
	int		devFD;
	char*	map;
	size_t	size;
	long	reads;
	long	failures;
};


static void*
raw_reader(void* _args)
{
	struct raw_args* args = _args;
	while (!sStop) {
		ssize_t bytes = pread(args->devFD, args->map, args->size, 0);
		if (bytes != (ssize_t)args->size)
			args->failures++;
		args->reads++;
	}
	return NULL;
}


static int
run_rawread(int rounds, const char* device)
{
	int devFD = open(device, O_RDONLY);
	if (devFD < 0)
		die(device);

	size_t pages = 256;
		/* 1 MiB per read */
	struct raw_args args = { 0 };
	args.devFD = devFD;
	pthread_t thread;
	for (int round = 1; round <= rounds; round++) {
		char* map;
		int fd = make_mapped_file(round, pages, &map);
		args.map = map;
		args.size = pages * PAGE;
		sStop = 0;
		if (round % 10 == 1)
			MARK("wiredtrunc1282 rawread round %d\n", round);
		pthread_create(&thread, NULL, raw_reader, &args);
		msleep(2 + rand() % 5);
		if (ftruncate(fd, 0) != 0)
			die("ftruncate");
		sStop = 1;
		pthread_join(thread, NULL);
		if (round % 50 == 0) {
			printf("round %d ok (reads %ld, failures %ld)\n", round,
				args.reads, args.failures);
			fflush(stdout);
		}
		finish_round(fd, map, pages);
	}
	close(devFD);
	printf("rawread: %d rounds ok\n", rounds);
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: %s sem|mutex|pwrite|mlock|profiler|rawread "
			"<dir> <rounds> [MiB|device]\n", argv[0]);
		return 2;
	}
	const char* mode = argv[1];
	sDir = argv[2];
	int rounds = atoi(argv[3]);
	srand((unsigned)time(NULL) ^ (unsigned)getpid());
	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("wiredtrunc1282 %s, %d rounds\n", mode, rounds);

	if (strcmp(mode, "pwrite") == 0)
		return run_pwrite(rounds, argc > 4 ? (size_t)atoi(argv[4]) : 16);
	if (strcmp(mode, "mlock") == 0)
		return run_mlock(rounds);
	if (strcmp(mode, "rawread") == 0) {
		if (argc < 5) {
			fprintf(stderr, "rawread needs a device\n");
			return 2;
		}
		return run_rawread(rounds, argv[4]);
	}

	int (*run)(int);
	if (strcmp(mode, "sem") == 0)
		run = run_sem;
	else if (strcmp(mode, "mutex") == 0)
		run = run_mutex;
	else if (strcmp(mode, "profiler") == 0)
		run = run_profiler;
	else {
		fprintf(stderr, "unknown mode %s\n", mode);
		return 2;
	}
	for (int round = 1; round <= rounds; round++) {
		if (run(round) != 0)
			return 1;
	}
	printf("%s: %d rounds ok\n", mode, rounds);
	return 0;
}
