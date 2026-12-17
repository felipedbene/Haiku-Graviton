/*
 * setsize1278 -- growing a file through write_stat() must never expose
 * another file's deleted blocks (issue 1278).
 *
 * Each round first writes a "poison" file whose every 8-byte word carries a
 * known non-zero pattern, syncs it and deletes it, so that the next
 * allocation is likely to reuse its blocks. A new, empty file is then grown
 * to <size> without writing any data, and read back in full. Every byte must
 * be zero.
 *
 * The file is grown one of three ways:
 *
 *   mode 0 (bfile): BFile::SetSize(), the libbe call the issue names.
 *   mode 1 (fd):    _kern_write_stat(fd, NULL, ...) with
 *                   B_STAT_SIZE | B_STAT_SIZE_INSECURE, straight to the
 *                   syscall, so the kernel's own mask check is tested even
 *                   with an old libbe.
 *   mode 2 (path):  _kern_write_stat(-1, path, ...) with the same mask, the
 *                   path branch of _user_write_stat().
 *
 * Mode 3 (shrink) checks SetSize() shrink and regrow instead: it writes
 * <size> bytes of a data pattern, calls SetSize(<size> / 4) and then
 * SetSize(<size>). The first quarter must still hold the pattern and the
 * rest must be zero.
 *
 * A clean run only shows the fix works when the same box, directory and
 * size leaked without it: if the allocator does not hand the poison blocks
 * back, a broken kernel reads zeros too. Run the trunk and mutation arms
 * next to the fixed one.
 *
 * On a trunk kernel every mode reads back stale data on BFS (ext2 and FAT
 * honour the flag too). With the fix, the VFS strips B_STAT_SIZE_INSECURE
 * from userland masks and BFile::SetSize() no longer passes it.
 *
 * Usage: setsize1278 [dir] [rounds] [size-MiB] [mode]
 *        (defaults: /boot/home/t 5 64 -1; mode -1 runs all four)
 * Build: g++ -O2 -Wall -o setsize1278 setsize1278.cpp -lbe
 * Exit:  0 iff no round read back a single unexpected word.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <File.h>
#include <NodeMonitor.h>
#include <fs_interface.h>


#define CHUNK (1024 * 1024)
#define POISON_MAGIC 0xb0150000a5a50000ULL
#define DATA_MAGIC 0x0da7a00000000001ULL
#define MAGIC_MASK (~0xffffULL)
#define MODE_COUNT 4


// libroot exports the syscall; its declaration is in a private header
// (headers/private/system/syscalls.h) that an installed system does not ship.
extern "C" status_t _kern_write_stat(int fd, const char* path,
	bool traverseLink, const struct stat* stat, size_t statSize,
	int statMask);


static const char* kModeNames[MODE_COUNT] = { "bfile", "fd", "path",
	"shrink" };


static uint64_t*
alloc_chunk()
{
	uint64_t* buffer = (uint64_t*)malloc(CHUNK);
	if (buffer == NULL)
		fprintf(stderr, "out of memory\n");
	return buffer;
}


static int
write_pattern(const char* path, off_t size, uint64_t magic)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", path, strerror(errno));
		return -1;
	}
	uint64_t* buffer = alloc_chunk();
	if (buffer == NULL) {
		close(fd);
		return -1;
	}
	int result = 0;
	for (off_t offset = 0; offset < size; offset += CHUNK) {
		for (size_t i = 0; i < CHUNK / 8; i++)
			buffer[i] = magic | (uint64_t)((offset / 8 + i) & 0xffff);
		if (pwrite(fd, buffer, CHUNK, offset) != CHUNK) {
			fprintf(stderr, "pwrite %s: %s\n", path, strerror(errno));
			result = -1;
			break;
		}
	}
	free(buffer);
	fsync(fd);
	close(fd);
	return result;
}


static int
write_poison(const char* path, off_t size)
{
	if (write_pattern(path, size, POISON_MAGIC) != 0)
		return -1;
	if (unlink(path) != 0) {
		fprintf(stderr, "unlink %s: %s\n", path, strerror(errno));
		return -1;
	}
	sync();
	return 0;
}


static status_t
set_size(const char* path, off_t size, uint32 openMode)
{
	BFile file(path, openMode);
	status_t status = file.InitCheck();
	if (status == B_OK)
		status = file.SetSize(size);
	return status;
}


static status_t
grow(const char* path, off_t size, int mode)
{
	if (mode == 0)
		return set_size(path, size, B_READ_WRITE | B_CREATE_FILE | B_ERASE_FILE);

	if (mode == 3) {
		if (write_pattern(path, size, DATA_MAGIC) != 0)
			return B_ERROR;
		status_t status = set_size(path, size / 4, B_READ_WRITE);
		if (status == B_OK)
			status = set_size(path, size, B_READ_WRITE);
		return status;
	}

	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return errno;

	struct stat st;
	memset(&st, 0, sizeof(st));
	st.st_size = size;
	status_t status;
	if (mode == 1) {
		status = _kern_write_stat(fd, NULL, false, &st, sizeof(st),
			B_STAT_SIZE | B_STAT_SIZE_INSECURE);
	} else {
		status = _kern_write_stat(-1, path, false, &st, sizeof(st),
			B_STAT_SIZE | B_STAT_SIZE_INSECURE);
	}
	close(fd);
	return status;
}


// Every word below dataEnd must be the DATA_MAGIC pattern, every word above
// it zero. Returns the number of words that are not, or -1 on error.
static int64_t
scan(const char* path, off_t size, off_t dataEnd, uint64_t* poisonWords)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", path, strerror(errno));
		return -1;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || st.st_size != size) {
		fprintf(stderr, "size is %lld, want %lld\n",
			(long long)st.st_size, (long long)size);
		close(fd);
		return -1;
	}
	uint64_t* buffer = alloc_chunk();
	if (buffer == NULL) {
		close(fd);
		return -1;
	}
	int64_t bad = 0;
	*poisonWords = 0;
	for (off_t offset = 0; offset < size; offset += CHUNK) {
		ssize_t bytes = pread(fd, buffer, CHUNK, offset);
		if (bytes <= 0) {
			fprintf(stderr, "pread at %lld: %s\n", (long long)offset,
				strerror(errno));
			bad = -1;
			break;
		}
		for (size_t i = 0; i < (size_t)bytes / 8; i++) {
			off_t wordOffset = offset + (off_t)i * 8;
			uint64_t expected = wordOffset < dataEnd
				? DATA_MAGIC | (uint64_t)((wordOffset / 8) & 0xffff) : 0;
			if (buffer[i] == expected)
				continue;
			bad++;
			if ((buffer[i] & MAGIC_MASK) == POISON_MAGIC)
				(*poisonWords)++;
		}
	}
	free(buffer);
	close(fd);
	return bad;
}


static int
run_mode(const char* dir, int rounds, off_t size, int mode)
{
	char path[512];
	char poisonPath[512];
	snprintf(path, sizeof(path), "%s/setsize1278.file", dir);
	snprintf(poisonPath, sizeof(poisonPath), "%s/setsize1278.poison", dir);

	int leakedRounds = 0;
	for (int round = 0; round < rounds; round++) {
		unlink(path);
		if (write_poison(poisonPath, size) != 0)
			return -1;

		status_t status = grow(path, size, mode);
		if (status != B_OK) {
			fprintf(stderr, "%s: grow to %lld failed: %s\n",
				kModeNames[mode], (long long)size, strerror(status));
			return -1;
		}

		uint64_t poisonWords;
		int64_t bad = scan(path, size, mode == 3 ? size / 4 : 0,
			&poisonWords);
		if (bad < 0)
			return -1;
		printf("%s round %d: %" PRId64 " bad words, %" PRIu64
			" poison (of %lld)\n", kModeNames[mode], round, bad,
			poisonWords, (long long)(size / 8));
		if (bad != 0)
			leakedRounds++;
		unlink(path);
	}
	printf("%s: %d/%d rounds leaked\n", kModeNames[mode], leakedRounds,
		rounds);
	return leakedRounds;
}


int
main(int argc, char** argv)
{
	const char* dir = argc > 1 ? argv[1] : "/boot/home/t";
	int rounds = argc > 2 ? atoi(argv[2]) : 5;
	off_t size = (off_t)(argc > 3 ? atoi(argv[3]) : 64) * 1024 * 1024;
	int mode = argc > 4 ? atoi(argv[4]) : -1;
	if (mode < -1 || mode >= MODE_COUNT || rounds <= 0 || size <= 0
		|| size % (4 * CHUNK) != 0) {
		fprintf(stderr, "usage: %s [dir] [rounds] [size-MiB, a multiple of 4]"
			" [mode -1..%d]\n", argv[0], MODE_COUNT - 1);
		return 2;
	}
	if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
		fprintf(stderr, "mkdir %s: %s\n", dir, strerror(errno));
		return 2;
	}

	int failed = 0;
	int first = mode < 0 ? 0 : mode;
	int last = mode < 0 ? MODE_COUNT - 1 : mode;
	for (int m = first; m <= last; m++) {
		if (run_mode(dir, rounds, size, m) != 0)
			failed = 1;
	}
	printf("RESULT: %s\n", failed ? "LEAK" : "clean");
	return failed;
}
