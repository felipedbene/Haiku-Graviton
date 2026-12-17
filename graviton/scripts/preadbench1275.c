/*
 * preadbench1275 -- cost of a cached pread() for the issue 1275 A/B, alone and
 * against a concurrent appender.
 *
 * <n> preads of <size> bytes at random page-aligned offsets of the first 64 MiB
 * of a file whose pages are all in the cache. With "append", another thread
 * keeps appending 4 KiB to the same file (O_APPEND) while they run: an
 * extending write holds the inode's write lock until its transaction is done,
 * and BFS's read() now takes the read lock to look for a range being
 * initialized (PR C), so this is where a reader could stall behind a writer.
 * Prints ns per call, and the number of appends.
 *
 * Usage: preadbench1275 <file> [n] [size] [append]
 * Build: cc -O2 -Wall -o preadbench1275 preadbench1275.c -lpthread
 */
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char* sPath;
static volatile int sDone;
static long sAppends;


static void*
appender(void* arg)
{
	(void)arg;
	static char block[4096];
	memset(block, 0x5a, sizeof(block));
	int fd = open(sPath, O_WRONLY | O_APPEND);
	while (!sDone) {
		if (write(fd, block, sizeof(block)) == (ssize_t)sizeof(block))
			sAppends++;
	}
	close(fd);
	return NULL;
}


int
main(int argc, char** argv)
{
	sPath = argc > 1 ? argv[1] : "/boot/home/t/preadbench.dat";
	long n = argc > 2 ? atol(argv[2]) : 1000000;
	size_t size = argc > 3 ? (size_t)atol(argv[3]) : 4096;
	int append = argc > 4 && strcmp(argv[4], "append") == 0;
	const off_t fileSize = 64 << 20;
	static char buf[1 << 20];

	int fd = open(sPath, O_CREAT | O_TRUNC | O_RDWR, 0600);
	for (off_t o = 0; o < fileSize; o += sizeof(buf))
		pwrite(fd, buf, sizeof(buf), o);
	for (off_t o = 0; o < fileSize; o += sizeof(buf))
		pread(fd, buf, sizeof(buf), o);

	pthread_t thread;
	if (append)
		pthread_create(&thread, NULL, appender, NULL);

	unsigned long long x = 88172645463325252ULL;
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (long i = 0; i < n; i++) {
		x ^= x << 13; x ^= x >> 7; x ^= x << 17;
		pread(fd, buf, size, (off_t)(x % (fileSize / 4096)) * 4096);
	}
	clock_gettime(CLOCK_MONOTONIC, &b);

	if (append) {
		sDone = 1;
		pthread_join(thread, NULL);
	}

	double ns = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / n;
	printf("preadbench1275: %ld x %zu-byte cached pread%s: %.0f ns/call"
		" (%ld appends)\n", n, size, append ? " vs appender" : "", ns,
		sAppends);
	close(fd);
	unlink(sPath);
	return 0;
}
