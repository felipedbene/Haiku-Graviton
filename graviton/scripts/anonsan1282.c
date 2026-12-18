/*
 * anonsan1282 -- anonymous-memory sanity check and page counts for the
 * #1282 / #1287 acceptance runs. The #1282 fix changes how wired pages are
 * counted and freed; this checks that anonymous memory, which never takes
 * the orphan path, still comes and goes as before.
 *
 * Usage:
 *   anonsan1282 pages            print the system's page counts
 *   anonsan1282 anon [rounds]    each round: map 64 MiB of anonymous memory,
 *       fill and check it, mlock() and munlock() half of it, unmap it; then
 *       create a B_FULL_LOCK (wired) area of 16 MiB, fill and check it,
 *       delete it; then fork a child that writes to a copy-on-write copy of
 *       an anonymous mapping, and check the parent's copy is unchanged.
 *       FAIL if any check fails, or if the used page count is up by more
 *       than 2048 pages (8 MiB) at the end.
 *
 * Builds on Haiku: gcc -O2 -Wall -o anonsan1282 anonsan1282.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static void
counts(const char* label, uint64* usedOut)
{
	system_info info;
	get_system_info(&info);
	printf("pages %s: max %llu used %llu cached %llu free %llu"
		" (block cache %llu, ignored %llu)\n", label,
		(unsigned long long)info.max_pages,
		(unsigned long long)info.used_pages,
		(unsigned long long)info.cached_pages,
		(unsigned long long)(info.max_pages - info.used_pages
			- info.cached_pages),
		(unsigned long long)info.block_cache_pages,
		(unsigned long long)info.ignored_pages);
	if (usedOut != NULL)
		*usedOut = info.used_pages;
}


static int
check(unsigned char* p, size_t size, unsigned seed)
{
	for (size_t i = 0; i < size; i += 512) {
		if (p[i] != (unsigned char)(seed + i / 512)) {
			printf("FAIL: byte %zu is %u, expected %u\n", i, p[i],
				(unsigned char)(seed + i / 512));
			return 1;
		}
	}
	return 0;
}


static void
fill(unsigned char* p, size_t size, unsigned seed)
{
	for (size_t i = 0; i < size; i += 512)
		p[i] = (unsigned char)(seed + i / 512);
}


static int
round_once(int round)
{
	const size_t anonSize = 64 << 20;
	unsigned char* p = mmap(NULL, anonSize, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) {
		perror("FAIL: mmap");
		return 1;
	}
	fill(p, anonSize, round);
	if (mlock(p, anonSize / 2) != 0) {
		perror("FAIL: mlock");
		return 1;
	}
	if (check(p, anonSize, round))
		return 1;
	if (munlock(p, anonSize / 2) != 0) {
		perror("FAIL: munlock");
		return 1;
	}
	munmap(p, anonSize);

	const size_t wiredSize = 16 << 20;
	void* address;
	area_id area = create_area("anonsan1282 wired", &address,
		B_ANY_ADDRESS, wiredSize, B_FULL_LOCK, B_READ_AREA | B_WRITE_AREA);
	if (area < 0) {
		printf("FAIL: create_area: %s\n", strerror(area));
		return 1;
	}
	fill(address, wiredSize, round + 7);
	if (check(address, wiredSize, round + 7))
		return 1;
	delete_area(area);

	const size_t cowSize = 8 << 20;
	p = mmap(NULL, cowSize, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) {
		perror("FAIL: mmap cow");
		return 1;
	}
	fill(p, cowSize, round + 3);
	pid_t child = fork();
	if (child == 0) {
		fill(p, cowSize, round + 99);
		_exit(check(p, cowSize, round + 99));
	}
	int status;
	waitpid(child, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: child status %d\n", status);
		return 1;
	}
	if (check(p, cowSize, round + 3))
		return 1;
	munmap(p, cowSize);
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s pages|anon [rounds]\n", argv[0]);
		return 2;
	}
	if (strcmp(argv[1], "pages") == 0) {
		counts("now", NULL);
		return 0;
	}
	if (strcmp(argv[1], "anon") != 0) {
		fprintf(stderr, "unknown mode %s\n", argv[1]);
		return 2;
	}
	int rounds = argc > 2 ? atoi(argv[2]) : 20;
	uint64 before, after;
	counts("before", &before);
	for (int round = 1; round <= rounds; round++) {
		if (round_once(round))
			return 1;
		printf("round %d ok\n", round);
		fflush(stdout);
	}
	snooze(500000);
	counts("after", &after);
	long long delta = (long long)after - (long long)before;
	printf("used pages delta %lld\n", delta);
	if (delta > 2048) {
		printf("FAIL: used pages up by %lld\n", delta);
		return 1;
	}
	printf("anon: %d rounds ok\n", rounds);
	return 0;
}
