/* #1301: run a command as a non-root uid (the image has only root and sshd):
 * asuser1301 <uid> <cmd...>. Must be started as root. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int
main(int argc, char** argv)
{
	if (argc < 3)
		return 2;
	uid_t uid = atoi(argv[1]);
	if (setgid(uid) != 0 || setuid(uid) != 0) { perror("setuid"); return 1; }
	execvp(argv[2], argv + 2);
	perror("exec");
	return 127;
}
