/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	EL2 host plumbing for a future hypervisor (#1160, #1162): the guest-exit
	vector table swap, and a read-only diagnostic conduit ("arm64_hyp" generic
	syscall) that reports the EL2 state on every CPU and runs the vector-table
	self-test.
*/


#include <arch/arm64/arch_hyp.h>

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <AutoDeleter.h>
#include <KernelExport.h>

#include <arch/arm64/arch_errata.h>
#include <arch/cpu.h>
#include <arm64_hyp_syscalls.h>
#include <generic_syscall.h>
#include <interrupts.h>
#include <kernel.h>
#include <smp.h>
#include <thread.h>
#include <util/AutoLock.h>
#include <vm/vm.h>
#include <vm/VMAddressSpace.h>


extern "C" void _exception_vectors(void);

extern "C" uint64 arm64_hyp_selftest_brk(void);
extern "C" bool arm64_hyp_selftest_fault(addr_t* faultHandler, addr_t address);


// Bumped by the guest-exit table for every exception it forwards to the host
// table (arch_hyp_vectors.S). Only the self-test looks at it.
// Hidden, so the assembly can reach it with ADRP in the -shared kernel image.
extern "C" {
uint64 gArm64GuestVectorsForwarded __attribute__((visibility("hidden"))) = 0;
}


bool
arm64_hyp_is_el2_host(void)
{
	return (READ_SPECIALREG(CurrentEL) >> 2) == 2;
}


addr_t
arm64_hyp_install_vectors(addr_t table)
{
	if (!arm64_hyp_is_el2_host())
		return 0;

	ASSERT(!are_interrupts_enabled());

	addr_t previous = READ_SPECIALREG(VBAR_EL2);
	WRITE_SPECIALREG(VBAR_EL2, table);
	asm volatile("isb" : : : "memory");
	return previous;
}


void
arm64_hyp_restore_vectors(addr_t previous)
{
	if (previous == 0)
		return;

	WRITE_SPECIALREG(VBAR_EL2, previous);
	asm volatile("isb" : : : "memory");
}


void
arm64_hyp_init_percpu(void)
{
	if (!arm64_hyp_is_el2_host())
		return;

	// The same values the boot loader sets (arm64_vhe_host_el2_setup() in
	// arch_start.cpp, where the reasoning is), asserted here so that the
	// kernel does not depend on the loader's version for them. Only the guest
	// bits of CNTHCTL_EL2: its EL0 bits are the timer code's (arch_timer.cpp).
	WRITE_SPECIALREG(CNTHCTL_EL2,
		READ_SPECIALREG(CNTHCTL_EL2) | ARM64_VHE_GUEST_CNTHCTL);
	WRITE_SPECIALREG(CNTVOFF_EL2, 0);
	if (ID_AA64PFR0_GIC(READ_SPECIALREG(ID_AA64PFR0_EL1))
			!= ID_AA64PFR0_GIC_CPUIF_NONE) {
		WRITE_SPECIALREG(ICC_SRE_EL2, READ_SPECIALREG(ICC_SRE_EL2)
			| ICC_SRE_EL2_SRE | ICC_SRE_EL2_EN);
		asm volatile("isb" : : : "memory");
		// As Linux's __init_el2_gicv3: only if SRE stuck (the system register
		// interface is really in use) is the virtual CPU interface reset, so a
		// firmware-left ICH_HCR_EL2.En cannot surprise the vGIC work.
		if ((READ_SPECIALREG(ICC_SRE_EL2) & ICC_SRE_EL2_SRE) != 0)
			WRITE_SPECIALREG(ICH_HCR_EL2, 0);
	}
	asm volatile("isb" : : : "memory");
}


//	#pragma mark - diagnostic conduit


static void
read_cpu_state(void* _state, int cpu)
{
	arm64_hyp_user_cpu_state* state
		= &((arm64_hyp_user_state*)_state)->cpus[cpu];
	bool el2 = arm64_hyp_is_el2_host();

	state->cpu = cpu;
	state->current_el = READ_SPECIALREG(CurrentEL) >> 2;
	state->midr = READ_SPECIALREG(MIDR_EL1);
	state->tpidr_el1 = READ_SPECIALREG(TPIDR_EL1);
	state->current_thread = (addr_t)thread_get_current_thread();
	state->host_vectors = (addr_t)_exception_vectors;
	state->tlbi_erratum = gArm64RepeatTLBISync ? 1 : 0;
	bool gicSysregs = ID_AA64PFR0_GIC(READ_SPECIALREG(ID_AA64PFR0_EL1))
		!= ID_AA64PFR0_GIC_CPUIF_NONE;
	if (gicSysregs)
		state->icc_sre_el1 = READ_SPECIALREG(ICC_SRE_EL1);
	if (el2) {
		state->tpidr_el2 = READ_SPECIALREG(TPIDR_EL2);
		state->vbar = READ_SPECIALREG(VBAR_EL2);
		state->cnthctl_el2 = READ_SPECIALREG(CNTHCTL_EL2);
		state->cntvoff_el2 = READ_SPECIALREG(CNTVOFF_EL2);
		if (gicSysregs) {
			state->icc_sre_el2 = READ_SPECIALREG(ICC_SRE_EL2);
			state->ich_hcr_el2 = READ_SPECIALREG(ICH_HCR_EL2);
		}
		// The guest's own CNTKCTL_EL1, through its E2H alias.
		state->cntkctl_el1 = READ_SPECIALREG(CNTKCTL_EL12);
	} else {
		state->vbar = READ_SPECIALREG(VBAR_EL1);
		state->cntkctl_el1 = READ_SPECIALREG(CNTKCTL_EL1);
	}
}


static void* sSelftestFaultPage = NULL;


static void
run_vector_selftest(void* _result, int cpu)
{
	arm64_hyp_user_cpu_selftest* result
		= &((arm64_hyp_user_selftest*)_result)->cpus[cpu];
	result->cpu = cpu;

	// call_all_cpus_sync() runs this with interrupts disabled, possibly on top
	// of a thread that is itself inside user_memcpy(), so its fault handler is
	// put back afterwards.
	Thread* thread = thread_get_current_thread();
	addr_t* faultHandler = (addr_t*)&thread->fault_handler;
	addr_t savedFaultHandler = *faultHandler;
	bigtime_t start = system_time();

	// A reserved, never mapped kernel page, translated through TTBR1: it always
	// takes a translation fault, independent of whatever TTBR0 this CPU has.
	// Address 0 goes through TTBR0, and a kernel thread's TTBR0 has not always
	// been a clean empty table: before #1168 sEmptyTable was not zeroed
	// (#1167), and a QEMU run took an unrecoverable synchronous external abort
	// there.
	addr_t faultAddress = (addr_t)sSelftestFaultPage;
	if (arm64_hyp_selftest_fault(faultHandler, faultAddress))
		result->passed |= ARM64_HYP_TEST_HOST_FAULT;

	addr_t host = arm64_hyp_install_vectors((addr_t)_arm64_guest_exit_vectors);
	result->vbar_installed = READ_SPECIALREG(VBAR_EL2);
	if (result->vbar_installed == (addr_t)_arm64_guest_exit_vectors)
		result->passed |= ARM64_HYP_TEST_INSTALL;

	// The host table has no handler for this BRK (it would enter KDL), so
	// coming back with the ESR proves the guest-exit table took it.
	result->brk_esr = arm64_hyp_selftest_brk();
	if ((result->brk_esr >> 26 & 0x3f) == 0x3c
		&& (result->brk_esr & 0xffff) == ARM64_HYP_SELFTEST_BRK) {
		result->passed |= ARM64_HYP_TEST_GUEST_BRK;
	}

	uint64 forwardedBefore = __atomic_load_n(&gArm64GuestVectorsForwarded,
		__ATOMIC_RELAXED);
	if (arm64_hyp_selftest_fault(faultHandler, faultAddress)
		&& __atomic_load_n(&gArm64GuestVectorsForwarded, __ATOMIC_RELAXED)
			> forwardedBefore) {
		result->passed |= ARM64_HYP_TEST_GUEST_FORWARD;
	}

	arm64_hyp_restore_vectors(host);
	result->vbar_restored = READ_SPECIALREG(VBAR_EL2);
	if (result->vbar_restored == (addr_t)_exception_vectors)
		result->passed |= ARM64_HYP_TEST_RESTORE;

	if (arm64_hyp_selftest_fault(faultHandler, faultAddress))
		result->passed |= ARM64_HYP_TEST_HOST_AGAIN;

	result->nanoseconds = (system_time() - start) * 1000;
	*faultHandler = savedFaultHandler;
}


static status_t
hyp_generic_syscall(const char* subsystem, uint32 function, void* buffer,
	size_t bufferSize)
{
	// Root only. GET_STATE hands out kernel addresses (Thread pointers, TPIDR
	// values, vector tables) that the check tool compares against each other,
	// and VECTOR_SELFTEST stops every CPU with interrupts disabled; neither is
	// for unprivileged processes.
	if (geteuid() != 0)
		return B_PERMISSION_DENIED;

	if (buffer == NULL || !IS_USER_ADDRESS(buffer))
		return B_BAD_VALUE;

	int32 cpuCount = smp_get_num_cpus();
	if (cpuCount > ARM64_HYP_MAX_CPUS)
		return B_BUFFER_OVERFLOW;

	switch (function) {
		case ARM64_HYP_SYSCALL_GET_STATE:
		{
			if (bufferSize < sizeof(arm64_hyp_user_state))
				return B_BAD_VALUE;

			arm64_hyp_user_state* state
				= (arm64_hyp_user_state*)calloc(1, sizeof(*state));
			if (state == NULL)
				return B_NO_MEMORY;
			MemoryDeleter deleter(state);

			state->cpu_count = cpuCount;
			call_all_cpus_sync(&read_cpu_state, state);
			return user_memcpy(buffer, state, sizeof(*state));
		}

		case ARM64_HYP_SYSCALL_VECTOR_SELFTEST:
		{
			if (bufferSize < sizeof(arm64_hyp_user_selftest))
				return B_BAD_VALUE;
			if (!arm64_hyp_is_el2_host())
				return B_NOT_SUPPORTED;
			if (sSelftestFaultPage == NULL)
				return B_NO_MEMORY;

			arm64_hyp_user_selftest* result
				= (arm64_hyp_user_selftest*)calloc(1, sizeof(*result));
			if (result == NULL)
				return B_NO_MEMORY;
			MemoryDeleter deleter(result);

			// One test at a time, so the forward count is this run's alone.
			static mutex sLock = MUTEX_INITIALIZER("arm64 hyp selftest");
			MutexLocker locker(sLock);

			result->cpu_count = cpuCount;
			result->guest_table = (addr_t)_arm64_guest_exit_vectors;
			result->host_table = (addr_t)_exception_vectors;
			uint64 forwardedBefore = __atomic_load_n(
				&gArm64GuestVectorsForwarded, __ATOMIC_RELAXED);
			call_all_cpus_sync(&run_vector_selftest, result);
			result->forwarded = __atomic_load_n(&gArm64GuestVectorsForwarded,
				__ATOMIC_RELAXED) - forwardedBefore;

			int32 passed = 0;
			for (int32 i = 0; i < cpuCount; i++) {
				if (result->cpus[i].passed == ARM64_HYP_TEST_ALL)
					passed++;
			}
			dprintf("arm64 hyp: vector self-test passed on %" B_PRId32 " of %"
				B_PRId32 " CPUs, %" B_PRIu64 " forwarded exceptions\n", passed,
				cpuCount, result->forwarded);

			return user_memcpy(buffer, result, sizeof(*result));
		}
	}

	return B_BAD_HANDLER;
}


void
arm64_hyp_init_post_modules(void)
{
	if (arm64_hyp_is_el2_host()) {
		// Address range only, no area: nothing is ever mapped there.
		if (vm_reserve_address_range(VMAddressSpace::KernelID(),
				&sSelftestFaultPage, B_ANY_KERNEL_ADDRESS, B_PAGE_SIZE, 0)
				!= B_OK) {
			sSelftestFaultPage = NULL;
		}
	}

	register_generic_syscall(ARM64_HYP_SYSCALLS, &hyp_generic_syscall,
		ARM64_HYP_SYSCALL_VERSION, 0);
}
