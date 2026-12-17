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
 * Usage: faulttrunc1287 <dir> <rounds> [MiB=16]
 *   Two threads read one byte of every page of a MAP_SHARED mapping of a
 *   file, over and over. The main thread truncates the file to a random
 *   page boundary in its first half and back to full size, every few ms, so
 *   the pages past the cut leave the cache and the readers' next touch has
 *   to read them in again. A touch past the current end of file faults
 *   (SIGSEGV/SIGBUS); the reader catches it and goes on. Prints a line every
 *   100 rounds. A round that never comes back is the deadlock.
 *
 * Builds on Haiku: gcc -O2 -Wall -o faulttrunc1287 faulttrunc1287.c
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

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


int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <dir> <rounds> [MiB]\n", argv[0]);
		return 2;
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
