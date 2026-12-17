/*
 * wdog1282 -- deadlock watchdog for the #1282 / #1287 acceptance runs.
 *
 * Usage: wdog1282 <seconds> <tag> <command> [args...]
 *
 * Runs the command with its stdout and stderr through a pipe and copies
 * that output to our stdout. If the command prints nothing for <seconds>,
 * the test is taken to be deadlocked: the watchdog enters the kernel
 * debugger at once, with the command's team and thread ids in the message,
 *   _kern_kernel_debugger("1282 watchdog <tag>: ... threads <id>...")
 * (root only), so the threads' stacks can be read over the serial console
 * ("bt <thread>"). The watchdog's exit status is the command's.
 *
 * Builds on Haiku: gcc -O2 -Wall -o wdog1282 wdog1282.c
 */

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <OS.h>

extern status_t _kern_kernel_debugger(const char* message);

static volatile time_t sLastOutput;
static volatile int sDone;


static void*
reader(void* arg)
{
	int fd = (int)(intptr_t)arg;
	char buffer[4096];
	for (;;) {
		ssize_t n = read(fd, buffer, sizeof(buffer));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		sLastOutput = time(NULL);
		fwrite(buffer, 1, n, stdout);
		fflush(stdout);
	}
	return NULL;
}


int
main(int argc, char** argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: %s <seconds> <tag> <command> [args...]\n",
			argv[0]);
		return 2;
	}
	int seconds = atoi(argv[1]);
	const char* tag = argv[2];

	int fds[2];
	if (pipe(fds) != 0) {
		perror("pipe");
		return 2;
	}
	pid_t child = fork();
	if (child < 0) {
		perror("fork");
		return 2;
	}
	if (child == 0) {
		dup2(fds[1], 1);
		dup2(fds[1], 2);
		close(fds[0]);
		close(fds[1]);
		execv(argv[3], argv + 3);
		perror("execv");
		_exit(127);
	}
	close(fds[1]);

	sLastOutput = time(NULL);
	pthread_t thread;
	pthread_create(&thread, NULL, reader, (void*)(intptr_t)fds[0]);

	int status = 0;
	int fired = 0;
	for (;;) {
		pid_t r = waitpid(child, &status, WNOHANG);
		if (r == child)
			break;
		if (!fired && time(NULL) - sLastOutput >= seconds) {
			fired = 1;
			char message[1024];
			int length = snprintf(message, sizeof(message),
				"1282 watchdog %s: no output for %d s, team %d, threads",
				tag, seconds, (int)child);
			thread_info info;
			int32 cookie = 0;
			while (get_next_thread_info(child, &cookie, &info) == B_OK
				&& length < (int)sizeof(message) - 16) {
				length += snprintf(message + length, sizeof(message) - length,
					" %d", (int)info.thread);
			}
			/* Into KDL first, before touching stdout or the disk: in a file
			 * system deadlock, a write to the output file or a sync() never
			 * returns. */
			_kern_kernel_debugger(message);
			printf("WDOG-FIRED %s\nWDOG-RESUMED\n", message);
			fflush(stdout);
		}
		usleep(200000);
	}
	pthread_join(thread, NULL);
	if (WIFEXITED(status)) {
		printf("WDOG-EXIT %d\n", WEXITSTATUS(status));
		return WEXITSTATUS(status);
	}
	printf("WDOG-SIGNAL %d\n", WIFSIGNALED(status) ? WTERMSIG(status) : -1);
	return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}
