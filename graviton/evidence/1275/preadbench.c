/* preadbench -- cost of a cached pread() (issue 1275 A/B): N preads of
 * <size> bytes at random page-aligned offsets of a 64 MiB file whose pages
 * are all in the cache. Prints ns per call.
 * Build: gcc -O2 -Wall -o preadbench preadbench.c */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
int main(int argc, char** argv)
{
	const char* path = argc > 1 ? argv[1] : "/boot/home/t/preadbench.dat";
	long n = argc > 2 ? atol(argv[2]) : 1000000;
	size_t size = argc > 3 ? (size_t)atol(argv[3]) : 4096;
	const off_t fileSize = 64 << 20;
	static char buf[1 << 20];
	int fd = open(path, O_CREAT | O_RDWR, 0600);
	for (off_t o = 0; o < fileSize; o += sizeof(buf))
		pwrite(fd, buf, sizeof(buf), o);
	for (off_t o = 0; o < fileSize; o += sizeof(buf))
		pread(fd, buf, sizeof(buf), o);
	unsigned long long x = 88172645463325252ULL;
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (long i = 0; i < n; i++) {
		x ^= x << 13; x ^= x >> 7; x ^= x << 17;
		pread(fd, buf, size, (off_t)(x % (fileSize / 4096)) * 4096);
	}
	clock_gettime(CLOCK_MONOTONIC, &b);
	double ns = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / n;
	printf("preadbench: %ld x %zu-byte cached pread: %.0f ns/call\n", n, size, ns);
	close(fd);
	unlink(path);
	return 0;
}
