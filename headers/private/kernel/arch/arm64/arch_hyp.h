/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_ARCH_HYP_H_
#define _KERNEL_ARCH_ARM64_ARCH_HYP_H_


/*!	EL2 host support for a future hypervisor (#1160, #1162).

	Only meaningful when the kernel runs at EL2 as a VHE host (bare metal); at
	EL1 everything here reports B_NOT_SUPPORTED.
*/


// BRK immediate the vector-table self-test raises (arch_hyp_vectors.S).
#define ARM64_HYP_SELFTEST_BRK		0x1162


#ifndef _ASSEMBLER

#include <SupportDefs.h>


#ifdef __cplusplus
extern "C" {
#endif

/*! The guest-exit exception vector table (arch_hyp_vectors.S). */
void _arm64_guest_exit_vectors(void);

/*! True if the kernel runs at EL2 (with E2H, see arch_start.cpp). */
bool arm64_hyp_is_el2_host(void);

/*!	Installs \a table in VBAR_EL2 and returns the table it replaces, to be
	handed to arm64_hyp_restore_vectors() afterwards. Interrupts must be
	disabled from before the install until after the restore, and the caller
	must not migrate: the table is per CPU. Returns 0 (and installs nothing)
	when not running at EL2.
*/
addr_t arm64_hyp_install_vectors(addr_t table);
void arm64_hyp_restore_vectors(addr_t previous);

/*! Sets this CPU's EL2 timer and GIC state for a VHE host (#1162). */
void arm64_hyp_init_percpu(void);

/*! Registers the "arm64_hyp" generic syscall (arm64_hyp_syscalls.h). */
void arm64_hyp_init_post_modules(void);

#ifdef __cplusplus
}
#endif

#endif	// !_ASSEMBLER


#endif	/* _KERNEL_ARCH_ARM64_ARCH_HYP_H_ */
