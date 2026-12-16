/*
 * pwrite1146 -- out-of-order parallel pwrite()s past EOF must not lose data
 * (issue 1146).
 *
 * Each round creates a new, empty file and has <threads> threads write <parts>
 * chunks of <chunk> bytes into it with pwrite(), each at its own offset. The
 * chunks are handed out in a shuffled order, so a thread often writes past the
 * current end of the file while another thread is writing below it -- the way
 * a parallel downloader (aws-sdk-go-v2's s3 manager, aws-cli's s3 cp) fills a
 * file. Every 8-byte word of a chunk carries its own file offset, so the read
 * back finds any byte that is missing, zero or misplaced. A correct file
 * system leaves every word in place.
 *
 * Usage: pwrite1146 [dir] [rounds] [threads] [parts] [chunk-KiB] [prealloc]
 *        (defaults: /tmp 50 8 64 256 0). prealloc=1 sizes the file with
 *        ftruncate() first, the control that issue 1146 reports as clean.
 * Build: cc -O2 -Wall -o pwrite1146 pwrite1146.c -lpthread
 * Exit:  0 iff every round reads back intact.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_THREADS 64

static char sPath[512];
static int sFD;
static int sParts;
static size_t sChunk;
static int* sOrder;
static int sNext;
static pthread_mutex_t sNextLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t sBarrier;
static uint64_t sSeed;


static uint64_t
word_at(uint64_t offset)
{
	/* never zero, so a zero-filled word always shows */
	return (offset ^ sSeed) | 1;
}


static int
next_part(void)
{
	int part = -1;
	pthread_mutex_lock(&sNextLock);
	if (sNext < sParts)
		part = sOrder[sNext++];
	pthread_mutex_unlock(&sNextLock);
	return part;
}


static void*
writer(void* arg)
{
	uint64_t* buffer = malloc(sChunk);
	int part;
	(void)arg;
	if (buffer == NULL) {
		perror("malloc");
		exit(2);
	}

	pthread_barrier_wait(&sBarrier);

	while ((part = next_part()) >= 0) {
		uint64_t base = (uint64_t)part * sChunk;
		size_t i, done = 0;
		for (i = 0; i < sChunk / 8; i++)
			buffer[i] = word_at(base + i * 8);
		while (done < sChunk) {
			ssize_t n = pwrite(sFD, (char*)buffer + done, sChunk - done,
				(off_t)(base + done));
			if (n < 0) {
				if (errno == EINTR)
					continue;
				perror("pwrite");
				exit(2);
			}
			done += n;
		}
	}

	free(buffer);
	return NULL;
}


/* Returns the number of chunks that did not read back intact. */
static int
verify(int round)
{
	uint64_t* buffer = malloc(sChunk);
	int bad = 0, part;
	struct stat st;

	if (fstat(sFD, &st) != 0) {
		perror("fstat");
		exit(2);
	}
	if ((uint64_t)st.st_size != (uint64_t)sParts * sChunk) {
		printf("round %d: size %" PRId64 ", expected %" PRIu64 "\n", round,
			(int64_t)st.st_size, (uint64_t)sParts * sChunk);
		bad++;
	}

	for (part = 0; part < sParts; part++) {
		uint64_t base = (uint64_t)part * sChunk;
		size_t i, zero = 0, wrong = 0, first = (size_t)-1;
		ssize_t n = pread(sFD, buffer, sChunk, (off_t)base);
		if (n != (ssize_t)sChunk) {
			printf("round %d: short read of chunk %d: %zd\n", round, part, n);
			bad++;
			continue;
		}
		for (i = 0; i < sChunk / 8; i++) {
			if (buffer[i] == word_at(base + i * 8))
				continue;
			if (first == (size_t)-1)
				first = i * 8;
			if (buffer[i] == 0)
				zero++;
			else
				wrong++;
		}
		if (zero != 0 || wrong != 0) {
			printf("round %d: chunk %d (offset %" PRIu64 "): %zu zero words, "
				"%zu wrong words, first bad byte at +%zu\n", round, part, base,
				zero, wrong, first);
			bad++;
		}
	}

	free(buffer);
	return bad;
}


int
main(int argc, char** argv)
{
	const char* dir = argc > 1 ? argv[1] : "/tmp";
	int rounds = argc > 2 ? atoi(argv[2]) : 50;
	int threads = argc > 3 ? atoi(argv[3]) : 8;
	int prealloc;
	int round, failed = 0, i;
	pthread_t thread[MAX_THREADS];

	sParts = argc > 4 ? atoi(argv[4]) : 64;
	sChunk = (size_t)(argc > 5 ? atoi(argv[5]) : 256) * 1024;
	prealloc = argc > 6 ? atoi(argv[6]) : 0;
	if (rounds < 1 || threads < 1 || threads > MAX_THREADS || sParts < 2
		|| sChunk < 8) {
		fprintf(stderr, "usage: %s [dir] [rounds] [threads] [parts] "
			"[chunk-KiB] [prealloc]\n", argv[0]);
		return 2;
	}

	snprintf(sPath, sizeof(sPath), "%s/pwrite1146.%d", dir, (int)getpid());
	sOrder = malloc(sizeof(int) * sParts);
	srandom((unsigned)getpid());

	for (round = 0; round < rounds; round++) {
		int bad;

		sSeed = ((uint64_t)random() << 32) ^ (uint64_t)random();
		for (i = 0; i < sParts; i++)
			sOrder[i] = i;
		/* shuffle, so writes land past EOF out of order */
		for (i = sParts - 1; i > 0; i--) {
			int j = random() % (i + 1), t = sOrder[i];
			sOrder[i] = sOrder[j];
			sOrder[j] = t;
		}
		sNext = 0;

		unlink(sPath);
		sFD = open(sPath, O_RDWR | O_CREAT | O_TRUNC, 0644);
		if (sFD < 0) {
			perror(sPath);
			return 2;
		}
		if (prealloc && ftruncate(sFD, (off_t)sParts * sChunk) != 0) {
			perror("ftruncate");
			return 2;
		}

		pthread_barrier_init(&sBarrier, NULL, threads);
		for (i = 0; i < threads; i++)
			pthread_create(&thread[i], NULL, writer, NULL);
		for (i = 0; i < threads; i++)
			pthread_join(thread[i], NULL);
		pthread_barrier_destroy(&sBarrier);

		bad = verify(round);
		if (bad != 0)
			failed++;
		close(sFD);
	}

	unlink(sPath);
	printf("pwrite1146: %d of %d rounds lost data (threads %d, parts %d, "
		"chunk %zu, prealloc %d)\n", failed, rounds, threads, sParts, sChunk,
		prealloc);
	return failed == 0 ? 0 : 1;
}
