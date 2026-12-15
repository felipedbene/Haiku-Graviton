/*
 * Copyright 2013-2016 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef KERNEL_BOOT_PLATFORM_EFI_KERNEL_ARGS_H
#define KERNEL_BOOT_PLATFORM_EFI_KERNEL_ARGS_H


#ifndef KERNEL_BOOT_KERNEL_ARGS_H
#	error This file is included from <boot/kernel_args.h> only
#endif

// currently the EFI loader pretends to be the bios_ia32 platform.
// not quite right, as the kernel needs to be aware of efi runtime services

#include <arch/x86/apm.h>
#include <boot/disk_identifier.h>
#include <util/FixedWidthPointer.h>


// arm64 needs room for AWS Graviton metal: c8g.metal-24xl has 96 PEs (#1161),
// c9g.metal-48xl 192 (#1181). 256 leaves headroom; the GICv3 ITS collection
// array is sized to match (GIC_ITS_MAX_COLLECTIONS, asserted there). The loader
// and kernel must agree on it: it sizes kernel_args.cpu_kstack[], and the
// loader refuses a kernel whose kernel_args size differs (check_kernel_args_size
// in boot/loader/loader.cpp). Other architectures keep the historical 64; their
// per-CPU descriptor tables are sized by it.
#ifdef __aarch64__
#	define SMP_MAX_CPUS 256
#else
#	define SMP_MAX_CPUS 64
#endif

#define MAX_PHYSICAL_MEMORY_RANGE 32
#define MAX_PHYSICAL_ALLOCATED_RANGE 32
#define MAX_VIRTUAL_ALLOCATED_RANGE 32

#define MAX_SERIAL_PORTS 4

typedef struct bios_drive {
	struct bios_drive	*next;
	uint16				drive_number;
	disk_identifier		identifier;
} bios_drive;

typedef struct {
	uint16		serial_base_ports[MAX_SERIAL_PORTS];

	FixedWidthPointer<bios_drive> drives;
		// this does not contain the boot drive
	// seems to be ignored entirely?

	apm_info	apm;

	uint64		firmware_time;
		// Wall clock in seconds since 1970 as reported by the EFI runtime
		// services just before entering the kernel, 0 if the firmware has no
		// clock. Only of interest to architectures that cannot read a real
		// time clock themselves.
} _PACKED platform_kernel_args;


#endif	/* KERNEL_BOOT_PLATFORM_EFI_KERNEL_ARGS_H */
