/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SYSTEM_ARM64_HYP_SYSCALLS_H
#define _SYSTEM_ARM64_HYP_SYSCALLS_H


#include <SupportDefs.h>


/*!	Userland ABI of the "arm64_hyp" generic syscall (arch_hyp.cpp).

	A read-only diagnostic conduit for the EL2 host state the hypervisor work
	(#1160) depends on, used by src/tests/system/kernel/arm64_hyp/. Every
	operation runs on every CPU and returns one record per CPU. Root only
	(B_PERMISSION_DENIED otherwise): the records carry kernel addresses.
*/

#define ARM64_HYP_SYSCALLS			"arm64_hyp"
#define ARM64_HYP_SYSCALL_VERSION	2

#define ARM64_HYP_MAX_CPUS			256


enum {
	// buffer -> arm64_hyp_user_state: system register read-back on every CPU.
	ARM64_HYP_SYSCALL_GET_STATE			= 0,

	// buffer -> arm64_hyp_user_selftest: installs the guest-exit vector table on
	// every CPU, takes a synchronous exception through it and through the host
	// table, and restores the host table. B_NOT_SUPPORTED below EL2.
	ARM64_HYP_SYSCALL_VECTOR_SELFTEST	= 1
};


typedef struct arm64_hyp_user_cpu_state {
	uint32	cpu;
	uint32	current_el;
	uint64	midr;
	uint64	tpidr_el1;
	uint64	tpidr_el2;			// 0 below EL2
	uint64	current_thread;		// what the kernel's accessor returns
	uint64	vbar;				// VBAR_EL2 at EL2, VBAR_EL1 at EL1
	uint64	host_vectors;		// address of the kernel's own table
	uint64	cnthctl_el2;		// 0 below EL2
	uint64	cntvoff_el2;		// 0 below EL2
	uint64	icc_sre_el2;		// 0 below EL2
	uint64	icc_sre_el1;
	uint64	cntkctl_el1;		// the guest's (CNTKCTL_EL12) at EL2
	uint32	tlbi_erratum;		// 1: the erratum 4118414 workaround is active
	uint32	reserved;
	uint64	ich_hcr_el2;		// 0 below EL2
} arm64_hyp_user_cpu_state;

typedef struct arm64_hyp_user_state {
	uint32	cpu_count;
	uint32	reserved;
	arm64_hyp_user_cpu_state cpus[ARM64_HYP_MAX_CPUS];
} arm64_hyp_user_state;


// Self-test steps, as bits of arm64_hyp_user_cpu_selftest::passed.
enum {
	ARM64_HYP_TEST_HOST_FAULT		= 1 << 0,	// fault through the host table
	ARM64_HYP_TEST_INSTALL			= 1 << 1,	// VBAR reads back the guest table
	ARM64_HYP_TEST_GUEST_BRK		= 1 << 2,	// BRK handled by the guest table
	ARM64_HYP_TEST_GUEST_FORWARD	= 1 << 3,	// fault forwarded to the host
	ARM64_HYP_TEST_RESTORE			= 1 << 4,	// VBAR reads back the host table
	ARM64_HYP_TEST_HOST_AGAIN		= 1 << 5,	// fault through the host table
	ARM64_HYP_TEST_ALL				= 0x3f
};

typedef struct arm64_hyp_user_cpu_selftest {
	uint32	cpu;
	uint32	passed;				// ARM64_HYP_TEST_* bits
	uint64	brk_esr;			// ESR the guest table handed back
	uint64	vbar_installed;
	uint64	vbar_restored;
	uint64	nanoseconds;		// the whole sequence, interrupts off
} arm64_hyp_user_cpu_selftest;

typedef struct arm64_hyp_user_selftest {
	uint32	cpu_count;
	uint32	reserved;
	uint64	guest_table;
	uint64	host_table;
	uint64	forwarded;			// guest-table forwards during the test; each
								// CPU's forward step adds exactly one

	arm64_hyp_user_cpu_selftest cpus[ARM64_HYP_MAX_CPUS];
} arm64_hyp_user_selftest;


#endif	/* _SYSTEM_ARM64_HYP_SYSCALLS_H */
