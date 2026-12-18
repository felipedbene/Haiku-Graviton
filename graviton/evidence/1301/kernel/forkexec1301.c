/* #1301: time N fork+exec of /bin/true (vfs_exec_io_context walks every fd
 * slot, so a 4x larger default table costs here). */
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int
main(int argc, char** argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 10000;
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (int i = 0; i < n; i++) {
		pid_t p = fork();
		if (p == 0) { execl("/bin/true", "true", (char*)NULL); _exit(127); }
		int st; waitpid(p, &st, 0);
		if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) { printf("child failed\n"); return 1; }
	}
	clock_gettime(CLOCK_MONOTONIC, &b);
	double s = (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9;
	printf("forkexec n=%d total %.3f s per %.1f us\n", n, s, s * 1e6 / n);
	return 0;
}
