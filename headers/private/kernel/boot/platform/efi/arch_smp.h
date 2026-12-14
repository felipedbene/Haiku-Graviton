/*
 * Copyright 2013-2022 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef KERNEL_BOOT_PLATFORM_EFI_ARCH_SMP_H
#define KERNEL_BOOT_PLATFORM_EFI_ARCH_SMP_H


#include <boot/menu.h>


#if defined(__riscv)
struct platform_cpu_info {
	uint32 id;
	uint32 phandle;
	uint32 plicContext;
};

extern uint32 gBootHart;
void arch_smp_register_cpu(platform_cpu_info** cpu);
platform_cpu_info* arch_smp_find_cpu(uint32 phandle);
#elif defined(__ARM__)
struct platform_cpu_info {
	uint32 id;
};

void arch_smp_register_cpu(platform_cpu_info** cpu);
#elif defined(__aarch64__)
struct platform_cpu_info {
	uint32 id;
		// The CPU's index: its position in the table, which is also its kernel
		// CPU number and the index of its boot stack. The boot CPU is 0.
	uint64 mpidr;
	uint64 releaseAddr;
	uint32 interfaceNumber;
		// MADT GICC CPU Interface Number, for diagnostics only: ACPI allows it
		// to be 0 for every CPU on a GICv3+ system, so it is not an index.
};

void arch_smp_register_cpu(platform_cpu_info** cpu);
void arch_smp_set_psci_conduit(bool useHvc);
#endif

int arch_smp_get_current_cpu(void);
void arch_smp_init_other_cpus(void);
void arch_smp_boot_other_cpus(addr_t pageTable, uint64 kernelEntry, addr_t virtKernelArgs);
void arch_smp_add_safemode_menus(Menu *menu);
void arch_smp_init(void);


#endif /* KERNEL_BOOT_PLATFORM_EFI_ARCH_SMP_H */
