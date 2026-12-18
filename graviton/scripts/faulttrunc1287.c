/*
 * faulttrunc1287 -- reproducer for the page-in side of #1287: a user page
 * fault reading in a file page while the file is truncated.
 *
 * fault_get_page() inserts the page busy and then reads it in through the
 * file system (VMVnodeCache::Read() -> vfs_read_pages() -> bfs_io(), which
 * read-locks the inode's fLock). The truncater holds fLock for writing
 * (bfs_write_stat()) and, in VMCache::_FreePageRange(), waits for every busy
 * page that is not busy_io. Without PR #1290 the page-in page is such a page,
 * so the two wait for each other: the volume deadlocks. With PR #1290 the
 * page is busy_io, the truncate removes it, and the fault frees it into its
 * own page reservation and restarts.
 *
 * Usage: faulttrunc1287 <dir> <rounds> [MiB=16]      (the "warm" mode)
 *        faulttrunc1287 cold <dir> <passes> [MiB=256] [evictMiB=6144]
 *
 * warm: two threads read one byte of every page of a MAP_SHARED mapping of a
 *   file, over and over. The main thread truncates the file to a random
 *   page boundary in its first half and back to full size, every few ms, so
 *   the pages past the cut leave the cache and the readers' next touch has
 *   to read them in again. A touch past the current end of file faults
 *   (SIGSEGV/SIGBUS); the reader catches it and goes on. Prints a line every
 *   100 rounds. A round that never comes back is the deadlock.
 *   This mode does NOT reach the page-in race: BFS fills a grown range with
 *   zeros through the file cache (FillGapWithZeros()), so after every grow
 *   all pages past the cut are cached again, and a later shrink finds no
 *   page-in in flight. It is kept as a stress test.
 *
 * cold: the race the page-in busy_io mark is for. bfs_write_stat() holds
 *   fLock for writing across Inode::SetFileSize(), which runs
 *   _ShrinkStream() before file_cache_set_size(). A fault on a page of the
 *   file that is not cached, in that window, inserts its page busy and then
 *   blocks in bfs_io()'s read lock of fLock. Without the mark the truncate's
 *   _FreePageRange() then waits for that page forever.
 *   Each pass: write the file (MiB) interleaved in 16 KiB pieces with a
 *   second file, so its block runs are fragmented and _ShrinkStream() has
 *   work to do; delete the second file; write and delete an evictor file
 *   (evictMiB, about 1.5x the RAM of a c9g.large) so the file's pages leave
 *   the cache. Then mmap the file; four readers fault in pages that are
 *   still cold just below the cut, in the range the next truncate removes,
 *   while the main thread shrinks the file in random 64-256 KiB steps
 *   (never grows it) down to 1 MiB. A touch that took longer than 50 us is
 *   counted as a page-in ("slow touches"), to show the pages were cold.
 *
 * Builds on Haiku: gcc -O2 -Wall -o faulttrunc1287 faulttrunc1287.c
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#ifdef __HAIKU__
#	include <OS.h>
#	define MARK(...)	debug_printf(__VA_ARGS__)
#else
#	define MARK(...)	do { } while (0)
#endif

#define PAGE 4096

static volatile int sStop;
static __thread sigjmp_buf sJump;
static __thread volatile int sArmed;

struct reader {
	volatile char*	map;
	size_t			size;
	long			touches;
	long			faults;
};


static void
msleep(int ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
}


static void
on_fault(int signal)
{
	(void)signal;
	if (sArmed)
		siglongjmp(sJump, 1);
	_exit(3);
}


static void*
reader(void* _reader)
{
	struct reader* r = _reader;
	while (!sStop) {
		for (size_t offset = 0; offset < r->size && !sStop;
				offset += PAGE) {
			if (sigsetjmp(sJump, 1) != 0) {
				/* past the end of the file just now: skip ahead */
				r->faults++;
				continue;
			}
			sArmed = 1;
			(void)r->map[offset];
			sArmed = 0;
			r->touches++;
		}
	}
	sArmed = 0;
	return NULL;
}


/* --- cold mode ----------------------------------------------------------- */

static volatile off_t sCut, sNext;
static unsigned char* sTouched;		/* one byte per page: 1 = touched */
static volatile char* sColdMap;


static long long
now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}


struct cold_reader {
	long	touches;
	long	slow;
	long	faults;
};


static void*
cold_reader(void* _reader)
{
	struct cold_reader* r = _reader;
	while (!sStop) {
		off_t cut = sCut, next = sNext;
		if (next >= cut) {
			sched_yield();
			continue;
		}
		/* the highest page of [next, cut) nobody touched yet */
		off_t offset = -1;
		for (off_t o = cut - PAGE; o >= next; o -= PAGE) {
			if (!__sync_lock_test_and_set(&sTouched[o / PAGE], 1)) {
				offset = o;
				break;
			}
		}
		if (offset < 0) {
			sched_yield();
			continue;
		}
		if (sigsetjmp(sJump, 1) != 0) {
			r->faults++;
			continue;
		}
		sArmed = 1;
		long long t0 = now_us();
		(void)sColdMap[offset];
		long long t = now_us() - t0;
		sArmed = 0;
		r->touches++;
		if (t > 50)
			r->slow++;
	}
	sArmed = 0;
	return NULL;
}


static int
write_all(int fd, const char* buffer, size_t size)
{
	return write(fd, buffer, size) == (ssize_t)size ? 0 : -1;
}


static int
run_cold(const char* dir, int passes, size_t size, size_t evict)
{
	char path[1024], other[1024], evictor[1024];
	snprintf(path, sizeof(path), "%s/faulttrunc1287.cold.%d", dir,
		(int)getpid());
	snprintf(other, sizeof(other), "%s/faulttrunc1287.other.%d", dir,
		(int)getpid());
	snprintf(evictor, sizeof(evictor), "%s/faulttrunc1287.evict.%d", dir,
		(int)getpid());
	char* buffer = malloc(1 << 20);
	memset(buffer, 'C', 1 << 20);
	sTouched = calloc(size / PAGE, 1);
	printf("faulttrunc1287 cold, %d passes, %zu MiB, evictor %zu MiB\n",
		passes, size >> 20, evict >> 20);
	long truncates = 0;

	for (int pass = 1; pass <= passes; pass++) {
		/* the file, fragmented by a second file written in between */
		int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
		int fdOther = open(other, O_RDWR | O_CREAT | O_TRUNC, 0644);
		if (fd < 0 || fdOther < 0) {
			perror("open");
			return 2;
		}
		for (size_t done = 0; done < size; done += 16384) {
			if (write_all(fd, buffer, 16384) != 0
				|| write_all(fdOther, buffer, 16384) != 0) {
				perror("write");
				return 2;
			}
		}
		fsync(fd);
		close(fdOther);
		unlink(other);

		/* push the file's pages out of the cache */
		int fdEvict = open(evictor, O_RDWR | O_CREAT | O_TRUNC, 0644);
		if (fdEvict < 0) {
			perror("open evictor");
			return 2;
		}
		for (size_t done = 0; done < evict; done += 1 << 20) {
			if (write_all(fdEvict, buffer, 1 << 20) != 0) {
				perror("write evictor");
				return 2;
			}
			if ((done >> 20) % 512 == 511) {
				fsync(fdEvict);
				printf("pass %d: evictor %zu MiB\n", pass, (done >> 20) + 1);
			}
		}
		fsync(fdEvict);
		close(fdEvict);
		unlink(evictor);
		sync();

		char* map = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
		if (map == MAP_FAILED) {
			perror("mmap");
			return 2;
		}
		sColdMap = map;
		memset(sTouched, 0, size / PAGE);
		sCut = sNext = (off_t)size;
		sStop = 0;
		struct cold_reader readers[4];
		pthread_t threads[4];
		for (int i = 0; i < 4; i++) {
			readers[i] = (struct cold_reader){ 0, 0, 0 };
			pthread_create(&threads[i], NULL, cold_reader, &readers[i]);
		}

		int steps = 0;
		while (sCut > (off_t)(1 << 20)) {
			off_t step = (off_t)PAGE * (16 + rand() % 49);	/* 64-256 KiB */
			off_t next = sCut - step;
			if (next < (off_t)(1 << 20))
				next = 1 << 20;
			sNext = next;
			__sync_synchronize();
			msleep(rand() % 2);
			if (steps % 10 == 0)
				MARK("faulttrunc1287 cold pass %d step %d cut %lld\n", pass,
					steps, (long long)next);
			if (ftruncate(fd, next) != 0) {
				perror("ftruncate");
				return 2;
			}
			sCut = next;
			steps++;
			truncates++;
			if (steps % 200 == 0) {
				long touches = 0, slow = 0;
				for (int i = 0; i < 4; i++) {
					touches += readers[i].touches;
					slow += readers[i].slow;
				}
				printf("pass %d step %d cut %lld KiB (touches %ld, slow %ld)"
					"\n", pass, steps, (long long)next >> 10, touches, slow);
			}
		}
		sStop = 1;
		long touches = 0, slow = 0, faults = 0;
		for (int i = 0; i < 4; i++) {
			pthread_join(threads[i], NULL);
			touches += readers[i].touches;
			slow += readers[i].slow;
			faults += readers[i].faults;
		}
		printf("pass %d done: %d shrinks, touches %ld, slow touches %ld, "
			"faults past EOF %ld\n", pass, steps, touches, slow, faults);
		munmap(map, size);
		close(fd);
		unlink(path);
	}
	printf("faulttrunc1287 cold: %d passes ok, %ld shrinks\n", passes,
		truncates);
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <dir> <rounds> [MiB]\n"
			"       %s cold <dir> <passes> [MiB=256] [evictMiB=6144]\n",
			argv[0], argv[0]);
		return 2;
	}
	if (strcmp(argv[1], "cold") == 0) {
		if (argc < 4)
			return 2;
		setvbuf(stdout, NULL, _IOLBF, 0);
		srand((unsigned)time(NULL) ^ (unsigned)getpid());
		struct sigaction action;
		memset(&action, 0, sizeof(action));
		action.sa_handler = on_fault;
		sigemptyset(&action.sa_mask);
		sigaction(SIGSEGV, &action, NULL);
		sigaction(SIGBUS, &action, NULL);
		size_t size = (size_t)(argc > 4 ? atoi(argv[4]) : 256) << 20;
		size_t evict = (size_t)(argc > 5 ? atoi(argv[5]) : 6144) << 20;
		return run_cold(argv[2], atoi(argv[3]), size, evict);
	}
	const char* dir = argv[1];
	int rounds = atoi(argv[2]);
	size_t size = (size_t)(argc > 3 ? atoi(argv[3]) : 16) << 20;
	setvbuf(stdout, NULL, _IOLBF, 0);
	srand((unsigned)time(NULL) ^ (unsigned)getpid());

	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_fault;
	sigemptyset(&action.sa_mask);
	sigaction(SIGSEGV, &action, NULL);
	sigaction(SIGBUS, &action, NULL);

	char path[1024];
	snprintf(path, sizeof(path), "%s/faulttrunc1287.%d", dir, (int)getpid());
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		perror("open");
		return 2;
	}
	char* buffer = malloc(1 << 20);
	memset(buffer, 'F', 1 << 20);
	for (size_t done = 0; done < size; done += 1 << 20) {
		if (write(fd, buffer, 1 << 20) != 1 << 20) {
			perror("write");
			return 2;
		}
	}
	fsync(fd);
	char* map = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) {
		perror("mmap");
		return 2;
	}

	printf("faulttrunc1287, %d rounds, %zu MiB\n", rounds, size >> 20);
	struct reader readers[2];
	pthread_t threads[2];
	for (int i = 0; i < 2; i++) {
		readers[i] = (struct reader){ map, size, 0, 0 };
		pthread_create(&threads[i], NULL, reader, &readers[i]);
	}

	for (int round = 1; round <= rounds; round++) {
		if (round % 10 == 1)
			MARK("faulttrunc1287 round %d\n", round);
		off_t cut = (off_t)PAGE * (1 + rand() % (int)(size / PAGE / 2));
		if (ftruncate(fd, cut) != 0) {
			perror("ftruncate down");
			return 2;
		}
		msleep(1 + rand() % 3);
		if (ftruncate(fd, (off_t)size) != 0) {
			perror("ftruncate up");
			return 2;
		}
		msleep(1 + rand() % 5);
		if (round % 100 == 0) {
			printf("round %d ok (touches %ld, faults past EOF %ld)\n", round,
				readers[0].touches + readers[1].touches,
				readers[0].faults + readers[1].faults);
		}
	}

	sStop = 1;
	for (int i = 0; i < 2; i++)
		pthread_join(threads[i], NULL);
	munmap(map, size);
	close(fd);
	unlink(path);
	printf("faulttrunc1287: %d rounds ok\n", rounds);
	return 0;
}
