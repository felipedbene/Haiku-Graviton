/* udpsend HOST PORT MESSAGE [COUNT] -- send MESSAGE as COUNT UDP datagrams.
   Test helper for the #1205 StatsD acceptance: the canonical image has no
   nc, python3 or networking bash/gawk. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc < 4) { fprintf(stderr, "usage: udpsend HOST PORT MESSAGE [COUNT]\n"); return 2; }
	int count = argc > 4 ? atoi(argv[4]) : 1;
	struct sockaddr_in a; memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET; a.sin_port = htons(atoi(argv[2]));
	if (inet_pton(AF_INET, argv[1], &a.sin_addr) != 1) { fprintf(stderr, "bad host\n"); return 2; }
	int s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0) { perror("socket"); return 1; }
	int sent = 0;
	for (int i = 0; i < count; i++) {
		if (sendto(s, argv[3], strlen(argv[3]), 0, (struct sockaddr *)&a, sizeof(a)) < 0) perror("sendto");
		else sent++;
		usleep(10000);
	}
	printf("udpsend: sent %d/%d datagrams of %zu bytes to %s:%s\n", sent, count, strlen(argv[3]), argv[1], argv[2]);
	close(s);
	return sent == count ? 0 : 1;
}
