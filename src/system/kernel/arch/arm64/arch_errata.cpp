/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */


#include <arch/arm64/arch_errata.h>

#include <KernelExport.h>

#include <arch/cpu.h>


// Arm erratum 4193790 (Neoverse-V1), 4193787 (Neoverse-V2) and the same
// defect on the other cores Linux lists for ARM64_ERRATUM_4118414
// (arch/arm64/kernel/cpu_errata.c, arm64_repeat_tlbi_list; part numbers from
// arch/arm64/include/asm/cputype.h). All revisions are affected. This covers
// every Graviton: Neoverse-N1 (Graviton2), -V1 (Graviton3), -V2 (Graviton4).
//
// Out of scope: the older entries Linux keeps in the same list under other
// errata (Cortex-A76 #1286807, A55 #2441007, A510 #2441009, Qualcomm Falkor
// E1009). None of them is a server core DeBeOS runs on.
struct midr_part {
	uint8	implementer;
	uint16	part;
};

static const uint32 kImplementerArm = 0x41;
static const uint32 kImplementerNvidia = 0x4e;
static const uint32 kImplementerMicrosoft = 0x6d;

// Cores from other implementers in the same ARM64_ERRATUM_4118414 entry.
static const midr_part kRepeatTLBISyncOtherParts[] = {
	{ kImplementerNvidia, 0x010 },		// NVIDIA Olympus
	{ kImplementerMicrosoft, 0xd49 },	// Microsoft Azure Cobalt 100
};

// Arm Ltd. (implementer 0x41) parts.
static const uint16 kRepeatTLBISyncParts[] = {
	0xd0b,	// Cortex-A76
	0xd0c,	// Neoverse-N1
	0xd0d,	// Cortex-A77
	0xd0e,	// Cortex-A76AE
	0xd40,	// Neoverse-V1
	0xd41,	// Cortex-A78
	0xd42,	// Cortex-A78AE
	0xd44,	// Cortex-X1
	0xd47,	// Cortex-A710
	0xd48,	// Cortex-X2
	0xd49,	// Neoverse-N2
	0xd4b,	// Cortex-A78C
	0xd4c,	// Cortex-X1C
	0xd4e,	// Cortex-X3
	0xd4f,	// Neoverse-V2
	0xd82,	// Cortex-X4
	0xd83,	// Neoverse-V3AE
	0xd84,	// Neoverse-V3
	0xd85,	// Cortex-X925
	0xd8c,	// C1-Ultra
	0xd90,	// C1-Premium
};


bool gArm64RepeatTLBISync = false;
static uint64 sFirstAffectedMidr = 0;
static int32 sCpusChecked = 0;


static bool
midr_needs_repeat_tlbi_sync(uint64 midr)
{
	uint32 implementer = (midr >> 24) & 0xff;
	uint16 part = (midr >> 4) & 0xfff;
	for (size_t i = 0; i < B_COUNT_OF(kRepeatTLBISyncOtherParts); i++) {
		if (kRepeatTLBISyncOtherParts[i].implementer == implementer
			&& kRepeatTLBISyncOtherParts[i].part == part) {
			return true;
		}
	}

	if (implementer != kImplementerArm)
		return false;

	for (size_t i = 0; i < B_COUNT_OF(kRepeatTLBISyncParts); i++) {
		if (kRepeatTLBISyncParts[i] == part)
			return true;
	}
	return false;
}


void
arm64_errata_init_percpu(int cpu)
{
	// Any affected CPU turns the workaround on for all of them: a broadcast
	// TLBI issued by an unaffected CPU still has to complete on the affected
	// ones. Set before this CPU can issue any TLB maintenance of its own.
	uint64 midr = READ_SPECIALREG(MIDR_EL1);
	if (midr_needs_repeat_tlbi_sync(midr)) {
		uint64 expected = 0;
		__atomic_compare_exchange_n(&sFirstAffectedMidr, &expected, midr, false,
			__ATOMIC_RELAXED, __ATOMIC_RELAXED);
		__atomic_store_n(&gArm64RepeatTLBISync, true, __ATOMIC_RELEASE);
	}
	__atomic_fetch_add(&sCpusChecked, 1, __ATOMIC_RELEASE);
}


void
arm64_errata_wait_all_cpus(int32 cpuCount)
{
	// The secondaries check their MIDR in arch_cpu_preboot_init_percpu() and
	// then wait in smp_trap_non_boot_cpus(), which the boot CPU does not wait
	// for. On a mixed system where only a secondary is affected, the boot CPU
	// must not start broadcast TLB maintenance (vm_init()) before that CPU has
	// turned the workaround on. All CPUs passed the same rendezvous before, so
	// they are all running.
	while (__atomic_load_n(&sCpusChecked, __ATOMIC_ACQUIRE) < cpuCount)
		asm volatile("yield");
}


void
arm64_errata_report(void)
{
	if (gArm64RepeatTLBISync) {
		dprintf("arm64: erratum 4118414 (CVE-2025-10263) workaround active: "
			"repeating broadcast TLBI completion (MIDR %#" B_PRIx64 ")\n",
			sFirstAffectedMidr);
	} else {
		dprintf("arm64: erratum 4118414 (CVE-2025-10263) workaround not "
			"needed (MIDR %#" B_PRIx64 ")\n",
			(uint64)READ_SPECIALREG(MIDR_EL1));
	}
}
