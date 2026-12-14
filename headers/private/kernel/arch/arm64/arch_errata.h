/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_ARCH_ERRATA_H_
#define _KERNEL_ARCH_ARM64_ARCH_ERRATA_H_


#include <SupportDefs.h>


#ifdef __cplusplus
extern "C" {
#endif

/*!	Set when a CPU is affected by Arm erratum 4193790/4193787 and its siblings
	(CVE-2025-10263, Linux ARM64_ERRATUM_4118414): completing a broadcast TLBI
	with DSB ISH may not complete the memory accesses that used the removed
	translations. See arch_errata.cpp.
*/
extern bool gArm64RepeatTLBISync;

/*! Checks this CPU's MIDR against the affected list. Every CPU, early. */
void arm64_errata_init_percpu(int cpu);

/*! Boot CPU: waits until all \a cpuCount CPUs ran arm64_errata_init_percpu(). */
void arm64_errata_wait_all_cpus(int32 cpuCount);

/*! Logs which workarounds are active, once dprintf() works. */
void arm64_errata_report(void);

#ifdef __cplusplus
}
#endif


/*!	Completes broadcast TLB maintenance: use in place of the DSB ISH that
	follows a "tlbi ...is". On an affected CPU it issues one more broadcast
	TLBI and waits for it as well, which is Linux's workaround
	(__repeat_tlbi_sync() in arch/arm64/include/asm/tlbflush.h): the second
	TLBI's completion guarantees the first one's memory accesses are complete.
	A TLBI of VA 0 in ASID 0 at the last level is the cheapest op that does it.
	With E2H set, the EL1 TLBI ops act on the EL2&0 regime, the host's.
*/
static inline void
arm64_tlbi_sync_is(void)
{
	__asm__ __volatile__("dsb ish" : : : "memory");
	if (__builtin_expect(gArm64RepeatTLBISync, false)) {
		__asm__ __volatile__(
			"tlbi vale1is, xzr\n"
			"dsb ish\n"
			: : : "memory");
	}
}


#endif	/* _KERNEL_ARCH_ARM64_ARCH_ERRATA_H_ */
