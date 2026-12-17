/*
 * cacherace1279 -- file cache races and dropped copy results (issue 1279).
 *
 * Modes:
 *   prep <dir> <MiB>      Writes <dir>/race.dat and <dir>/self.dat, <MiB> each,
 *                         every 8-byte word holding word_at(offset), and syncs.
 *                         Reboot after this, so neither file is in the cache.
 *   writers <dir> <secs> <writers> <readers>
 *                         <writers> threads pwrite() random lengths (1..96
 *                         pages, at a random byte offset in the first page)
 *                         at random offsets of race.dat, while <readers>
 *                         threads pread() single pages at random offsets. The
 *                         file is fully allocated (prepared above), so BFS has
 *                         no gap marker that serializes anything: the writers
 *                         meet in do_cache_io() only. On a kernel whose
 *                         do_cache_io() unlocks the cache with pages looked up
 *                         but not inserted, a reader's or another writer's
 *                         insert there panics in VMCache::InsertPage(). Every
 *                         writer writes word_at(offset), so afterwards every
 *                         word must still be word_at(offset).
 *   self <dir> <MiB>      Maps self.dat and pwrite()s each 128 KiB chunk from
 *                         the mapping onto itself (source == destination). The
 *                         first touch of the source faults on a page that
 *                         write_to_cache() has just inserted busy. With page
 *                         waits disallowed that fault fails; a kernel that
 *                         drops the copy result stores the never-filled page,
 *                         uninitialised RAM, as file data. The file must be
 *                         unchanged afterwards.
 *   unmapped <dir> <KiB>  First fills and frees <KiB> * 64 of memory with
 *                         RAM_POISON, so free pages hold it. Then write()s
 *                         <KiB> from a just-unmapped address to a new file at
 *                         offset 0, and again at offset 100 (a partial first
 *                         page) to a second file. The write must fail or come
 *                         up short, and no RAM_POISON word may show up in
 *                         either file. Non-zero words that are not RAM_POISON
 *                         are counted separately: they are the new blocks'
 *                         old disk contents, which BFS exposes because it
 *                         raises the size before the data is written (#1275).
 *
 * Build: cc -O2 -Wall -o cacherace1279 cacherace1279.c -lpthread
 * Exit:  0 iff the mode's check passes; a panic, of course, never returns.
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
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PAGE		4096
#define CHUNK		(128 * 1024)
#define MAX_THREADS	64
#define RAM_POISON	0x5a17c0de5a17c0deULL

static char sRacePath[512];
static char sSelfPath[512];
static int sFD;
static off_t sFileSize;
static volatile int sStop;


static uint64_t
word_at(uint64_t offset)
{
	/* never zero, and different from RAM_POISON */
	return (offset * 0x9e3779b97f4a7c15ULL) | 1;
}


static uint64_t
next_random(uint64_t* state)
{
	uint64_t x = *state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return x;
}


static void
fill_pattern(unsigned char* buffer, off_t offset, size_t length)
{
	/* word_at() of each aligned word, also for an unaligned start */
	for (size_t i = 0; i < length; i++) {
		off_t at = offset + (off_t)i;
		uint64_t word = word_at((uint64_t)(at & ~(off_t)7));
		buffer[i] = ((unsigned char*)&word)[at & 7];
	}
}


/* Returns the number of words of [0, size) that are not word_at(). */
static long long
verify_pattern(int fd, off_t size)
{
	uint64_t* buffer = malloc(CHUNK);
	long long bad = 0;
	for (off_t offset = 0; offset < size; offset += CHUNK) {
		ssize_t bytes = pread(fd, buffer, CHUNK, offset);
		if (bytes != CHUNK) {
			fprintf(stderr, "short read at %lld: %zd\n", (long long)offset,
				bytes);
			bad++;
			continue;
		}
		for (size_t i = 0; i < CHUNK / 8; i++) {
			uint64_t expected = word_at(offset + i * 8);
			if (buffer[i] != expected) {
				if (bad < 8) {
					fprintf(stderr, "  word at %lld: %#" PRIx64 " (expected %#"
						PRIx64 ")\n", (long long)(offset + i * 8), buffer[i],
						expected);
				}
				bad++;
			}
		}
	}
	free(buffer);
	return bad;
}


static int
write_pattern_file(const char* path, off_t size)
{
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		perror(path);
		return -1;
	}
	unsigned char* buffer = malloc(CHUNK);
	for (off_t offset = 0; offset < size; offset += CHUNK) {
		fill_pattern(buffer, offset, CHUNK);
		if (pwrite(fd, buffer, CHUNK, offset) != CHUNK) {
			perror("pwrite");
			return -1;
		}
	}
	free(buffer);
	fsync(fd);
	close(fd);
	return 0;
}


static int
do_prep(off_t size)
{
	if (write_pattern_file(sRacePath, size) != 0
		|| write_pattern_file(sSelfPath, size) != 0)
		return 1;
	sync();
	printf("cacherace1279 prep: wrote %s and %s, %lld MiB each; reboot now\n",
		sRacePath, sSelfPath, (long long)(size >> 20));
	return 0;
}


static void*
writer_thread(void* cookie)
{
	uint64_t state = (uintptr_t)cookie * 0x2545f4914f6cdd1dULL + 1;
	unsigned char* buffer = malloc(96 * PAGE + PAGE);
	long long writes = 0;
	while (!sStop) {
		size_t pages = 1 + next_random(&state) % 96;
		size_t length = pages * PAGE - next_random(&state) % PAGE;
		off_t offset = (off_t)(next_random(&state)
			% ((uint64_t)sFileSize / PAGE - 97)) * PAGE
			+ next_random(&state) % PAGE;
		fill_pattern(buffer, offset, length);
		if (pwrite(sFD, buffer, length, offset) != (ssize_t)length) {
			perror("writer pwrite");
			break;
		}
		writes++;
	}
	free(buffer);
	return (void*)(intptr_t)writes;
}


static void*
reader_thread(void* cookie)
{
	uint64_t state = (uintptr_t)cookie * 0x9e3779b97f4a7c15ULL + 7;
	unsigned char buffer[PAGE];
	long long reads = 0;
	while (!sStop) {
		off_t offset = (off_t)(next_random(&state)
			% ((uint64_t)sFileSize / PAGE)) * PAGE;
		if (pread(sFD, buffer, PAGE, offset) != PAGE) {
			perror("reader pread");
			break;
		}
		reads++;
	}
	return (void*)(intptr_t)reads;
}


static int
do_writers(int seconds, int writers, int readers)
{
	sFD = open(sRacePath, O_RDWR);
	if (sFD < 0) {
		perror(sRacePath);
		return 1;
	}
	struct stat st;
	fstat(sFD, &st);
	sFileSize = st.st_size;
	if (sFileSize < 1024 * 1024 || writers + readers > MAX_THREADS) {
		fprintf(stderr, "run prep first, or fewer threads\n");
		return 1;
	}

	pthread_t threads[MAX_THREADS];
	for (int i = 0; i < writers; i++)
		pthread_create(&threads[i], NULL, writer_thread, (void*)(intptr_t)i);
	for (int i = 0; i < readers; i++) {
		pthread_create(&threads[writers + i], NULL, reader_thread,
			(void*)(intptr_t)(100 + i));
	}
	sleep(seconds);
	sStop = 1;
	long long writes = 0, reads = 0;
	for (int i = 0; i < writers + readers; i++) {
		void* result;
		pthread_join(threads[i], &result);
		if (i < writers)
			writes += (intptr_t)result;
		else
			reads += (intptr_t)result;
	}

	long long bad = verify_pattern(sFD, sFileSize);
	close(sFD);
	printf("cacherace1279 writers: %s, %d s, %d writers (%lld writes), "
		"%d readers (%lld reads), %lld bad words\n", bad == 0 ? "PASS" : "FAIL",
		seconds, writers, writes, readers, reads, bad);
	return bad == 0 ? 0 : 1;
}


static int
do_self(off_t size)
{
	int fd = open(sSelfPath, O_RDWR);
	if (fd < 0) {
		perror(sSelfPath);
		return 1;
	}
	struct stat st;
	fstat(fd, &st);
	if (st.st_size < size) {
		fprintf(stderr, "run prep first\n");
		return 1;
	}
	unsigned char* map = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) {
		perror("mmap");
		return 1;
	}

	long long shortWrites = 0, failedWrites = 0;
	for (off_t offset = 0; offset < size; offset += CHUNK) {
		ssize_t written = pwrite(fd, map + offset, CHUNK, offset);
		if (written < 0)
			failedWrites++;
		else if (written != CHUNK)
			shortWrites++;
	}
	munmap(map, size);

	long long bad = verify_pattern(fd, size);
	close(fd);
	printf("cacherace1279 self: %s, %lld MiB, %lld failed and %lld short "
		"writes, %lld bad words\n", bad == 0 ? "PASS" : "FAIL",
		(long long)(size >> 20), failedWrites, shortWrites, bad);
	return bad == 0 ? 0 : 1;
}


static void
poison_free_ram(size_t size)
{
	/* in a child, so all of it is freed at once when it exits */
	pid_t child = fork();
	if (child == 0) {
		uint64_t* memory = malloc(size);
		if (memory != NULL) {
			for (size_t i = 0; i < size / 8; i++)
				memory[i] = RAM_POISON;
		}
		_exit(0);
	}
	waitpid(child, NULL, 0);
}


static int
unmapped_round(const char* path, off_t offset, size_t length,
	long long* _ramWords, long long* _diskWords)
{
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		perror(path);
		return -1;
	}
	void* source = mmap(NULL, length, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	munmap(source, length);

	poison_free_ram(length * 64);
	errno = 0;
	ssize_t written = pwrite(fd, source, length, offset);
	int error = errno;

	struct stat st;
	fstat(fd, &st);
	uint64_t* buffer = calloc(1, st.st_size + 8);
	ssize_t bytes = pread(fd, buffer, st.st_size, 0);
	long long ramWords = 0, diskWords = 0;
	for (ssize_t i = 0; i < bytes / 8; i++) {
		if (buffer[i] == RAM_POISON)
			ramWords++;
		else if (buffer[i] != 0)
			diskWords++;
	}
	free(buffer);
	close(fd);
	unlink(path);

	printf("  pwrite(unmapped, %zu, %lld) = %zd (%s); file size %lld; "
		"%lld RAM-poison words, %lld other non-zero words\n", length,
		(long long)offset, written, written < 0 ? strerror(error) : "ok",
		(long long)st.st_size, ramWords, diskWords);
	*_ramWords += ramWords;
	*_diskWords += diskWords;
	return written == (ssize_t)length ? 1 : 0;
}


static int
do_unmapped(const char* dir, size_t length)
{
	char path[512];
	long long ramWords = 0, diskWords = 0;
	int fullWrites = 0;
	snprintf(path, sizeof(path), "%s/unmapped0.dat", dir);
	fullWrites += unmapped_round(path, 0, length, &ramWords, &diskWords);
	snprintf(path, sizeof(path), "%s/unmapped100.dat", dir);
	fullWrites += unmapped_round(path, 100, length, &ramWords, &diskWords);

	/* a write from an unmapped buffer that reports full success stored
	   something that was never the caller's data */
	int pass = ramWords == 0 && fullWrites == 0;
	printf("cacherace1279 unmapped: %s, %zu KiB, %d writes reported full "
		"success, %lld RAM-poison words, %lld other non-zero words\n",
		pass ? "PASS" : "FAIL", length / 1024, fullWrites, ramWords,
		diskWords);
	return pass ? 0 : 1;
}


int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s prep <dir> <MiB> | writers <dir> <secs> "
			"<writers> <readers> | self <dir> <MiB> | unmapped <dir> <KiB>\n",
			argv[0]);
		return 2;
	}
	const char* mode = argv[1];
	const char* dir = argv[2];
	snprintf(sRacePath, sizeof(sRacePath), "%s/race.dat", dir);
	snprintf(sSelfPath, sizeof(sSelfPath), "%s/self.dat", dir);

	if (strcmp(mode, "prep") == 0 && argc >= 4)
		return do_prep((off_t)atoll(argv[3]) << 20);
	if (strcmp(mode, "writers") == 0 && argc >= 6)
		return do_writers(atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
	if (strcmp(mode, "self") == 0 && argc >= 4)
		return do_self((off_t)atoll(argv[3]) << 20);
	if (strcmp(mode, "unmapped") == 0 && argc >= 4)
		return do_unmapped(dir, (size_t)atoll(argv[3]) * 1024);

	fprintf(stderr, "bad arguments\n");
	return 2;
}
