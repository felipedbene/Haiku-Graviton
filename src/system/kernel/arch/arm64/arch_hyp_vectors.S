/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	The guest-exit exception vector table (#1162).

	On a VHE host the kernel's own table (_exception_vectors, arch_asm.S) sits
	in VBAR_EL2 and its "lower EL" entries are the EL0 syscall and user fault
	path. While a vCPU runs, exceptions from the guest arrive on those same
	lower-EL entries, so a hypervisor installs a table of its own around each
	guest run and restores the host's afterwards, as Linux's VHE world switch
	does with kvm_hyp_vector (arch/arm64/kvm/hyp/vhe/switch.c) and bhyve does in
	vmm_vhe_exception.S. arm64_hyp_install_vectors() in arch_hyp.cpp does the
	swap.

	There is no guest yet (that is M1), so every entry here forwards to the
	matching entry of the host table with all registers untouched: installing
	this table changes nothing about how an exception is handled, and M1 can
	replace the lower-EL entries with real guest exits one by one. The single
	exception is the current-EL synchronous entry, which first recognises the
	self-test breakpoint below; the host table has no handler for it and would
	enter the kernel debugger, so seeing the self-test come back proves the
	exception went through this table.
*/


#include <arch/arm64/arch_hyp.h>
#include <asm_defs.h>


// STADD below (FEAT_LSE, on every Graviton).
.arch_extension lse

.hidden gArm64GuestVectorsForwarded

.text

// Each entry is 128 bytes (32 instructions) and the table is 2 KiB aligned
// (ARM DDI 0487, D1.10.2).
.macro forward offset
	.align 7
	b	_exception_vectors + \offset
.endm


.align 11
.globl _arm64_guest_exit_vectors
_arm64_guest_exit_vectors:
	// Current EL with SP_EL0. The kernel never runs on SP_EL0.
	forward 0x000
	forward 0x080
	forward 0x100
	forward 0x180

	// Current EL with SP_ELx: the host itself, while this table is installed.
	.align 7
	b	guest_vectors_current_sync
	forward 0x280
	forward 0x300
	forward 0x380

	// Lower EL, AArch64: where a guest's exits will arrive in M1.
	forward 0x400
	forward 0x480
	forward 0x500
	forward 0x580

	// Lower EL, AArch32.
	forward 0x600
	forward 0x680
	forward 0x700
	forward 0x780


/*	Current-EL synchronous exception while this table is installed. Two scratch
	registers go to the stack, which the kernel keeps 16-byte aligned; Linux's
	hyp vectors make the same assumption (arch/arm64/kvm/hyp/hyp-entry.S). Under
	E2H, ESR_EL1 and ELR_EL1 name ESR_EL2 and ELR_EL2.
*/
guest_vectors_current_sync:
	stp	x0, x1, [sp, #-16]!

	mrs	x0, ESR_EL1
	ubfx	x1, x0, #26, #6
	cmp	x1, #0x3c						// EC: BRK instruction (AArch64)
	b.ne	1f
	and	x1, x0, #0xffff					// ISS: the BRK immediate
	mov	x0, #ARM64_HYP_SELFTEST_BRK
	cmp	x1, x0
	b.ne	1f

	// The self-test breakpoint: hand the ESR back in x0 and resume after the
	// BRK (ELR points at the BRK itself).
	ldr	x1, [sp, #8]
	add	sp, sp, #16
	mrs	x0, ELR_EL1
	add	x0, x0, #4
	msr	ELR_EL1, x0
	mrs	x0, ESR_EL1
	eret

1:
	// Anything else is the host's business. Count it, so the self-test can
	// see a forwarded exception, and hand it over with x0/x1 restored.
	adrp	x0, gArm64GuestVectorsForwarded
	add	x0, x0, :lo12:gArm64GuestVectorsForwarded
	mov	x1, #1
	stadd	x1, [x0]
	ldp	x0, x1, [sp], #16
	b	_exception_vectors + 0x200


/*	uint64 arm64_hyp_selftest_brk(void)

	Takes the self-test breakpoint. Returns its ESR when the guest-exit table
	handled it. Must only be called with that table installed.
*/
FUNCTION(arm64_hyp_selftest_brk):
	mov	x0, #0
	brk	#ARM64_HYP_SELFTEST_BRK
	ret
FUNCTION_END(arm64_hyp_selftest_brk)


/*	bool arm64_hyp_selftest_fault(addr_t* faultHandler, addr_t address)

	Reads \a address with *faultHandler pointing at the recovery code, as
	user_memcpy() does, and returns whether the read faulted. Called with
	interrupts disabled, so the data abort handler in arch_int.cpp resumes at
	the fault handler instead of trying to page the address in. The caller
	saves and restores *faultHandler.
*/
FUNCTION(arm64_hyp_selftest_fault):
	adr	x2, 1f
	str	x2, [x0]
	ldr	x2, [x1]
	mov	x0, #0
	ret
1:
	mov	x0, #1
	ret
FUNCTION_END(arm64_hyp_selftest_fault)
