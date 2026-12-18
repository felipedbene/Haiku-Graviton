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
 *                    pattern: a read() that returned zeros there would be
 *                    returning data that is not there yet, so zeros count as
 *                    a failure too (reported apart from stale words).
 *   mode 2 (mmap):   as mode 0, but the readers map the file once it has a
 *                    size and touch its pages through the mapping.
 *   mode 3 (ftrunc): ftruncate() to <size>; BFS zero-fills the new range in
 *                    bfs_write_stat(). Every byte must be zero.
 *   mode 4 (regrow): the file starts at <size>, all zeros. <readers> threads
 *                    each read() all of it in one call, again and again, and
 *                    a scanner thread per reader checks that reader's buffer
 *                    while the read() is still in flight. The file is
 *                    truncated to 0 and grown back to <size> with ftruncate()
 *                    while they do: a read() that checked the file before the
 *                    shrink must not copy the regrown blocks' old contents
 *                    into the buffer, not even for a moment (the PR #1277
 *                    review's hole). Every byte must be zero.
 *   mode 5 (mmap-ftrunc): as mode 3, but the readers map the file (#1279
 *                    case 1 for bfs_write_stat()).
 *   mode 6 (pwrite-map): the file starts with <size>/8 bytes of zeros; then a
 *                    1-byte pwrite() at <size> opens a gap above them. The
 *                    readers map the file and pwrite() 64 KiB from the
 *                    mapping of the gap into the zeros at the start of the
 *                    file, which does not wait for the fill (#1279 case 3).
 *                    Afterwards the start of the file must still be all
 *                    zeros: a stale block copied there stays in the file.
 *   mode 7 (signal): one pwrite() of <size> bytes of data at offset 0, while
 *                    another thread sends it SIGUSR1 (no SA_RESTART) every
 *                    100 us. A write that the signal cuts short must leave
 *                    the file at the size it wrote, with all of it data: a
 *                    tail it never wrote would be stale blocks. A round in
 *                    which no write came up short is counted, and if none
 *                    did, the run is inconclusive (exit 3).
 *   mode 8 (mmap-extend): as mode 1, but the readers map the file and read
 *                    around the highest data they have seen, which follows
 *                    the copy. Every word they see must be zero or the
 *                    written pattern, and
 *                    afterwards every word of the file must be the pattern:
 *                    a page read as zeros while it was being written must not
 *                    stay in the cache as zeros.
 *
 * Any word that is neither zero nor (modes 1, 7 and 8) the written pattern is
 * a leak;
 * a leaked word that decodes to the poison pattern is reported as such. On a
 * trunk kernel modes 0 and 2 can also panic it in VMCache::InsertPage() (see
 * graviton/evidence/1275/).
 *
 * With [hog-MiB] > 0, a child process keeps writing to that much anonymous
 * memory for the whole run, so the file cache has to evict and write back
 * pages while the file grows. That is what mode 8 needs to catch a page that
 * was copied, written back and evicted before its write finished, and then
 * read back as zeros (the hog must leave room for the file, but not much
 * more). Mode 8 then writes from a mapping of a separate, synced file of the
 * data, so that the copy faults its source in from the disk as it goes and
 * each chunk of it takes long enough for the page daemon to act.
 *
 * With [evict] = 1 (mode 8, root, TEST KERNELS ONLY), a thread keeps asking
 * the kernel to write back and evict the clean cached pages of the copy's
 * current 1 MiB chunk below its position, through BFS ioctl 14292. That
 * ioctl exists only in kernels built with
 * graviton/evidence/1275/test-evict-1292.diff, which is never committed to
 * src/; on any other kernel the run fails with "evict ioctl failed". It reaches deterministically what memory pressure reaches
 * only by chance: a page of the chunk being copied that is written back and
 * evicted before the chunk is done. The write then copies from a mapping of a
 * separate source file whose pages just ahead of the copy are evicted too,
 * so that the copy faults them in from the disk and each chunk takes a while.
 *
 * Usage: readgap1275 [dir] [rounds] [size-MiB] [readers] [mode] [poison-MiB]
 *        [hog-MiB] [evict]
 *        (defaults: /boot/home/t 20 512 2 0 <size-MiB> 0 0)
 * Build: cc -O2 -Wall -o readgap1275 readgap1275.c -lpthread
 * Exit:  0 iff no round leaked a single word or, mode 7, left a tail it never
 *        wrote (and, mode 7, a write was cut short at least once; 3 if not).
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_READERS 64
#define READ_SIZE (64 * 1024)
#define POISON_MAGIC 0xb0150000a5a50000ULL
#define DATA_MAGIC 0x0da7a00000000001ULL

static char sPath[512];
static char sPoisonPath[512];
static char sSourcePath[512];
static size_t sHogSize;
static int sEvict;
static volatile int sSourceFD = -1;
static int sFD;
static off_t sSize;
static int sMode;
static volatile int sDone;
static pthread_barrier_t sBarrier;

static uint64_t sLeakedWords;
static uint64_t sEarlyZeroWords;
static volatile uint64_t sMapFailures;
static volatile off_t sFront;
static volatile uint64_t sEvicted;
static volatile int sEvictError;
static uint64_t sPoisonWords;
static uint64_t sReads;
static off_t sFirstLeakOffset = -1;
static uint64_t sFirstLeakWord;
static pthread_mutex_t sStatsLock = PTHREAD_MUTEX_INITIALIZER;

// mode 6: the zeros at the start of the file that the readers copy into
static off_t sHead;
// mode 7
static volatile int sWriting;
static pthread_t sWriterThread;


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
		if ((sMode == 1 || sMode == 7 || sMode == 8)
			&& word == data_word(wordOffset))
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
	uint64_t leaked = 0, poison = 0, reads = 0, firstWord = 0, earlyZeros = 0;
	off_t firstOffset = -1;
	uint8_t* map = NULL;
	size_t mapSize = 0;
	off_t front = 0;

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
		if (sMode == 8) {
			// Read just behind and ahead of where the copy is (the highest
			// data this reader has seen): a page that was copied, written
			// back and evicted can only be read as zeros while the copy is
			// still in its chunk.
			off_t window = 2 * 1024 * 1024 / READ_SIZE;
			off_t base = front - window / 2 * READ_SIZE;
			if (base < 0)
				base = 0;
			offset = base + (off_t)(xorshift(&rng) % (uint64_t)window)
				* READ_SIZE;
			if (offset + READ_SIZE > limit)
				offset = limit - READ_SIZE;
		}

		if (sMode == 6) {
			// copy 64 KiB of the gap, through a mapping, into the head
			if (st.st_size < sSize + 1)
				continue;
			if (map == NULL) {
				mapSize = (size_t)sSize;
				map = mmap(NULL, mapSize, PROT_READ, MAP_SHARED, sFD, 0);
				if (map == MAP_FAILED) {
					fprintf(stderr, "mmap: %s\n", strerror(errno));
					map = NULL;
					break;
				}
			}
			off_t from = sHead + (off_t)(xorshift(&rng)
				% (uint64_t)((sSize - sHead) / READ_SIZE)) * READ_SIZE;
			off_t to = (off_t)(xorshift(&rng)
				% (uint64_t)(sHead / READ_SIZE)) * READ_SIZE;
			pwrite(sFD, map + from, READ_SIZE, to);
			reads++;
			continue;
		}

		if (sMode == 2 || sMode == 5 || sMode == 8) {
			if (map == NULL) {
				mapSize = (size_t)limit;
				map = mmap(NULL, mapSize, PROT_READ, MAP_SHARED, sFD, 0);
				if (map == MAP_FAILED) {
					// can fail while the file grows (EINVAL on Haiku); try
					// again
					sMapFailures++;
					map = NULL;
					usleep(100);
					continue;
				}
			}
			if (offset + READ_SIZE > (off_t)mapSize)
				continue;
			memcpy(buffer, map + offset, READ_SIZE);
			check_words(buffer, READ_SIZE / 8, offset, &leaked, &poison,
				&firstOffset, &firstWord);
			if (sMode == 8 && buffer[READ_SIZE / 8 - 1] != 0
				&& offset + READ_SIZE > front)
				front = offset + READ_SIZE;
			if (sMode == 8 && front > sFront)
				sFront = front;
		} else {
			ssize_t bytes = pread(sFD, buffer, READ_SIZE, offset);
			if (bytes <= 0)
				continue;
			check_words(buffer, (size_t)bytes / 8, offset, &leaked, &poison,
				&firstOffset, &firstWord);
			if (sMode == 1) {
				for (size_t i = 0; i < (size_t)bytes / 8; i++) {
					if (buffer[i] == 0)
						earlyZeros++;
				}
			}
		}
		reads++;
	}

	if (map != NULL)
		munmap(map, mapSize);
	free(buffer);

	pthread_mutex_lock(&sStatsLock);
	sLeakedWords += leaked;
	sEarlyZeroWords += earlyZeros;
	sPoisonWords += poison;
	sReads += reads;
	if (firstOffset >= 0 && sFirstLeakOffset < 0) {
		sFirstLeakOffset = firstOffset;
		sFirstLeakWord = firstWord;
	}
	pthread_mutex_unlock(&sStatsLock);
	return NULL;
}


/*	Mode 4: each reader read()s the whole file into its own buffer, again and
	again, while its scanner checks the buffer during the read(). */
struct regrow_reader {
	pthread_t	thread;
	pthread_t	scanner;
	uint64_t*	buffer;
	uint64_t	leaked;
	uint64_t	poison;
	uint64_t	reads;
	off_t		firstOffset;
	uint64_t	firstWord;
};


static void*
regrow_read(void* arg)
{
	struct regrow_reader* reader = arg;
	pthread_barrier_wait(&sBarrier);
	while (!sDone) {
		ssize_t bytes = pread(sFD, reader->buffer, (size_t)sSize, 0);
		if (bytes > 0) {
			check_words(reader->buffer, (size_t)bytes / 8, 0, &reader->leaked,
				&reader->poison, &reader->firstOffset, &reader->firstWord);
			memset(reader->buffer, 0, (size_t)bytes);
		}
		reader->reads++;
	}
	return NULL;
}


static void*
regrow_scan(void* arg)
{
	struct regrow_reader* reader = arg;
	pthread_barrier_wait(&sBarrier);
	while (!sDone) {
		// The buffer is all zeros between reads, and the file is all zeros,
		// so whatever else shows up is a leak, even if the read() then
		// returns zeros over it.
		check_words(reader->buffer, (size_t)sSize / 8, 0, &reader->leaked,
			&reader->poison, &reader->firstOffset, &reader->firstWord);
	}
	return NULL;
}


/*	Counts the words of [offset, offset + size) of the file that are not
	\a expected (0: zero; 1: the data pattern) as leaked. */
static void
check_file(off_t offset, off_t size, int pattern)
{
	size_t chunk = 1024 * 1024;
	uint64_t* buffer = malloc(chunk);
	for (off_t done = 0; done < size; done += chunk) {
		size_t length = size - done < (off_t)chunk ? (size_t)(size - done) : chunk;
		ssize_t bytes = pread(sFD, buffer, length, offset + done);
		if (bytes != (ssize_t)length) {
			fprintf(stderr, "check: pread at %lld: %zd\n",
				(long long)(offset + done), bytes);
			sLeakedWords += (length + 7) / 8;
			break;
		}
		for (size_t i = 0; i < length / 8; i++) {
			off_t wordOffset = offset + done + (off_t)i * 8;
			uint64_t want = pattern ? data_word(wordOffset) : 0;
			if (buffer[i] == want)
				continue;
			sLeakedWords++;
			if (((buffer[i] ^ POISON_MAGIC) & 0xffff000000000000ULL) == 0)
				sPoisonWords++;
			if (sFirstLeakOffset < 0) {
				sFirstLeakOffset = wordOffset;
				sFirstLeakWord = buffer[i];
				fprintf(stderr, "BAD WORD in the file at %lld: 0x%016" PRIx64
					"\n", (long long)wordOffset, buffer[i]);
			}
		}
	}
	free(buffer);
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


static void
ignore_signal(int signal)
{
	(void)signal;
}


static void*
signaller(void* arg)
{
	(void)arg;
	while (sWriting) {
		pthread_kill(sWriterThread, SIGUSR1);
		usleep(100);
	}
	return NULL;
}


static uint64_t sShortWrites;
static uint64_t sTailWords;


/*!	Mode 7: a write that a signal cuts short must not leave the file grown
	over a tail it never wrote. */
static int
grow_signalled(void)
{
	size_t chunk = (size_t)sSize;
	uint64_t* buffer = malloc(chunk);
	if (buffer == NULL)
		return -1;
	for (size_t i = 0; i < chunk / 8; i++)
		buffer[i] = data_word(i * 8);

	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_handler = ignore_signal;
	sigemptyset(&action.sa_mask);
	action.sa_flags = 0;
	sigaction(SIGUSR1, &action, NULL);

	sWriterThread = pthread_self();
	sWriting = 1;
	pthread_t thread;
	pthread_create(&thread, NULL, signaller, NULL);
	ssize_t bytes = pwrite(sFD, buffer, chunk, 0);
	int error = errno;
	sWriting = 0;
	pthread_join(thread, NULL);
	free(buffer);

	struct stat st;
	fstat(sFD, &st);
	off_t written = bytes > 0 ? bytes : 0;
	if (bytes != (ssize_t)chunk) {
		sShortWrites++;
		printf("  pwrite(%zu) = %zd (%s), file size %lld\n", chunk, bytes,
			bytes < 0 ? strerror(error) : "short", (long long)st.st_size);
	}
	if (st.st_size != written) {
		// count the tail that was never written
		printf("  file size %lld, but %lld bytes were written\n",
			(long long)st.st_size, (long long)written);
		sTailWords += (st.st_size - written + 7) / 8;
	}
	return 0;
}


/*!	Mode 8 under a hog: the data to write, in a file of its own, written and
	synced once. The write copies from a mapping of it, so that the copy
	faults its source in from the disk page by page while the hog keeps
	memory short: each chunk of the copy then takes long enough for the page
	daemon to evict pages of it that write-back has cleaned. */
static int
write_source(void)
{
	size_t chunk = 1024 * 1024;
	uint64_t* buffer = malloc(chunk);
	int fd = open(sSourcePath, O_CREAT | O_TRUNC | O_WRONLY, 0600);
	if (buffer == NULL || fd < 0) {
		perror("open source");
		return -1;
	}
	for (off_t offset = 0; offset < sSize; offset += chunk) {
		for (size_t i = 0; i < chunk / 8; i++)
			buffer[i] = data_word((uint64_t)offset + i * 8);
		if (pwrite(fd, buffer, chunk, offset) != (ssize_t)chunk) {
			perror("write source");
			close(fd);
			return -1;
		}
	}
	fsync(fd);
	close(fd);
	free(buffer);
	return 0;
}


static void
remove_source(void)
{
	unlink(sSourcePath);
}


static int
grow(void)
{
	if (sMode == 8 && (sHogSize > 0 || sEvict)) {
		int fd = open(sSourcePath, O_RDONLY);
		if (fd < 0)
			return -1;
		void* source = mmap(NULL, (size_t)sSize, PROT_READ, MAP_SHARED, fd,
			0);
		if (source == MAP_FAILED) {
			close(fd);
			return -1;
		}
		sSourceFD = fd;
		ssize_t bytes = pwrite(sFD, source, (size_t)sSize, 0);
		sSourceFD = -1;
		munmap(source, (size_t)sSize);
		close(fd);
		return bytes == (ssize_t)sSize ? 0 : -1;
	}
	if (sMode == 1 || sMode == 8) {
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
	if (sMode == 3 || sMode == 5)
		return ftruncate(sFD, sSize);
	if (sMode == 4) {
		if (ftruncate(sFD, 0) != 0)
			return -1;
		return ftruncate(sFD, sSize);
	}
	if (sMode == 7)
		return grow_signalled();

	char byte = 'x';
	return pwrite(sFD, &byte, 1, sSize) == 1 ? 0 : -1;
}


static pid_t sHog = -1;


static void
stop_hog(void)
{
	if (sHog > 0) {
		kill(sHog, SIGKILL);
		waitpid(sHog, NULL, 0);
		sHog = -1;
	}
}


/*!	Keeps \a size bytes of anonymous memory in use until killed. */
static pid_t
start_hog(size_t size)
{
	pid_t pid = fork();
	if (pid != 0)
		return pid;

	uint8_t* memory = mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (memory == MAP_FAILED) {
		perror("hog: mmap");
		_exit(1);
	}
	long pageSize = sysconf(_SC_PAGESIZE);
	for (uint8_t value = 1;; value++) {
		for (size_t i = 0; i < size; i += pageSize)
			memory[i] = value;
	}
}


#define BFS_TEST_EVICT_IOCTL 14292


/*!	Mode 8 with [evict]: writes back and evicts the clean cached pages of the
	copy's current chunk below its position, again and again (test kernels
	only). */
static void*
evictor(void* arg)
{
	(void)arg;
	while (!sDone) {
		// Only the part of BFS's current 1 MiB copy chunk below the copy
		// (chunks are 1 MiB aligned, and mode 8 writes from offset 0): a page
		// read as zeros there must stay cached for the final check to see
		// it, so the pages of chunks that are done are left alone.
		off_t front = sFront;
		off_t range[2];
		range[0] = front & ~(off_t)(1024 * 1024 - 1);
		range[1] = (front - range[0]) & ~(off_t)4095;
		if (range[1] > 0) {
			if (ioctl(sFD, BFS_TEST_EVICT_IOCTL, range, sizeof(range)) != 0) {
				sEvictError = errno;
				break;
			}
			sEvicted += (uint64_t)range[1];
		}

		// Keep the copy's source out of the cache just ahead of it, so that
		// the copy faults it in from the disk and each chunk takes a while.
		int sourceFD = sSourceFD;
		if (sourceFD >= 0) {
			range[0] = front & ~(off_t)4095;
			range[1] = 8 * 1024 * 1024;
			ioctl(sourceFD, BFS_TEST_EVICT_IOCTL, range, sizeof(range));
		}
		usleep(200);
	}
	return NULL;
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
	size_t hogSize = argc > 7 ? (size_t)atoll(argv[7]) * 1024 * 1024 : 0;
	sHogSize = hogSize;
	int evict = argc > 8 ? atoi(argv[8]) : 0;
	sEvict = evict;

	if (readers < 1 || readers > MAX_READERS || sMode < 0 || sMode > 8
		|| rounds < 1 || sSize < 4 * READ_SIZE) {
		fprintf(stderr, "bad arguments\n");
		return 2;
	}

	snprintf(sPath, sizeof(sPath), "%s/readgap1275.%d", dir, (int)getpid());
	snprintf(sPoisonPath, sizeof(sPoisonPath), "%s/readgap1275-poison.%d", dir,
		(int)getpid());

	int leakedRounds = 0;
	uint64_t totalLeaked = 0, totalPoison = 0, totalReads = 0;

	snprintf(sSourcePath, sizeof(sSourcePath), "%s/readgap1275-source.%d",
		dir, (int)getpid());
	if (sMode == 8 && (hogSize > 0 || evict)) {
		if (write_source() != 0)
			return 2;
		atexit(remove_source);
	}

	if (hogSize > 0) {
		sHog = start_hog(hogSize);
		if (sHog < 0) {
			perror("fork");
			return 2;
		}
		atexit(stop_hog);
		// let it take its memory first
		sleep(5);
	}

	for (int round = 0; round < rounds; round++) {
		if (poisonSize > 0 && write_poison(poisonSize) != 0)
			return 2;

		sFD = open(sPath, O_CREAT | O_TRUNC | O_RDWR, 0600);
		if (sFD < 0) {
			perror("open");
			return 2;
		}

		sDone = 0;
		uint64_t tailWordsBefore = sTailWords;
		sLeakedWords = sPoisonWords = sReads = sEarlyZeroWords = 0;
		sFirstLeakOffset = -1;

		// The starting state of the file. For mode 4 its zeros are left in
		// the cache, not written: the blocks under them still hold the
		// poison, and the regrow is likely to get the same blocks back.
		if (sMode == 4 && ftruncate(sFD, sSize) != 0) {
			perror("ftruncate");
			return 2;
		}
		if (sMode == 6) {
			sHead = sSize / 8;
			sHead &= ~(off_t)(READ_SIZE - 1);
			if (sHead < READ_SIZE)
				sHead = READ_SIZE;
			if (ftruncate(sFD, sHead) != 0 || fsync(sFD) != 0) {
				perror("ftruncate");
				return 2;
			}
		}

		pthread_t threads[MAX_READERS];
		struct regrow_reader regrowReaders[MAX_READERS];
		if (sMode == 4) {
			pthread_barrier_init(&sBarrier, NULL, 2 * readers + 1);
			for (int i = 0; i < readers; i++) {
				struct regrow_reader* r = &regrowReaders[i];
				memset(r, 0, sizeof(*r));
				r->firstOffset = -1;
				r->buffer = calloc(1, (size_t)sSize);
				if (r->buffer == NULL) {
					fprintf(stderr, "out of memory\n");
					return 2;
				}
				pthread_create(&r->thread, NULL, regrow_read, r);
				pthread_create(&r->scanner, NULL, regrow_scan, r);
			}
		} else {
			pthread_barrier_init(&sBarrier, NULL, readers + 1);
			for (int i = 0; i < readers; i++) {
				pthread_create(&threads[i], NULL, reader,
					(void*)(uintptr_t)(i + 1));
			}
		}
		pthread_barrier_wait(&sBarrier);

		if (sMode == 4) {
			// let the read()s get going on the cached zeros first
			usleep(2000);
		}
		pthread_t evictThread;
		sFront = 0;
		if (evict && sMode == 8)
			pthread_create(&evictThread, NULL, evictor, NULL);
		if (grow() != 0) {
			fprintf(stderr, "grow: %s\n", strerror(errno));
			return 2;
		}
		// Keep reading briefly after the write returned: whatever is read
		// now must be correct too.
		usleep(20000);
		sDone = 1;
		if (evict && sMode == 8) {
			pthread_join(evictThread, NULL);
			if (sEvictError != 0) {
				fprintf(stderr, "evict ioctl failed: %s (a kernel without "
					"test-evict-1292.diff?)\n", strerror(sEvictError));
				return 2;
			}
		}
		if (sMode == 4) {
			for (int i = 0; i < readers; i++) {
				struct regrow_reader* r = &regrowReaders[i];
				pthread_join(r->thread, NULL);
				pthread_join(r->scanner, NULL);
				sLeakedWords += r->leaked;
				sPoisonWords += r->poison;
				sReads += r->reads;
				if (r->firstOffset >= 0 && sFirstLeakOffset < 0) {
					sFirstLeakOffset = r->firstOffset;
					sFirstLeakWord = r->firstWord;
				}
				free(r->buffer);
			}
		} else {
			for (int i = 0; i < readers; i++)
				pthread_join(threads[i], NULL);
		}
		pthread_barrier_destroy(&sBarrier);

		// What stays in the file
		if (sMode == 6)
			check_file(0, sHead, 0);
		if (sMode == 8)
			check_file(0, sSize, 1);
		if (sMode == 7) {
			struct stat st;
			fstat(sFD, &st);
			check_file(0, st.st_size, 1);
		}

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
		} else if (sTailWords > tailWordsBefore) {
			leakedRounds++;
			printf("round %d: TAIL: the file kept %" PRIu64 " words it never "
				"wrote\n", round, sTailWords - tailWordsBefore);
		} else if (sEarlyZeroWords > 0) {
			leakedRounds++;
			printf("round %d: EARLY ZEROS: read() returned %" PRIu64 " zero "
				"words of data being written, in %" PRIu64 " reads\n", round,
				sEarlyZeroWords, sReads);
		} else {
			printf("round %d: clean (%" PRIu64 " reads)\n", round, sReads);
		}
		fflush(stdout);
	}

	stop_hog();

	if (sMode == 7) {
		printf("readgap1275: %" PRIu64 " of %d writes came up short, %" PRIu64
			" words of never-written tail\n", sShortWrites, rounds, sTailWords);
		if (leakedRounds == 0 && sShortWrites == 0 && sTailWords == 0) {
			printf("readgap1275: INCONCLUSIVE, no write was cut short\n");
			return 3;
		}
	}
	printf("readgap1275: %d of %d rounds leaked stale data or read zeros "
		"early (mode %d, size %lld"
		" MiB, readers %d, poison %lld MiB, hog %lld MiB; %" PRIu64
		" words leaked, %" PRIu64 " poison, %" PRIu64 " reads, %" PRIu64
		" mmap retries, %" PRIu64 " pages evicted)\n",
		leakedRounds, rounds, sMode, (long long)(sSize / (1024 * 1024)), readers,
		(long long)(poisonSize / (1024 * 1024)),
		(long long)(hogSize / (1024 * 1024)), totalLeaked, totalPoison, totalReads,
		(uint64_t)sMapFailures, (uint64_t)sEvicted);
	return leakedRounds == 0 ? 0 : 1;
}
