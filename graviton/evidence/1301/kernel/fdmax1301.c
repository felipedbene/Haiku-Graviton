/* #1301: open fds until EMFILE at the default limit; check that fd 1023 is
 * usable with select(). Prints limits, the count opened, the highest fd and
 * the errno of the first failure. Exit 0 on PASS. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <unistd.h>

int
main(void)
{
	struct rlimit rl;
	getrlimit(RLIMIT_NOFILE, &rl);
	printf("rlimit soft %lu hard %lu getdtablesize %d _SC_OPEN_MAX %ld FD_SETSIZE %d\n",
		(unsigned long)rl.rlim_cur, (unsigned long)rl.rlim_max, getdtablesize(),
		sysconf(_SC_OPEN_MAX), FD_SETSIZE);
	int fds[2];
	if (pipe(fds) != 0) { perror("pipe"); return 1; }
	int count = 2, highest = fds[1], err = 0, wfd = -1;
	for (;;) {
		int fd = open("/dev/null", O_RDONLY);
		if (fd < 0) { err = errno; break; }
		count++;
		if (fd > highest) highest = fd;
	}
	printf("opened up to fd %d (%d fds opened by the test, incl. its pipe), then: %s\n", highest, count,
		strerror(err));
	/* make fd 1023 the pipe's write end */
	if (highest >= 1023) {
		close(1023);
		wfd = dup2(fds[1], 1023);
	}
	int selok = 0;
	if (wfd == 1023) {
		fd_set w; FD_ZERO(&w); FD_SET(1023, &w);
		struct timeval tv = {1, 0};
		int n = select(1024, NULL, &w, NULL, &tv);
		selok = n == 1 && FD_ISSET(1023, &w);
		printf("select(1024) on fd 1023 (pipe write end): n=%d isset=%d\n", n,
			FD_ISSET(1023, &w) ? 1 : 0);
		if (write(1023, "x", 1) == 1) {
			char c; FD_ZERO(&w); FD_SET(fds[0], &w);
			n = select(fds[0] + 1, &w, NULL, NULL, &tv);
			printf("read side readable after write on 1023: n=%d\n", n);
			selok = selok && n == 1 && read(fds[0], &c, 1) == 1 && c == 'x';
		}
	}
	int pass = rl.rlim_cur == 1024 && highest == 1023 && err == EMFILE && selok;
	printf("%s\n", pass ? "FDMAX PASS" : "FDMAX FAIL");
	return pass ? 0 : 1;
}
