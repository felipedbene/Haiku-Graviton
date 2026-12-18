/*
 * rmvnode1303 -- checks for the #1303 fix: a removed vnode loses its cached
 * pages when its LAST reference drops (vfs.cpp discard_removed_vnode_pages()),
 * and never while any reference -- an fd, a mapping, a private COW mapping --
 * is still held.
 *
 * Usage: rmvnode1303 MODE DIR [MIB=1024]
 *   openunlink  write MIB MiB, unlink with the fd open, write MIB MiB more,
 *               read all of it back through the fd and check it, close.
 *   mmapshared  write MIB MiB, mmap(MAP_SHARED), close the fd, unlink, write
 *               a new pattern through the mapping, check it, munmap.
 *   mmapprivate write MIB MiB, mmap(MAP_PRIVATE), close the fd, unlink, write
 *               half the pages through the mapping (COW), check both halves.
 *   pressure    ROUNDS=MIB rounds of: 64 small dirty files (64 KiB to 1 MiB)
 *               and a 256 MiB append written with no sync, then all of them
 *               unlinked while the next append starts. Every round must end
 *               within 120 s (a hang or a 5 s-per-wait-point stall fails it).
 *   closelat    write MIB MiB with no sync, unlink with the fd open, then time
 *               the close() that drops the last reference (with the fix it
 *               discards the pages inline). A second thread keeps appending
 *               1 MiB writes to another file meanwhile and reports its longest
 *               write() during the close, to show the page writer and the
 *               file system keep going. Reports only; fails on error.
 * Every byte is a function of (file seed, offset), so a page that was
 * discarded too early reads back as zeros or stale data and is reported.
 * Output: "PASS <mode> ..." or "FAIL <mode> ...". Exit status 0 pass, 1 fail.
 */

#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>


#define MIB (1024 * 1024)
#define CHUNK (1 * MIB)


static double
now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}


static void
fill(uint8_t* buf, size_t size, uint64_t seed, uint64_t offset)
{
	/* one 64-bit word per 8 bytes: (seed, absolute word index) mixed */
	for (size_t i = 0; i < size; i += 8) {
		uint64_t x = seed ^ ((offset + i) / 8) * 0x9e3779b97f4a7c15ULL;
		x ^= x >> 31;
		x *= 0xbf58476d1ce4e5b9ULL;
		x ^= x >> 29;
		memcpy(buf + i, &x, 8);
	}
}


static int
check(const uint8_t* got, size_t size, uint64_t seed, uint64_t offset,
	const char* what)
{
	static uint8_t want[CHUNK];
	for (size_t done = 0; done < size; done += CHUNK) {
		size_t n = size - done < CHUNK ? size - done : CHUNK;
		fill(want, n, seed, offset + done);
		if (memcmp(got + done, want, n) != 0) {
			size_t i = 0;
			while (got[done + i] == want[i])
				i++;
			printf("FAIL %s: mismatch at offset %llu\n", what,
				(unsigned long long)(offset + done + i));
			return 1;
		}
	}
	return 0;
}


static int
write_pattern(int fd, uint64_t seed, off_t start, size_t mib)
{
	static uint8_t buf[CHUNK];
	for (size_t i = 0; i < mib; i++) {
		off_t off = start + (off_t)i * CHUNK;
		fill(buf, CHUNK, seed, off);
		if (pwrite(fd, buf, CHUNK, off) != CHUNK) {
			printf("FAIL write at %lld: %s\n", (long long)off, strerror(errno));
			return 1;
		}
	}
	return 0;
}


static int
mode_openunlink(const char* dir, size_t mib)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s/openunlink1303.dat", dir);
	unlink(path);
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		printf("FAIL openunlink: open: %s\n", strerror(errno));
		return 1;
	}
	if (write_pattern(fd, 1303, 0, mib))
		return 1;
	if (unlink(path) != 0) {
		printf("FAIL openunlink: unlink: %s\n", strerror(errno));
		return 1;
	}
	/* the node is removed but referenced: it must keep everything */
	if (write_pattern(fd, 1303, (off_t)mib * CHUNK, mib))
		return 1;
	static uint8_t buf[CHUNK];
	for (size_t i = 0; i < 2 * mib; i++) {
		off_t off = (off_t)i * CHUNK;
		if (pread(fd, buf, CHUNK, off) != CHUNK) {
			printf("FAIL openunlink: read at %lld: %s\n", (long long)off,
				strerror(errno));
			return 1;
		}
		if (check(buf, CHUNK, 1303, off, "openunlink"))
			return 1;
	}
	close(fd);
	printf("PASS openunlink %zu MiB before and %zu MiB after the unlink\n",
		mib, mib);
	return 0;
}


static int
mode_mmap(const char* dir, size_t mib, int shared)
{
	const char* name = shared ? "mmapshared" : "mmapprivate";
	char path[1024];
	snprintf(path, sizeof(path), "%s/%s1303.dat", dir, name);
	unlink(path);
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		printf("FAIL %s: open: %s\n", name, strerror(errno));
		return 1;
	}
	if (write_pattern(fd, 7, 0, mib))
		return 1;
	size_t size = mib * CHUNK;
	uint8_t* map = mmap(NULL, size, PROT_READ | PROT_WRITE,
		shared ? MAP_SHARED : MAP_PRIVATE, fd, 0);
	if (map == MAP_FAILED) {
		printf("FAIL %s: mmap: %s\n", name, strerror(errno));
		return 1;
	}
	/* only the mapping references the node from here on */
	close(fd);
	if (unlink(path) != 0) {
		printf("FAIL %s: unlink: %s\n", name, strerror(errno));
		return 1;
	}
	if (check(map, size, 7, 0, name))
		return 1;
	static uint8_t buf[CHUNK];
	if (shared) {
		for (size_t off = 0; off < size; off += CHUNK) {
			fill(buf, CHUNK, 8, off);
			memcpy(map + off, buf, CHUNK);
		}
		if (check(map, size, 8, 0, name))
			return 1;
	} else {
		/* COW the first half; the second half still reads the file's
		   pages through the private mapping's source cache */
		for (size_t off = 0; off < size / 2; off += CHUNK) {
			fill(buf, CHUNK, 9, off);
			memcpy(map + off, buf, CHUNK);
		}
		if (check(map, size / 2, 9, 0, name)
			|| check(map + size / 2, size - size / 2, 7, size / 2, name))
			return 1;
	}
	munmap(map, size);
	printf("PASS %s %zu MiB, unlinked while only mapped\n", name, mib);
	return 0;
}


static int
mode_pressure(const char* dir, size_t rounds)
{
	char path[1024], prev[1024];
	prev[0] = '\0';
	double worst = 0;
	for (size_t r = 0; r < rounds; r++) {
		double start = now_s();
		snprintf(path, sizeof(path), "%s/press1303_append_%zu.dat", dir, r);
		/* create the next append first, as pwjournal1303 does */
		int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
		if (fd < 0) {
			printf("FAIL pressure: open: %s\n", strerror(errno));
			return 1;
		}
		for (int i = 0; i < 64; i++) {
			char small[1024];
			snprintf(small, sizeof(small), "%s/press1303_small_%d.dat", dir, i);
			unlink(small);
		}
		if (prev[0] != '\0')
			unlink(prev);
		if (write_pattern(fd, r, 0, 256))
			return 1;
		for (int i = 0; i < 64; i++) {
			char small[1024];
			snprintf(small, sizeof(small), "%s/press1303_small_%d.dat", dir, i);
			int sfd = open(small, O_RDWR | O_CREAT | O_TRUNC, 0644);
			if (sfd < 0) {
				printf("FAIL pressure: small open: %s\n", strerror(errno));
				return 1;
			}
			static uint8_t buf[CHUNK];
			size_t n = (size_t)(64 * 1024) << (i % 5);
			fill(buf, n, r * 100 + i, 0);
			if (write(sfd, buf, n) != (ssize_t)n) {
				printf("FAIL pressure: small write: %s\n", strerror(errno));
				return 1;
			}
			close(sfd);
		}
		close(fd);
		strcpy(prev, path);
		double took = now_s() - start;
		if (took > worst)
			worst = took;
		printf("round %zu %.2f s\n", r, took);
		fflush(stdout);
		if (took > 120) {
			printf("FAIL pressure: round %zu took %.1f s\n", r, took);
			return 1;
		}
	}
	unlink(prev);
	for (int i = 0; i < 64; i++) {
		char small[1024];
		snprintf(small, sizeof(small), "%s/press1303_small_%d.dat", dir, i);
		unlink(small);
	}
	printf("PASS pressure %zu rounds, worst %.2f s\n", rounds, worst);
	return 0;
}


static volatile int sCloseDone = 0;
static volatile int sCloseStarted = 0;
static double sWorstDuring = 0;
static double sWorstBefore = 0;
static long sWritesDuring = 0;


static void*
side_writer(void* _dir)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s/closelat1303_side.dat", (char*)_dir);
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return NULL;
	static uint8_t buf[CHUNK];
	fill(buf, CHUNK, 99, 0);
	off_t off = 0;
	while (!sCloseDone) {
		double t0 = now_s();
		if (pwrite(fd, buf, CHUNK, off) != CHUNK)
			break;
		double took = now_s() - t0;
		if (sCloseStarted) {
			sWritesDuring++;
			if (took > sWorstDuring)
				sWorstDuring = took;
		} else if (took > sWorstBefore)
			sWorstBefore = took;
		off += CHUNK;
		if (off >= (off_t)256 * MIB)
			off = 0;
	}
	close(fd);
	unlink(path);
	return NULL;
}


static int
mode_closelat(const char* dir, size_t mib)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s/closelat1303.dat", dir);
	unlink(path);
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		printf("FAIL closelat: open: %s\n", strerror(errno));
		return 1;
	}
	double w0 = now_s();
	if (write_pattern(fd, 5, 0, mib))
		return 1;
	double wrote = now_s() - w0;
	if (unlink(path) != 0) {
		printf("FAIL closelat: unlink: %s\n", strerror(errno));
		return 1;
	}
	pthread_t side;
	pthread_create(&side, NULL, side_writer, (void*)dir);
	sleep(2);
	sCloseStarted = 1;
	double c0 = now_s();
	close(fd);
	double closeTook = now_s() - c0;
	sCloseDone = 1;
	pthread_join(side, NULL);
	printf("PASS closelat %zu MiB written in %.2f s, close() %.3f s; side "
		"writer: %ld writes during the close, worst %.3f s (before %.3f s)\n",
		mib, wrote, closeTook, sWritesDuring, sWorstDuring, sWorstBefore);
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s openunlink|mmapshared|mmapprivate|pressure"
			" DIR [MIB]\n", argv[0]);
		return 1;
	}
	size_t mib = argc > 3 ? strtoul(argv[3], NULL, 10) : 1024;
	const char* mode = argv[1];
	if (strcmp(mode, "openunlink") == 0)
		return mode_openunlink(argv[2], mib);
	if (strcmp(mode, "mmapshared") == 0)
		return mode_mmap(argv[2], mib, 1);
	if (strcmp(mode, "mmapprivate") == 0)
		return mode_mmap(argv[2], mib, 0);
	if (strcmp(mode, "pressure") == 0)
		return mode_pressure(argv[2], mib);
	if (strcmp(mode, "closelat") == 0)
		return mode_closelat(argv[2], mib);
	fprintf(stderr, "unknown mode %s\n", mode);
	return 1;
}
