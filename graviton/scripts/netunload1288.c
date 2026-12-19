/*
 * netunload1288 -- network stack unload vs. network notification listeners
 * (issue 1288).
 *
 * On a KDEBUG kernel without the #1288 fix, closing the last socket in the
 * system unloads the network stack. The stack's uninit puts the
 * network/notifications module; when that drops its last reference, the
 * module's uninit waits in unregister_generic_syscall() for every caller of
 * the "network/notifications" generic syscall to leave, while put_module()
 * holds the module lock. A start_watching_network() caller inside that
 * syscall adds the first listener, and NetNotificationService::FirstAdded()
 * calls get_module() under the service lock: it waits for the module lock.
 * Neither side moves, and everything that next needs the module lock, the
 * "network" service lock or the "teams" notification lock (every process
 * exit) piles up behind them. That is the boot hang in #1288.
 *
 * Usage: netunload1288 <secs> [<listeners>]
 *   One thread opens and closes a UDP socket in a loop, so whenever no other
 *   process holds a socket the stack loads and unloads over and over.
 *   <listeners> threads (default 4) each add and remove a network
 *   notification listener in a loop, through the same generic syscall
 *   launch_daemon uses (start_watching_network() in libnetapi), so each
 *   round runs FirstAdded() and LastRemoved().
 *
 *   Every second it prints the round counters. A thread whose counter does
 *   not move for 20 s is reported as STALL and the run ends with exit 2;
 *   on an affected kernel the box is wedged by then and only the printed
 *   lines survive, so run it with output to a file on disk or the console.
 *   "unloads" counts the times a listener found the syscall missing, i.e.
 *   saw the stack (and with it the notifications module) unloaded.
 *
 *   RESULT PASS     no stall, and unloads > 0: the race window was open.
 *   RESULT STALL    a thread stopped moving: the deadlock (exit 2).
 *   RESULT NOTREACHED  no stall and unloads == 0: the stack never unloaded
 *                   during the run. Expected with the fix, which keeps the
 *                   stack loaded; on an unfixed kernel it means another
 *                   process held a socket the whole time (net_server's
 *                   sockets are transient, but amazon-ssm-agent, remote_broker,
 *                   debeos-cloudwatch and others keep theirs open), so the
 *                   run proves nothing there (exit 3).
 *
 * Build (on the box): cc -O2 -Wall -Wextra -o netunload1288 netunload1288.c
 *   -lnetwork -lpthread   (-lpthread is a no-op on Haiku; -lnetwork for
 *   socket()).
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
#	define SYSCALL_INFO 0xffffffffUL	/* B_SYSCALL_INFO */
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
static volatile uint64_t sUnloads;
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
				__sync_fetch_and_add(&sUnloads, 1);
			wasAvailable = 0;
		} else {
			struct net_notifications_control control;
			wasAvailable = 1;

			/* Add: the list is empty, so this runs FirstAdded(). */
			control.flags = 0x000f;	/* B_WATCH_NETWORK_INTERFACE_CHANGES */
			control.port = port;
			control.token = (uint32)index;
			_kern_generic_syscall(NET_NOTIFICATIONS_SYSCALLS,
				NET_NOTIFICATIONS_CONTROL_WATCHING, &control,
				sizeof(control));

			/* Remove: flags 0 drops it again, LastRemoved(). */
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

		printf("t=%d sockets=%llu unloads=%llu errors=%llu listeners=", t,
			(unsigned long long)now[0], (unsigned long long)sUnloads,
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
		printf("RESULT STALL: %s %d made no progress for %d s "
			"(unloads=%llu); the #1288 deadlock\n",
			stalled == 0 ? "socket thread" : "listener", stalled,
			STALL_SECS, (unsigned long long)sUnloads);
		fsync(1);
		_exit(2);
	}

	sStop = 1;
	pthread_join(socketThread, NULL);
	for (i = 0; i < listeners; i++)
		pthread_join(listenerThreads[i], NULL);

	if (sUnloads == 0) {
		printf("RESULT NOTREACHED: the stack never unloaded in %d s "
			"(sockets=%llu); a fixed kernel keeps it loaded, an unfixed one "
			"had another socket open\n", secs,
			(unsigned long long)sSocketRounds);
		return 3;
	}
	printf("RESULT PASS: %d s, unloads=%llu, sockets=%llu, no stall\n", secs,
		(unsigned long long)sUnloads, (unsigned long long)sSocketRounds);
	return 0;
#endif
}
