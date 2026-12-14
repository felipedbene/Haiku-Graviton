/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	arm64_hyp_bench -- syscall and context-switch cost, for the before/after
	comparison #1162 asks for (the thread pointer accessor sits on both paths).

	usage: arm64_hyp_bench [-r reps] [-n iterations]

	syscall   is_computer_on() in a loop: a minimal syscall round trip.
	pingpong  two threads hand a semaphore back and forth (as ctxsw988), every
	          round trip is two blocking context switches; run once unpinned
	          and once with both threads pinned to CPU 0, so the switch is a
	          direct thread -> thread one.
	Each is repeated <reps> times; prints every run and the median.
*/


#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <syscalls.h>


static sem_id sPing, sPong;
static int32 sRounds;


static double
syscall_ns(int32 iterations)
{
	bigtime_t start = system_time();
	for (int32 i = 0; i < iterations; i++)
		is_computer_on();
	return (double)(system_time() - start) * 1000.0 / iterations;
}


static void
pin(thread_id thread, int cpu)
{
	// A bitmap of uint32 words, oversized as pmustat's pin_to_cpu() explains.
	uint32 mask[32] = { 0 };
	mask[cpu / 32] = 1u << (cpu % 32);
	_kern_set_thread_affinity(thread, mask, sizeof(mask));
}


static status_t
pong_thread(void* pinned)
{
	if (pinned != NULL)
		pin(find_thread(NULL), 0);
	for (int32 i = 0; i < sRounds; i++) {
		acquire_sem(sPing);
		release_sem(sPong);
	}
	return B_OK;
}


static double
pingpong_ns(int pinned)
{
	sPing = create_sem(0, "ping");
	sPong = create_sem(0, "pong");
	if (pinned)
		pin(find_thread(NULL), 0);
	thread_id t = spawn_thread(pong_thread, "pong", B_NORMAL_PRIORITY,
		pinned ? (void*)1 : NULL);
	resume_thread(t);
	snooze(10000);
	bigtime_t start = system_time();
	for (int32 i = 0; i < sRounds; i++) {
		release_sem(sPing);
		acquire_sem(sPong);
	}
	bigtime_t elapsed = system_time() - start;
	status_t r;
	wait_for_thread(t, &r);
	delete_sem(sPing);
	delete_sem(sPong);
	if (pinned) {
		uint32 all[32];
		for (int i = 0; i < 32; i++)
			all[i] = ~0u;
		_kern_set_thread_affinity(find_thread(NULL), all, sizeof(all));
	}
	return (double)elapsed * 1000.0 / sRounds;
}


static int
compare(const void* a, const void* b)
{
	double x = *(const double*)a, y = *(const double*)b;
	return x < y ? -1 : x > y;
}


int
main(int argc, char** argv)
{
	int reps = 9;
	int32 iterations = 2000000;
	sRounds = 200000;
	int opt;
	while ((opt = getopt(argc, argv, "r:n:")) != -1) {
		if (opt == 'r')
			reps = atoi(optarg);
		else if (opt == 'n')
			sRounds = atoi(optarg);
	}
	if (reps < 1 || reps > 64)
		return 2;

	double sc[64], pp[64], pc[64];
	for (int i = 0; i < reps; i++) {
		sc[i] = syscall_ns(iterations);
		pp[i] = pingpong_ns(0);
		pc[i] = pingpong_ns(1);
		printf("run %d: syscall %.1f ns, pingpong %.0f ns/round trip, "
			"pingpong cpu0 %.0f ns/round trip\n", i + 1, sc[i], pp[i], pc[i]);
	}
	qsort(sc, reps, sizeof(double), compare);
	qsort(pp, reps, sizeof(double), compare);
	qsort(pc, reps, sizeof(double), compare);
	printf("median: syscall %.1f ns, pingpong %.0f ns/round trip, "
		"pingpong cpu0 %.0f ns/round trip\n", sc[reps / 2], pp[reps / 2],
		pc[reps / 2]);
	return 0;
}
