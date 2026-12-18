/*
 * abortgrow1275 -- a write that grows a file and then fails must leave nothing
 * of the grow behind (issue 1275, PR C).
 *
 * BFS raises the file's size, its file cache's size and its file map's size
 * together when a write grows the file (Inode::SetFileSize()). If the write
 * then fails, the transaction is aborted: the inode and the block bitmap go
 * back to what they were, but on a kernel without the fix the file cache and
 * the file map keep the grown size. The zero-fill's dirty pages then stay in
 * the cache, and the page writer stores them, through the stale file map, in
 * blocks that are free again -- and that another file may own by then.
 *
 * The write fails here because its source buffer is not mapped: BFS grows the
 * file to <offset> + 64 KiB, zero-fills [0, <offset>), and only then copies the
 * data, which fails with EFAULT and aborts the transaction (with the #1281
 * file cache, which reports the failed copy; before it, the write claimed
 * full success).
 *
 * With the fix, two things undo the grow on this path: the failed write
 * shrinks the file back itself (Inode::_WriteGrowing()), and the aborted
 * transaction resets the cache and map sizes (Inode::TransactionDone()).
 * Either one alone is enough here, so this test catches only a kernel that
 * has neither: a mutation that removes just one of them passes, and only the
 * double mutation must fail.
 *
 * Modes:
 *   run <dir> <MiB>   Fails the write on <dir>/abort-a.dat at <MiB> MiB, and
 *                     checks right away that nothing of the grow is visible:
 *                     the size is 0, a read() returns nothing, and touching
 *                     the first page of a <MiB> MiB mapping of the file kills
 *                     the toucher (a forked child). Then writes <MiB> MiB of
 *                     a pattern to <dir>/abort-b.dat, likely onto the blocks
 *                     the grow had and gave back, and syncs, which lets the
 *                     page writer store abort-a.dat's stale pages. Exit 0 iff
 *                     the immediate checks pass.
 *   check <dir> <MiB> After a reboot (so that abort-b.dat comes from the
 *                     disk, not the cache): every word of abort-b.dat must
 *                     still be the pattern. Exit 0 iff it is.
 *
 * Build: cc -O2 -Wall -o abortgrow1275 abortgrow1275.c
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define WRITE_SIZE (64 * 1024)
#define CHUNK (1024 * 1024)


static uint64_t
pattern_word(uint64_t offset)
{
	return 0xab0a7d0000000001ULL ^ (offset << 8);
}


static int
do_run(const char* dir, off_t size)
{
	char pathA[512], pathB[512];
	snprintf(pathA, sizeof(pathA), "%s/abort-a.dat", dir);
	snprintf(pathB, sizeof(pathB), "%s/abort-b.dat", dir);
	unlink(pathA);
	unlink(pathB);
	sync();

	int fd = open(pathA, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		perror(pathA);
		return 2;
	}
	void* source = mmap(NULL, WRITE_SIZE, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	munmap(source, WRITE_SIZE);

	errno = 0;
	ssize_t written = pwrite(fd, source, WRITE_SIZE, size);
	int error = errno;
	int bad = 0;

	struct stat st;
	fstat(fd, &st);
	printf("pwrite(unmapped, %d, %lld) = %zd (%s); size %lld\n", WRITE_SIZE,
		(long long)size, written, written < 0 ? strerror(error) : "ok",
		(long long)st.st_size);
	if (written >= 0) {
		printf("INCONCLUSIVE: the write did not fail, so nothing was "
			"aborted\n");
		return 3;
	}
	if (st.st_size != 0) {
		printf("BAD: the failed write left the file at %lld bytes\n",
			(long long)st.st_size);
		bad = 1;
	}

	char* buffer = malloc(CHUNK);
	ssize_t bytes = pread(fd, buffer, CHUNK, 0);
	printf("pread(0, 1 MiB) = %zd\n", bytes);
	if (bytes != 0) {
		printf("BAD: read() of the empty file returned %zd bytes\n", bytes);
		bad = 1;
	}

	// A mapping beyond the end of the file faults; the file cache's size is
	// what the fault checks (VMVnodeCache::StoreHasPage()).
	pid_t child = fork();
	if (child == 0) {
		volatile char* map = mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED,
			fd, 0);
		if (map == MAP_FAILED)
			_exit(2);
		char c = map[0];
		(void)c;
		_exit(0);
	}
	int childStatus = 0;
	waitpid(child, &childStatus, 0);
	if (WIFEXITED(childStatus) && WEXITSTATUS(childStatus) == 0) {
		printf("BAD: a mapping of the empty file read its first page; the "
			"file cache kept the aborted size\n");
		bad = 1;
	} else if (WIFSIGNALED(childStatus)) {
		printf("mapped read of the empty file: killed by signal %d, as it "
			"must be\n", WTERMSIG(childStatus));
	} else {
		printf("mapped read of the empty file: child exit %d\n",
			WEXITSTATUS(childStatus));
	}
	close(fd);

	// Now let another file take the blocks, and let the page writer run.
	int fdB = open(pathB, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fdB < 0) {
		perror(pathB);
		return 2;
	}
	uint64_t* words = (uint64_t*)buffer;
	for (off_t offset = 0; offset < size; offset += CHUNK) {
		for (size_t i = 0; i < CHUNK / 8; i++)
			words[i] = pattern_word((uint64_t)offset + i * 8);
		if (pwrite(fdB, buffer, CHUNK, offset) != CHUNK) {
			perror("pwrite b");
			return 2;
		}
	}
	fsync(fdB);
	close(fdB);
	sync();
	sleep(5);
	sync();
	free(buffer);

	printf("abortgrow1275 run: %s; reboot, then run 'check' for %s\n",
		bad ? "FAIL" : "PASS", pathB);
	return bad;
}


static int
do_check(const char* dir, off_t size)
{
	char pathB[512];
	snprintf(pathB, sizeof(pathB), "%s/abort-b.dat", dir);
	int fd = open(pathB, O_RDONLY);
	if (fd < 0) {
		perror(pathB);
		return 2;
	}
	uint64_t* words = malloc(CHUNK);
	long long badWords = 0, zeroWords = 0;
	off_t firstBad = -1;
	for (off_t offset = 0; offset < size; offset += CHUNK) {
		if (pread(fd, words, CHUNK, offset) != CHUNK) {
			perror("pread");
			return 2;
		}
		for (size_t i = 0; i < CHUNK / 8; i++) {
			uint64_t want = pattern_word((uint64_t)offset + i * 8);
			if (words[i] == want)
				continue;
			badWords++;
			if (words[i] == 0)
				zeroWords++;
			if (firstBad < 0)
				firstBad = offset + (off_t)i * 8;
		}
	}
	close(fd);
	free(words);
	printf("abortgrow1275 check: %s, %lld bad words (%lld zero) in %lld "
		"MiB, first at %lld\n", badWords == 0 ? "PASS" : "FAIL", badWords,
		zeroWords, (long long)(size >> 20), (long long)firstBad);
	return badWords == 0 ? 0 : 1;
}


int
main(int argc, char** argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: abortgrow1275 run|check <dir> <MiB>\n");
		return 2;
	}
	off_t size = (off_t)atoll(argv[3]) * 1024 * 1024;
	if (size < CHUNK) {
		fprintf(stderr, "bad size\n");
		return 2;
	}
	if (strcmp(argv[1], "run") == 0)
		return do_run(argv[2], size);
	if (strcmp(argv[1], "check") == 0)
		return do_check(argv[2], size);
	fprintf(stderr, "unknown mode %s\n", argv[1]);
	return 2;
}
