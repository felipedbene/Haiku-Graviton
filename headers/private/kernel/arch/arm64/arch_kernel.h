/*
 * Copyright 2018, Jaroslaw Pelczar <jarek@jpelczar.com>
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_ARCH_KERNEL_H_
#define _KERNEL_ARCH_ARM64_ARCH_KERNEL_H_


#include <kernel/arch/cpu.h>


// memory layout
// The kernel address space is the whole TTBR1 half (48-bit VAs), as on x86_64.
// It has to reach KERNEL_PMAP_BASE, or the "physical map area" cannot be
// created, and lock_memory_etc() on a vm_get_physical_page() address fails
// with B_BAD_ADDRESS for want of an area to look up.
#define KERNEL_BASE		0xffff000000000000
#define KERNEL_SIZE		0x1000000000000
#define KERNEL_TOP		(KERNEL_BASE + (KERNEL_SIZE - 1))

#define USER_BASE		0x1000
#define USER_BASE_ANY	USER_BASE
#define USER_SIZE		(0x0001000000000000UL - USER_BASE)
#define USER_TOP		(0x0001000000000000UL - 1)

#define KERNEL_USER_DATA_BASE	0x60000000
#define USER_STACK_REGION		0x70000000
#define USER_STACK_REGION_SIZE	((USER_TOP - USER_STACK_REGION) + 1)

// Kernel physical memory map area: every physical address below
// KERNEL_PMAP_SIZE is reachable at KERNEL_PMAP_BASE + address. The window has
// to cover the highest RAM address, not the amount of RAM: AWS Graviton4 metal
// (c8g.metal-24xl) has 192 GiB, but its DRAM starts at 1 TiB, so the former
// 512 GiB window reached none of it and the EFI loader refused to boot (#1161).
// 64 TiB (a 46-bit physical address) leaves the top 64 TiB of the kernel half
// alone, and costs only page tables for the RAM actually present.
#define KERNEL_PMAP_BASE	0xffff800000000000
#define KERNEL_PMAP_SIZE	0x400000000000

#endif /* _KERNEL_ARCH_ARM64_ARCH_KERNEL_H_ */
