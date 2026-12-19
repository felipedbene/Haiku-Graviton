/*
 * netunload1288 -- SMOKE TEST for the network notifications syscall after the
 * #1288 fix. It does not reproduce #1288 and cannot tell trunk from the fix.
 *
 * #1288 (fixed by keeping the network stack loaded and the network/notifications
 * module B_KEEP_LOADED): on a KDEBUG kernel, closing the last socket in the
 * system unloaded the stack; the stack's uninit put network/notifications,
 * whose uninit waited in unregister_generic_syscall() under the module lock
 * for a start_watching_network() caller that was itself waiting for the
 * module lock in NetNotificationService::FirstAdded().
 *
 * Why this cannot reach that race on a booted box: the "network" service
 * keeps two listeners for the whole boot, launch_daemon's NetworkWatcher
 * (src/servers/launch/NetworkWatcher.cpp:47) and net_server's
 * AutoconfigLooper (src/servers/net/AutoconfigLooper.cpp:136). So the
 * listener list is never empty, and the adds and removes here never run
 * FirstAdded() or LastRemoved(). Daemons also keep sockets open, so the
 * stack never unloads. The per-boot signal that does tell trunk from the fix
 * is the count of full stack unloads in the boot console, which
 * hunt1288-nocap records ("unregister_domain(<ptr>, 9, unix)": >0 on trunk,
 * 0 with the fix).
 *
 * What it does check: one thread opens and closes a UDP socket in a loop
 * while <listeners> threads (default 4) add and remove a network
 * notification listener through the generic syscall start_watching_network()
 * uses (libnetapi notifications.cpp). With the fix the syscall must stay
 * registered and answer throughout, and nothing may stall.
 *
 * Usage: netunload1288 <secs> [<listeners>]
 *   Prints the round counters every second. "gone" counts listener rounds
 *   that found the syscall missing (the notifications module unloaded).
 *
 *   RESULT PASS   no thread stalled and the syscall never went missing
 *                 (exit 0).
 *   RESULT STALL  a thread made no progress for 20 s (exit 2). On a wedged
 *                 kernel only the printed lines survive, so send the output
 *                 to a file on disk or the console.
 *   RESULT GONE   the syscall went missing at least once (exit 3): the stack
 *                 and notifications module unloaded, which the fix forbids.
 *
 * Build (on the box): cc -O2 -Wall -Wextra -o netunload1288 netunload1288.c
 *   -lnetwork
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>

#ifdef __HAIKU__
#	include <OS.h>
/* Private ABI (headers/private/net/net_notifications.h,
 * headers/private/system/syscalls.h); kept local so the test builds against
 * the public headers on a box. */
extern status_t _kern_generic_syscall(const char* subsystem, uint32 function,
	void* buffer, size_t bufferSize);
#	define NET_NOTIFICATIONS_SYSCALLS "network/notifications"
#	define NET_NOTIFICATIONS_CONTROL_WATCHING 1
#	define SYSCALL_INFO 0x80000000UL	/* B_SYSCALL_INFO, generic_syscall_defs.h:11 */
struct net_notifications_control {
	uint32	flags;
	port_id	port;
	uint32	token;
};
#endif

#define MAX_LISTENERS 32
#define STALL_SECS 20

static volatile int sStop;
static volatile uint64_t sSocketRounds;
static volatile uint64_t sListenerRounds[MAX_LISTENERS];
static volatile uint64_t sGone;
static volatile uint64_t sErrors;


static void*
socket_thread(void* arg)
{
	(void)arg;
	while (!sStop) {
		int fd = socket(AF_INET, SOCK_DGRAM, 0);
		if (fd >= 0)
			close(fd);
		else
			__sync_fetch_and_add(&sErrors, 1);
		__sync_fetch_and_add(&sSocketRounds, 1);
	}
	return NULL;
}


#ifdef __HAIKU__
static void*
listener_thread(void* arg)
{
	int index = (int)(intptr_t)arg;
	int wasAvailable = 1;
	port_id port = create_port(16, "netunload1288");
	if (port < 0) {
		fprintf(stderr, "create_port: %s\n", strerror(port));
		return NULL;
	}

	while (!sStop) {
		uint32 version = 0;
		status_t status = _kern_generic_syscall(NET_NOTIFICATIONS_SYSCALLS,
			SYSCALL_INFO, &version, sizeof(version));
		if (status != B_OK) {
			if (wasAvailable)
				__sync_fetch_and_add(&sGone, 1);
			wasAvailable = 0;
		} else {
			struct net_notifications_control control;
			wasAvailable = 1;

			/* Add. The service's boot-long listeners (launch_daemon,
			 * net_server) keep the list non-empty, so this does not run
			 * FirstAdded(). */
			control.flags = 0x000f;	/* B_WATCH_NETWORK_INTERFACE_CHANGES */
			control.port = port;
			control.token = (uint32)index;
			_kern_generic_syscall(NET_NOTIFICATIONS_SYSCALLS,
				NET_NOTIFICATIONS_CONTROL_WATCHING, &control,
				sizeof(control));

			/* Remove: flags 0 drops it again (not LastRemoved(), as
			 * above). */
			control.flags = 0;
			_kern_generic_syscall(NET_NOTIFICATIONS_SYSCALLS,
				NET_NOTIFICATIONS_CONTROL_WATCHING, &control,
				sizeof(control));
		}
		sListenerRounds[index]++;
	}

	delete_port(port);
	return NULL;
}
#endif


int
main(int argc, char** argv)
{
#ifndef __HAIKU__
	(void)argc;
	(void)argv;
	(void)socket_thread;
	printf("SKIP: netunload1288 needs a DeBeOS kernel\n");
	return 0;
#else
	int secs, listeners, i;
	pthread_t socketThread, listenerThreads[MAX_LISTENERS];
	uint64_t last[MAX_LISTENERS + 1];
	int still[MAX_LISTENERS + 1];
	int stalled = -1;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <secs> [<listeners>]\n", argv[0]);
		return 1;
	}
	secs = atoi(argv[1]);
	listeners = argc > 2 ? atoi(argv[2]) : 4;
	if (secs <= 0 || listeners <= 0 || listeners > MAX_LISTENERS) {
		fprintf(stderr, "bad arguments\n");
		return 1;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	pthread_create(&socketThread, NULL, socket_thread, NULL);
	for (i = 0; i < listeners; i++) {
		pthread_create(&listenerThreads[i], NULL, listener_thread,
			(void*)(intptr_t)i);
	}

	memset(last, 0, sizeof(last));
	memset(still, 0, sizeof(still));
	for (int t = 1; t <= secs && stalled < 0; t++) {
		sleep(1);
		uint64_t now[MAX_LISTENERS + 1];
		now[0] = sSocketRounds;
		for (i = 0; i < listeners; i++)
			now[i + 1] = sListenerRounds[i];

		printf("t=%d sockets=%llu gone=%llu errors=%llu listeners=", t,
			(unsigned long long)now[0], (unsigned long long)sGone,
			(unsigned long long)sErrors);
		for (i = 0; i <= listeners; i++) {
			if (i > 0) {
				printf("%s%llu", i > 1 ? "," : "",
					(unsigned long long)now[i]);
			}
			if (now[i] == last[i]) {
				if (++still[i] >= STALL_SECS)
					stalled = i;
			} else
				still[i] = 0;
			last[i] = now[i];
		}
		printf("\n");
	}

	if (stalled >= 0) {
		printf("RESULT STALL: %s %d made no progress for %d s (gone=%llu)\n",
			stalled == 0 ? "socket thread" : "listener", stalled, STALL_SECS,
			(unsigned long long)sGone);
		fsync(1);
		_exit(2);
	}

	sStop = 1;
	pthread_join(socketThread, NULL);
	for (i = 0; i < listeners; i++)
		pthread_join(listenerThreads[i], NULL);

	if (sGone != 0) {
		printf("RESULT GONE: the notifications syscall went missing %llu "
			"times in %d s; the stack unloaded\n",
			(unsigned long long)sGone, secs);
		return 3;
	}
	printf("RESULT PASS: %d s, sockets=%llu, no stall, syscall always "
		"present\n", secs, (unsigned long long)sSocketRounds);
	return 0;
#endif
}
