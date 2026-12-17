/*
 * readgap1275 -- a read of a growing file must never return another file's
 * old blocks (issue 1275).
 *
 * Each round first writes a "poison" file whose every 8-byte word carries a
 * known non-zero pattern, syncs it, and deletes it, so that the next file
 * allocation is likely to reuse its blocks. A new, empty file is then grown
 * while <readers> threads read the newly grown range:
 *
 *   mode 0 (gap):    pwrite() of one byte at offset <size>. BFS grows the file
 *                    to <size> + 1 and zero-fills [0, <size>) afterwards,
 *                    without holding the inode lock. Every byte a reader sees
 *                    below <size> must be zero.
 *   mode 1 (extend): pwrite() of <size> bytes of data at offset 0, with no
 *                    gap. Every word a reader sees must be the written
 *                    pattern.
 *   mode 2 (mmap):   as mode 0, but the readers map the file once it has a
 *                    size and touch its pages through the mapping.
 *   mode 3 (ftrunc): ftruncate() to <size>; BFS zero-fills the new range in
 *                    bfs_write_stat(). Every byte must be zero.
 *
 * Any word that is neither zero nor (mode 1) the written pattern is a leak;
 * a leaked word that decodes to the poison pattern is reported as such. On a
 * trunk kernel modes 0 and 2 can also panic it in VMCache::InsertPage() (see
 * graviton/evidence/1275/).
 *
 * Usage: readgap1275 [dir] [rounds] [size-MiB] [readers] [mode] [poison-MiB]
 *        (defaults: /boot/home/t 20 512 2 0 <size-MiB>)
 * Build: cc -O2 -Wall -o readgap1275 readgap1275.c -lpthread
 * Exit:  0 iff no round leaked a single word.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_READERS 64
#define READ_SIZE (64 * 1024)
#define POISON_MAGIC 0xb0150000a5a50000ULL
#define DATA_MAGIC 0x0da7a00000000001ULL

static char sPath[512];
static char sPoisonPath[512];
static int sFD;
static off_t sSize;
static int sMode;
static volatile int sDone;
static pthread_barrier_t sBarrier;

static uint64_t sLeakedWords;
static uint64_t sPoisonWords;
static uint64_t sReads;
static off_t sFirstLeakOffset = -1;
static uint64_t sFirstLeakWord;
static pthread_mutex_t sStatsLock = PTHREAD_MUTEX_INITIALIZER;


static uint64_t
poison_word(uint64_t offset)
{
	return POISON_MAGIC ^ (offset >> 3);
}


static uint64_t
data_word(uint64_t offset)
{
	return DATA_MAGIC ^ (offset << 8);
}


static void
check_words(const uint64_t* words, size_t count, off_t offset, uint64_t* leaked,
	uint64_t* poison, off_t* firstOffset, uint64_t* firstWord)
{
	for (size_t i = 0; i < count; i++) {
		uint64_t word = words[i];
		off_t wordOffset = offset + (off_t)i * 8;
		if (word == 0)
			continue;
		if (sMode == 1 && word == data_word(wordOffset))
			continue;
		(*leaked)++;
		if (((word ^ POISON_MAGIC) & 0xffff000000000000ULL) == 0)
			(*poison)++;
		if (*firstOffset < 0) {
			*firstOffset = wordOffset;
			*firstWord = word;
			// Report it right away: a trunk kernel can panic later in the
			// same round (see graviton/evidence/1275/).
			fprintf(stderr, "LEAK at %lld: 0x%016" PRIx64 "%s\n",
				(long long)wordOffset, word,
				((word ^ POISON_MAGIC) & 0xffff000000000000ULL) == 0
					? " (poison)" : "");
		}
	}
}


static uint64_t
xorshift(uint64_t* state)
{
	uint64_t x = *state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return x;
}


static void*
reader(void* arg)
{
	uint64_t rng = (uintptr_t)arg * 0x9e3779b97f4a7c15ULL + 1;
	uint64_t* buffer = malloc(READ_SIZE);
	uint64_t leaked = 0, poison = 0, reads = 0, firstWord = 0;
	off_t firstOffset = -1;
	uint8_t* map = NULL;
	size_t mapSize = 0;

	pthread_barrier_wait(&sBarrier);

	while (!sDone) {
		struct stat st;
		if (fstat(sFD, &st) != 0 || st.st_size <= 0)
			continue;

		// Read the upper half of the range: the zero-fill runs upwards from
		// the old end of the file, so that is where it is the furthest
		// behind.
		off_t limit = st.st_size < sSize ? st.st_size : sSize;
		limit &= ~(off_t)(READ_SIZE - 1);
		if (limit < 2 * READ_SIZE)
			continue;
		off_t half = limit / 2;
		off_t offset = half + (off_t)(xorshift(&rng)
			% (uint64_t)((limit - half) / READ_SIZE)) * READ_SIZE;

		if (sMode == 2) {
			if (map == NULL) {
				mapSize = (size_t)limit;
				map = mmap(NULL, mapSize, PROT_READ, MAP_SHARED, sFD, 0);
				if (map == MAP_FAILED) {
					fprintf(stderr, "mmap: %s\n", strerror(errno));
					map = NULL;
					break;
				}
			}
			if (offset + READ_SIZE > (off_t)mapSize)
				continue;
			memcpy(buffer, map + offset, READ_SIZE);
			check_words(buffer, READ_SIZE / 8, offset, &leaked, &poison,
				&firstOffset, &firstWord);
		} else {
			ssize_t bytes = pread(sFD, buffer, READ_SIZE, offset);
			if (bytes <= 0)
				continue;
			check_words(buffer, (size_t)bytes / 8, offset, &leaked, &poison,
				&firstOffset, &firstWord);
		}
		reads++;
	}

	if (map != NULL)
		munmap(map, mapSize);
	free(buffer);

	pthread_mutex_lock(&sStatsLock);
	sLeakedWords += leaked;
	sPoisonWords += poison;
	sReads += reads;
	if (firstOffset >= 0 && sFirstLeakOffset < 0) {
		sFirstLeakOffset = firstOffset;
		sFirstLeakWord = firstWord;
	}
	pthread_mutex_unlock(&sStatsLock);
	return NULL;
}


static int
write_poison(off_t size)
{
	size_t chunk = 1024 * 1024;
	uint64_t* buffer = malloc(chunk);
	int fd = open(sPoisonPath, O_CREAT | O_TRUNC | O_WRONLY, 0600);
	if (fd < 0) {
		perror("open poison");
		return -1;
	}
	for (off_t offset = 0; offset < size; offset += chunk) {
		for (size_t i = 0; i < chunk / 8; i++)
			buffer[i] = poison_word((uint64_t)offset + i * 8);
		if (pwrite(fd, buffer, chunk, offset) != (ssize_t)chunk) {
			perror("write poison");
			close(fd);
			return -1;
		}
	}
	fsync(fd);
	close(fd);
	unlink(sPoisonPath);
	sync();
	free(buffer);
	return 0;
}


static int
grow(void)
{
	if (sMode == 1) {
		size_t chunk = (size_t)sSize;
		uint64_t* buffer = malloc(chunk);
		if (buffer == NULL)
			return -1;
		for (size_t i = 0; i < chunk / 8; i++)
			buffer[i] = data_word(i * 8);
		ssize_t bytes = pwrite(sFD, buffer, chunk, 0);
		free(buffer);
		return bytes == (ssize_t)chunk ? 0 : -1;
	}
	if (sMode == 3)
		return ftruncate(sFD, sSize);

	char byte = 'x';
	return pwrite(sFD, &byte, 1, sSize) == 1 ? 0 : -1;
}


int
main(int argc, char** argv)
{
	const char* dir = argc > 1 ? argv[1] : "/boot/home/t";
	int rounds = argc > 2 ? atoi(argv[2]) : 20;
	sSize = (off_t)(argc > 3 ? atoll(argv[3]) : 512) * 1024 * 1024;
	int readers = argc > 4 ? atoi(argv[4]) : 2;
	sMode = argc > 5 ? atoi(argv[5]) : 0;
	off_t poisonSize = argc > 6
		? (off_t)atoll(argv[6]) * 1024 * 1024 : sSize;

	if (readers < 1 || readers > MAX_READERS || sMode < 0 || sMode > 3
		|| rounds < 1 || sSize < 4 * READ_SIZE) {
		fprintf(stderr, "bad arguments\n");
		return 2;
	}

	snprintf(sPath, sizeof(sPath), "%s/readgap1275.%d", dir, (int)getpid());
	snprintf(sPoisonPath, sizeof(sPoisonPath), "%s/readgap1275-poison.%d", dir,
		(int)getpid());

	int leakedRounds = 0;
	uint64_t totalLeaked = 0, totalPoison = 0, totalReads = 0;

	for (int round = 0; round < rounds; round++) {
		if (poisonSize > 0 && write_poison(poisonSize) != 0)
			return 2;

		sFD = open(sPath, O_CREAT | O_TRUNC | O_RDWR, 0600);
		if (sFD < 0) {
			perror("open");
			return 2;
		}

		sDone = 0;
		sLeakedWords = sPoisonWords = sReads = 0;
		sFirstLeakOffset = -1;
		pthread_barrier_init(&sBarrier, NULL, readers + 1);

		pthread_t threads[MAX_READERS];
		for (int i = 0; i < readers; i++)
			pthread_create(&threads[i], NULL, reader, (void*)(uintptr_t)(i + 1));
		pthread_barrier_wait(&sBarrier);

		if (grow() != 0) {
			fprintf(stderr, "grow: %s\n", strerror(errno));
			return 2;
		}
		// Keep reading briefly after the write returned: whatever is read
		// now must be correct too.
		usleep(20000);
		sDone = 1;
		for (int i = 0; i < readers; i++)
			pthread_join(threads[i], NULL);
		pthread_barrier_destroy(&sBarrier);

		close(sFD);
		unlink(sPath);

		totalLeaked += sLeakedWords;
		totalPoison += sPoisonWords;
		totalReads += sReads;
		if (sLeakedWords > 0) {
			leakedRounds++;
			printf("round %d: LEAK %" PRIu64 " words (%" PRIu64 " poison) in %"
				PRIu64 " reads, first at %lld = 0x%016" PRIx64 "\n",
				round, sLeakedWords, sPoisonWords, sReads,
				(long long)sFirstLeakOffset, sFirstLeakWord);
		} else {
			printf("round %d: clean (%" PRIu64 " reads)\n", round, sReads);
		}
		fflush(stdout);
	}

	printf("readgap1275: %d of %d rounds leaked stale data (mode %d, size %lld"
		" MiB, readers %d, poison %lld MiB; %" PRIu64
		" words leaked, %" PRIu64 " poison, %" PRIu64 " reads)\n",
		leakedRounds, rounds, sMode, (long long)(sSize / (1024 * 1024)), readers,
		(long long)(poisonSize / (1024 * 1024)), totalLeaked, totalPoison, totalReads);
	return leakedRounds == 0 ? 0 : 1;
}
