/*
 * Copyright 2022, Haiku Inc. All rights reserved.
 * Copyright 2018, Jaroslaw Pelczar <jarek@jpelczar.com>
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_ARCH_THREAD_H_
#define _KERNEL_ARCH_ARM64_ARCH_THREAD_H_


#include <arch/cpu.h>
#include <arch/arm64/arch_tpidr.h>


#ifdef __cplusplus
extern "C" {
#endif

void arm64_push_iframe(struct iframe_stack *stack, struct iframe *frame);
void arm64_pop_iframe(struct iframe_stack *stack);

/*!	The current Thread* lives in TPIDR_EL1 at EL1 and in TPIDR_EL2 on a VHE
	host. Both accessors are a single MRS/MSR that is written for TPIDR_EL1 and
	recorded as a patch site; arch_tpidr.cpp rewrites the sites once per image
	on a VHE host (see arch_tpidr.h). "asm inline" keeps GCC from costing the
	site record as extra instructions when it decides what to inline.
*/
static inline Thread * arch_thread_get_current_thread(void)
{
	Thread *t;
	__asm__ __volatile__ __inline__(
		"1:	mrs	%0, tpidr_el1\n"
		ARM64_TPIDR_SITE_RECORD("1b")
		: "=&r" (t));
	return t;
}


static inline void arch_thread_set_current_thread(Thread *t)
{
	__asm__ __volatile__ __inline__(
		"1:	msr	tpidr_el1, %0\n"
		ARM64_TPIDR_SITE_RECORD("1b")
		: : "r" (t));
}


#ifdef __cplusplus
}
#endif


#endif /* _KERNEL_ARCH_ARM64_ARCH_THREAD_H_ */
