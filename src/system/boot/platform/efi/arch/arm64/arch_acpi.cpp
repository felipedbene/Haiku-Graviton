/*
 * Copyright 2019-2022 Haiku, Inc. All rights reserved.
 * Released under the terms of the MIT License.
 */

#include "string.h"

#include <boot/platform.h>
#include <boot/stage2.h>
#include <arch_acpi.h>
#include <arch_smp.h>

#include "efi_platform.h"
#include "serial.h"
#include "acpi.h"

#include <efi/protocol/pci-root-bridge-io.h>

#include "aarch64.h"

#include <arch/arm/arch_uart_pl011.h>
#include <arch/generic/debug_uart_8250.h>

#include <stddef.h>

// ARM_BOOT_ARCH sits at a fixed offset in the FADT; guard the struct against
// accidental drift.
static_assert(offsetof(acpi_fadt, arm_boot_arch) == 129,
	"acpi_fadt layout does not match the ACPI specification");

// The GTDT is read field-by-field against the table's own length, so every one
// of those offsets has to be the specified one -- a struct that drifted by a
// word would silently pass the length tests and hand the kernel a GSIV read from
// the wrong place.
static_assert(offsetof(acpi_gtdt, counter_block_address) == 36
	&& offsetof(acpi_gtdt, secure_el1_gsiv) == 48
	&& offsetof(acpi_gtdt, non_secure_el1_gsiv) == 56
	&& offsetof(acpi_gtdt, virtual_el1_gsiv) == 64
	&& offsetof(acpi_gtdt, non_secure_el2_gsiv) == 72
	&& offsetof(acpi_gtdt, counter_read_block_address) == 80
	&& offsetof(acpi_gtdt, virtual_el2_gsiv) == 96
	&& sizeof(acpi_gtdt) == 104,
	"acpi_gtdt layout does not match the ACPI specification");


static void arch_acpi_get_uart_pl011(const uart_info &uart)
{
	static char sUART[sizeof(ArchUARTPL011)];
	gUART = new(sUART) ArchUARTPL011(uart.regs.start,
		uart.clock != 0 ? uart.clock : 0x16e3600);
}


static void arch_acpi_get_uart_8250(const uart_info &uart)
{
	// SPCR may report a clock of zero, in which case assume the classic
	// 16550 input clock of 1.8432 MHz.
	static char sUART[sizeof(DebugUART8250)];
	gUART = new(sUART) DebugUART8250(uart.regs.start,
		uart.clock != 0 ? uart.clock : 1843200, uart.reg_shift);
}


// The console 16550 on AWS Graviton is a PCI function (1d0f:8250), and SPCR
// names it by segment/bus/device/function as well as giving an address. The two
// are not always consistent. Firmware observed on c7g.large and t4g.medium on
// 2026-10-08 advertises 0x80000000. The function's BAR 0 is at 0x80048000 on
// c7g.large, and that is what Linux drives as ttyS0 and what the EC2 console
// captures. 0x80000000 is the ENA's BAR 2 (c7g.large: its 256 KiB LLQ transmit
// window). So taking the address verbatim silences the console and, once the
// ENA driver has turned on its memory decode, writes every debug byte into the
// NIC. Earlier firmware advertised 0x090a0000, a live alias outside every BAR.
// c7g.metal advertises the BAR itself. See
// graviton/docs/arm64-serial-console-c7g.md.
//
// Firmware hands the function over with memory decode OFF. Linux on c7g.large
// logs "serial 0000:00:01.0: enabling device (0010 -> 0012)", and nothing in
// Haiku binds to this function to turn it on. So the BAR has to be enabled
// here before it can be used, the same thing Linux's pci_enable_device() does.
// Its address is not moved: the PCI manager reserves BARs that firmware
// programmed and only assigns empty ones (PCI::_ReserveBARs/_AssignBARs in
// bus_managers/pci/pci.cpp). It disables decode only on bridges.
//
// Every exit logs why. These lines are printed through EFI serial_io, before
// the UART is switched, so they reach both syslog and the console. Any answer
// short of certain keeps the SPCR address, which is the behaviour before this
// check existed.


// Config-space access to the one function SPCR names, through one of two
// routes. EFI_PCI_ROOT_BRIDGE_IO is preferred because it returns errors instead
// of faulting. A direct ECAM read is the fallback for firmware that does not
// publish that protocol.
struct spcr_pci_config {
	efi_pci_root_bridge_io_protocol*	bridge;
	uint64								efiAddress;
	addr_t								ecam;
};


static bool
spcr_config_read32(const spcr_pci_config &config, uint32 reg, uint32 &value)
{
	value = 0xffffffff;
	if (config.bridge != NULL) {
		return config.bridge->Pci.Read(config.bridge, EfiPciWidthUint32,
			config.efiAddress | reg, 1, &value) == EFI_SUCCESS;
	}

	value = *(volatile uint32*)(config.ecam + reg);
	return true;
}


static bool
spcr_config_write16(const spcr_pci_config &config, uint32 reg, uint16 value)
{
	if (config.bridge != NULL) {
		return config.bridge->Pci.Write(config.bridge, EfiPciWidthUint16,
			config.efiAddress | reg, 1, &value) == EFI_SUCCESS;
	}

	*(volatile uint16*)(config.ecam + reg) = value;
	return true;
}


// Probe the current stage 1 translation with AT, which reports a fault in
// PAR_EL1 instead of taking one. Require Device memory and an identity mapping,
// which is what UEFI promises for MMIO while boot services are active. The
// caller then never dereferences an address the firmware has not mapped.
static bool
spcr_device_mapped(addr_t address, uint64 &par)
{
	par = 1;
	switch (arch_exception_level()) {
		case 1:
			asm volatile("at s1e1r, %1\n\tisb\n\tmrs %0, par_el1"
				: "=r"(par) : "r"(address) : "memory");
			break;
		case 2:
			asm volatile("at s1e2r, %1\n\tisb\n\tmrs %0, par_el1"
				: "=r"(par) : "r"(address) : "memory");
			break;
		default:
			return false;
	}

	const uint64 kPageMask = 0x0000fffffffff000ULL;
	return (par & 1) == 0				// translation succeeded
		&& (par >> 60) == 0				// ATTR[7:4] == 0: Device memory
		&& (par & kPageMask) == (address & kPageMask);
}


// Fallback config route through the MCFG ECAM window. Restricted to bus 0,
// where every virtualized Graviton console seen so far lives, and bounds-checked
// against the allocation's own bus range.
static bool
spcr_ecam_config(const acpi_spcr *spcr, spcr_pci_config &config)
{
	acpi_mcfg *mcfg = (acpi_mcfg*)acpi_find_table(ACPI_MCFG_SIGNATURE);
	if (mcfg == NULL) {
		dprintf("acpi: spcr pci check: no MCFG table, no ecam fallback\n");
		return false;
	}
	if (spcr->pci_bus_num != 0 || spcr->pci_vendor_num > 31
		|| spcr->pci_function_num > 7) {
		dprintf("acpi: spcr pci check: ecam fallback only covers bus 0 "
			"(spcr names %u:%02x:%02x.%u)\n", spcr->pci_segment,
			spcr->pci_bus_num, spcr->pci_vendor_num, spcr->pci_function_num);
		return false;
	}

	const char *end = (const char*)mcfg + mcfg->header.length;
	for (const acpi_mcfg_allocation *alloc
			= (const acpi_mcfg_allocation*)(mcfg + 1);
			(const char*)(alloc + 1) <= end; alloc++) {
		dprintf("acpi: spcr pci check: mcfg ecam %#" B_PRIx64 " segment %u "
			"bus %u-%u\n", alloc->address, alloc->pci_segment,
			alloc->start_bus_number, alloc->end_bus_number);
		if (alloc->pci_segment != spcr->pci_segment
			|| alloc->start_bus_number > spcr->pci_bus_num
			|| alloc->end_bus_number < spcr->pci_bus_num) {
			continue;
		}

		const addr_t function = (addr_t)(alloc->address
			+ ((uint64)(spcr->pci_bus_num - alloc->start_bus_number) << 20)
			+ ((uint64)spcr->pci_vendor_num << 15)
			+ ((uint64)spcr->pci_function_num << 12));
		uint64 par;
		if (!spcr_device_mapped(function, par)) {
			dprintf("acpi: spcr pci check: ecam config page %#" B_PRIxADDR
				" is not identity-mapped Device memory (EL%" B_PRIu64
				", PAR_EL1 %#" B_PRIx64 "); not touching it\n", function,
				arch_exception_level(), par);
			return false;
		}

		config.bridge = NULL;
		config.efiAddress = 0;
		config.ecam = function;
		dprintf("acpi: spcr pci check: using ecam config page %#" B_PRIxADDR
			"\n", function);
		return true;
	}

	dprintf("acpi: spcr pci check: no MCFG allocation covers segment %u "
		"bus %u\n", spcr->pci_segment, spcr->pci_bus_num);
	return false;
}


// Preferred config route: the firmware's root bridge protocol for the segment
// SPCR names, chosen by the bridge that answers with SPCR's vendor:device.
static bool
spcr_root_bridge_config(const acpi_spcr *spcr, uint32 expectedId,
	spcr_pci_config &config)
{
	efi_guid guid = EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL_GUID;
	efi_handle *handles = NULL;
	size_t count = 0;
	efi_status status = kBootServices->LocateHandleBuffer(ByProtocol, &guid,
		NULL, &count, &handles);
	dprintf("acpi: spcr pci check: LocateHandleBuffer(PciRootBridgeIo) status "
		"%#lx, %lu handle(s)\n", (unsigned long)status, (unsigned long)count);
	if (status != EFI_SUCCESS || handles == NULL)
		return false;

	// EFI_PCI_ADDRESS layout for the root bridge Pci accessors. Note that
	// acpi_spcr::pci_vendor_num is the SPCR "PCI Device Number" field.
	const uint64 efiAddress = ((uint64)spcr->pci_bus_num << 24)
		| ((uint64)spcr->pci_vendor_num << 16)
		| ((uint64)spcr->pci_function_num << 8);

	bool found = false;
	for (size_t i = 0; i < count && !found; i++) {
		efi_pci_root_bridge_io_protocol *bridge = NULL;
		status = kBootServices->HandleProtocol(handles[i], &guid,
			(void**)&bridge);
		if (status != EFI_SUCCESS || bridge == NULL) {
			dprintf("acpi: spcr pci check: bridge %lu: HandleProtocol status "
				"%#lx\n", (unsigned long)i, (unsigned long)status);
			continue;
		}

		spcr_pci_config candidate = { bridge, efiAddress, 0 };
		uint32 id = 0xffffffff;
		const bool read = spcr_config_read32(candidate, 0x00, id);
		dprintf("acpi: spcr pci check: bridge %lu: segment %" B_PRIu32
			", id read %s %#" B_PRIx32 "\n", (unsigned long)i,
			bridge->SegmentNumber, read ? "ok" : "failed", id);
		if (bridge->SegmentNumber != spcr->pci_segment || !read
			|| id != expectedId) {
			continue;
		}

		config = candidate;
		found = true;
	}

	kBootServices->FreePool(handles);
	return found;
}


// Returns true, with barBase set and memory decode on, only when the function
// SPCR names is certainly a memory-mapped UART at barBase.
static bool
arch_acpi_spcr_pci_bar(const acpi_spcr *spcr, int8 regShift, uint64 &barBase)
{
	barBase = 0;

	dprintf("acpi: spcr pci check: revision %u, length %" B_PRIu32 ", pci "
		"%04x:%04x at %u:%02x:%02x.%u\n", spcr->header.revision,
		spcr->header.length, spcr->pci_vendor_id, spcr->pci_device_id,
		spcr->pci_segment, spcr->pci_bus_num, spcr->pci_vendor_num,
		spcr->pci_function_num);

	if (spcr->header.length < offsetof(acpi_spcr, clock)) {
		dprintf("acpi: spcr pci check: table too short for pci fields\n");
		return false;
	}
	if (spcr->pci_vendor_id == 0xffff || spcr->pci_device_id == 0xffff) {
		dprintf("acpi: spcr pci check: spcr names no pci device\n");
		return false;
	}

	const uint32 expectedId = (uint32)spcr->pci_device_id << 16
		| spcr->pci_vendor_id;
	spcr_pci_config config = { NULL, 0, 0 };
	if (!spcr_root_bridge_config(spcr, expectedId, config)
		&& !spcr_ecam_config(spcr, config)) {
		dprintf("acpi: spcr pci check: no config-space route\n");
		return false;
	}

	uint32 id = 0xffffffff;
	uint32 command = 0;
	uint32 bar = 0;
	uint32 barHigh = 0;
	if (!spcr_config_read32(config, 0x00, id)
		|| !spcr_config_read32(config, 0x04, command)
		|| !spcr_config_read32(config, 0x10, bar)) {
		dprintf("acpi: spcr pci check: config read failed\n");
		return false;
	}
	const bool is64 = (bar & 0x1) == 0 && ((bar >> 1) & 0x3) == 0x2;
	if (is64 && !spcr_config_read32(config, 0x14, barHigh)) {
		dprintf("acpi: spcr pci check: config read of BAR 1 failed\n");
		return false;
	}
	dprintf("acpi: spcr pci check: id %#" B_PRIx32 ", command %#" B_PRIx32
		", BAR 0 %#" B_PRIx32 ", BAR 1 %#" B_PRIx32 "%s\n", id, command & 0xffff,
		bar, barHigh, is64 ? " (64-bit)" : "");

	if (id != expectedId) {
		dprintf("acpi: spcr pci check: function answers %#" B_PRIx32 ", not "
			"%#" B_PRIx32 "\n", id, expectedId);
		return false;
	}
	if ((bar & 0x1) != 0) {
		dprintf("acpi: spcr pci check: BAR 0 is an i/o BAR\n");
		return false;
	}
	const uint64 base = ((uint64)barHigh << 32) | (bar & ~(uint32)0xf);
	if (base == 0) {
		dprintf("acpi: spcr pci check: BAR 0 is unassigned\n");
		return false;
	}

	uint64 par;
	const addr_t registers = (addr_t)base;
	if (!spcr_device_mapped(registers, par)) {
		dprintf("acpi: spcr pci check: BAR 0 %#" B_PRIx64 " is not "
			"identity-mapped Device memory (PAR_EL1 %#" B_PRIx64 ")\n", base,
			par);
		return false;
	}

	const uint16 kMemoryDecode = 0x2;
	const uint16 oldCommand = (uint16)command;
	if ((oldCommand & kMemoryDecode) == 0) {
		uint32 now = 0;
		if (!spcr_config_write16(config, 0x04, oldCommand | kMemoryDecode)
			|| !spcr_config_read32(config, 0x04, now)
			|| (now & kMemoryDecode) == 0) {
			dprintf("acpi: spcr pci check: could not enable memory decode "
				"(command %#x -> %#" B_PRIx32 ")\n", oldCommand, now & 0xffff);
			return false;
		}
		dprintf("acpi: spcr pci check: enabled memory decode (command %#x -> "
			"%#" B_PRIx32 ")\n", oldCommand, now & 0xffff);
	}

	// A decoding 16550 never reads LSR as all ones. A function that does is not
	// answering at this address, so put the command register back and leave
	// the console where it was.
	const int shift = regShift >= 0 ? regShift : 0;
	const uint8 lcr = *(volatile uint8*)(registers + (3 << shift));
	const uint8 lsr = *(volatile uint8*)(registers + (5 << shift));
	dprintf("acpi: spcr pci check: uart at BAR 0 reads LCR %#x, LSR %#x\n",
		lcr, lsr);
	if (lsr == 0xff) {
		if ((oldCommand & kMemoryDecode) == 0)
			spcr_config_write16(config, 0x04, oldCommand);
		dprintf("acpi: spcr pci check: no uart answering at BAR 0\n");
		return false;
	}

	barBase = base;
	return true;
}


// SPCR interface types and DBG2 serial port subtypes are numbered alike.
static const char *
arch_acpi_uart_kind(uint32 interfaceType)
{
	switch (interfaceType) {
		case ACPI_SPCR_INTERFACE_TYPE_16550:
		case ACPI_SPCR_INTERFACE_TYPE_16550_SUBSET:
			return UART_KIND_8250;
		case ACPI_SPCR_INTERFACE_TYPE_PL011:
		case ACPI_SPCR_INTERFACE_TYPE_SBSA_32BIT:
		case ACPI_SPCR_INTERFACE_TYPE_SBSA:
			return UART_KIND_PL011;
	}

	return NULL;
}


// The generic address structure describes how wide a single register is, which
// for a 16550 is also how far apart consecutive registers sit: byte-packed on
// AWS Graviton, 32-bit spaced on the SoCs the driver was originally written
// for. Report "unknown" for anything else and let the driver keep its default.
static int8
arch_acpi_uart_reg_shift(const acpi_gas &address)
{
	if (address.access_size == ACPI_GAS_ACCESS_SIZE_BYTE
		|| address.bit_width == 8) {
		return 0;
	}

	if (address.access_size == ACPI_GAS_ACCESS_SIZE_WORD
		|| address.bit_width == 16) {
		return 1;
	}

	if (address.access_size == ACPI_GAS_ACCESS_SIZE_DWORD
		|| address.bit_width == 32) {
		return 2;
	}

	return UART_REG_SHIFT_UNSET;
}


static void
arch_acpi_setup_uart(uart_info &uart, const char *kind)
{
	// Firmware handed us a console it has already programmed (SPCR/DBG2 only
	// describe consoles that are in use), so re-running InitPort would only
	// risk clobbering a working setup -- and on a byte-strided 16550 its DLAB
	// dance transmits a stray byte.
	gUARTSkipInit = true;

	if (strcmp(kind, UART_KIND_PL011) == 0)
		arch_acpi_get_uart_pl011(uart);
	else if (strcmp(kind, UART_KIND_8250) == 0)
		arch_acpi_get_uart_8250(uart);
}


// Turn the per-CPU redistributor base addresses from the MADT's GICC entries
// into the smallest set of contiguous regions that covers them. Firmware only
// uses that form when a single GICR structure would not do -- on AWS Graviton3
// the 64 redistributors sit in two runs of 32 about 16 GiB apart -- so the
// gaps are real and must survive into the kernel.
//
// The distance between neighbours is taken from the addresses themselves
// rather than from the GIC version, because it is the one thing the firmware
// states unambiguously: a GICv3 PE owns two 64 KB frames and a GICv4 PE four,
// and a run whose neighbours are that far apart is contiguous by definition.
static void
arch_acpi_set_gicr_regions(intc_info &intc, const uint64 *bases, uint32 count,
	uint8 version)
{
	intc.gicr_region_count = 0;
	if (count == 0)
		return;

	// Insertion sort; the MADT is not required to list the CPUs in address
	// order and coalescing needs them to be.
	static uint64 sorted[SMP_MAX_CPUS];
	for (uint32 i = 0; i < count; i++) {
		uint32 j = i;
		while (j > 0 && sorted[j - 1] > bases[i]) {
			sorted[j] = sorted[j - 1];
			j--;
		}
		sorted[j] = bases[i];
	}

	const uint64 kStrideV3 = 0x20000;
	const uint64 kStrideV4 = 0x40000;

	uint32 regions = 0;
	for (uint32 i = 0; i < count; ) {
		uint64 stride = 0;
		uint32 j = i + 1;
		while (j < count) {
			const uint64 delta = sorted[j] - sorted[j - 1];
			if (delta != kStrideV3 && delta != kStrideV4)
				break;
			if (stride == 0)
				stride = delta;
			else if (delta != stride)
				break;
			j++;
		}

		// A region holding a single redistributor says nothing about the
		// spacing, so fall back on the frame count the architecture revision
		// implies: a GICv4 PE has four 64 KB frames whether or not it
		// implements virtual LPIs (Arm IHI 0069G 12.10). A GIC version of 0
		// means the firmware declined to say, in which case the smaller size
		// is the safe answer -- it still covers RD_base and SGI_base, which is
		// all the kernel reads.
		if (stride == 0)
			stride = (version >= 4) ? kStrideV4 : kStrideV3;

		if (regions >= (uint32)INTC_MAX_GICR_REGIONS) {
			dprintf("acpi: more than %d gic redistributor regions; the CPUs "
				"behind the rest will not be usable\n",
				INTC_MAX_GICR_REGIONS);
			break;
		}

		intc.gicr_regions[regions].start = sorted[i];
		intc.gicr_regions[regions].size = (sorted[j - 1] - sorted[i]) + stride;
		intc.gicr_regions[regions].stride = stride;
		dprintf("  gicr region %u: %lx (size %lx), %u redistributors, "
			"stride %lx\n", regions, intc.gicr_regions[regions].start,
			intc.gicr_regions[regions].size, j - i, stride);
		regions++;

		i = j;
	}

	intc.gicr_region_count = regions;
}


// The GTDT's timer views, in the order ARM_TIMER_IRQ_* numbers them, for
// diagnostics. Deliberately the same spellings the device-tree binding uses, so
// that a boot log from an ACPI machine and one from a device-tree machine can be
// compared line for line.
static const char* const kGenericTimerIrqNames[ARM_TIMER_IRQ_COUNT] = {
	"sec-phys",
	"phys",
	"virt",
	"hyp-phys",
	"hyp-virt",
};

// GIC INTIDs a generic timer interrupt can legally carry. Every view of the
// timer is private to a PE, so on a GIC-based machine it is a PPI: INTID 16-31,
// or the GICv3.1 extended PPI range 1056-1119 on a machine that has run out of
// the classic sixteen. Anything else -- an SPI, an SGI, an LPI, a reserved
// INTID -- means this table is not describing what we believe it is, and is
// refused rather than installed.
//
// This matters more here than the equivalent check would for most firmware
// values, because the architected fallback it would displace is *correct* on
// every platform measured. A plausible-but-wrong INTID installed in its place
// does not fail at init: the handler installs fine, the timer never fires, and
// the kernel wedges later at the first thing that waits.
#define GTDT_PPI_FIRST			16
#define GTDT_PPI_LAST			31
#define GTDT_EXT_PPI_FIRST		1056
#define GTDT_EXT_PPI_LAST		1119


static bool
arch_acpi_gsiv_is_ppi(uint32 gsiv)
{
	return (gsiv >= GTDT_PPI_FIRST && gsiv <= GTDT_PPI_LAST)
		|| (gsiv >= GTDT_EXT_PPI_FIRST && gsiv <= GTDT_EXT_PPI_LAST);
}


// Record one timer view's GSIV, if it is one.
//
// Zero is how firmware spells "this view is not implemented" -- the GTDT has no
// other way to say it, since every field is mandatory once the table is long
// enough to contain it -- so it is passed over quietly, leaving the bit clear in
// interrupt_valid and the kernel on its architected default. A non-zero value
// that is not a PPI is a different thing entirely and is worth saying out loud.
static void
arch_acpi_set_timer_gsiv(uint32 index, uint32 gsiv)
{
	if (gsiv == 0)
		return;

	if (!arch_acpi_gsiv_is_ppi(gsiv)) {
		dprintf("acpi: gtdt %s timer gsiv %" B_PRIu32 " is not a ppi (%d-%d or "
			"%d-%d); ignoring it, the kernel keeps its architected intid\n",
			kGenericTimerIrqNames[index], gsiv, GTDT_PPI_FIRST, GTDT_PPI_LAST,
			GTDT_EXT_PPI_FIRST, GTDT_EXT_PPI_LAST);
		return;
	}

	arm_generic_timer_info &timer = gKernelArgs.arch_args.timer;
	timer.interrupt[index] = gsiv;
	timer.interrupt_valid |= 1 << index;
}


// Record what the GTDT says about the generic timer.
//
// This fills exactly the fields the device-tree path fills, so the kernel needs
// to know nothing about where they came from. Note that this runs *before*
// dtb_init(), and the FDT path only parses a timer node when the struct is still
// untouched -- so on a machine that describes the timer both ways, ACPI wins,
// which is the right way round: firmware that ships a GTDT is describing the
// machine it actually built.
static void
arch_acpi_handle_gtdt(const acpi_gtdt *gtdt)
{
	// The four EL1/EL2 GSIVs below sit at the same offsets in every revision of
	// this table, so their availability is a question of length alone. A table
	// too short to hold them is not a GTDT we can use for anything.
	if (gtdt->header.length < offsetof(acpi_gtdt, counter_read_block_address)) {
		dprintf("acpi: gtdt is only %" B_PRIu32 " bytes (revision %u); too "
			"short to describe the timer interrupts, ignoring it\n",
			gtdt->header.length, gtdt->header.revision);
		return;
	}

	arch_acpi_set_timer_gsiv(ARM_TIMER_IRQ_SEC_PHYS, gtdt->secure_el1_gsiv);
	arch_acpi_set_timer_gsiv(ARM_TIMER_IRQ_PHYS, gtdt->non_secure_el1_gsiv);
	arch_acpi_set_timer_gsiv(ARM_TIMER_IRQ_VIRT, gtdt->virtual_el1_gsiv);
	arch_acpi_set_timer_gsiv(ARM_TIMER_IRQ_HYP_PHYS, gtdt->non_secure_el2_gsiv);

	// The EL2 virtual timer was added in revision 3 (ACPI 6.3). Require both the
	// revision and the length: a revision that predates the field means the
	// bytes belong to the platform timer array that follows, and a table whose
	// length stops short of it is malformed whatever it claims to be.
	if (gtdt->header.revision >= 3
		&& gtdt->header.length >= sizeof(acpi_gtdt)) {
		arch_acpi_set_timer_gsiv(ARM_TIMER_IRQ_HYP_VIRT,
			gtdt->virtual_el2_gsiv);
	}

	// No frequency is carried from here, and it is worth being explicit about
	// why rather than leaving a reader to wonder: the GTDT states no counter
	// frequency. The only frequency it leads to is CNTFID0 in the memory-mapped
	// counter block at CntControlBase, which is a secure-only frame on most
	// platforms -- reading it from the loader would fault or return garbage, and
	// buy nothing, since CNTFRQ_EL0 is what the kernel prefers anyway and is
	// programmed on every machine this has run on. Leaving frequency at zero is
	// the struct's own way of saying "firmware stated none".
	arm_generic_timer_info &timer = gKernelArgs.arch_args.timer;

	dprintf("generic timer from acpi gtdt (revision %u, %" B_PRIu32 " bytes):\n",
		gtdt->header.revision, gtdt->header.length);
	dprintf("  frequency: not stated by this table; kernel uses CNTFRQ_EL0\n");
	dprintf("  counter block: %#" B_PRIx64 "%s\n", gtdt->counter_block_address,
		gtdt->counter_block_address == ACPI_GTDT_ADDRESS_NOT_PROVIDED
			? " (not provided)" : "");
	for (uint32 i = 0; i < ARM_TIMER_IRQ_COUNT; i++) {
		if ((timer.interrupt_valid & (1 << i)) != 0) {
			dprintf("  %s timer interrupt: %" B_PRIu32 "\n",
				kGenericTimerIrqNames[i], timer.interrupt[i]);
		}
	}
	if (timer.interrupt_valid == 0) {
		dprintf("  no usable timer interrupt; the kernel keeps its architected "
			"intids\n");
	}
}


void
arch_handle_acpi()
{
	acpi_spcr *spcr = (acpi_spcr*)acpi_find_table(ACPI_SPCR_SIGNATURE);
	if (spcr != NULL) {
		uart_info &uart = gKernelArgs.arch_args.uart;
		const char *kind = arch_acpi_uart_kind(spcr->interface_type);

		if (kind != NULL)
			strcpy(uart.kind, kind);

		uart.regs.start = spcr->base_address.address;

		// The register file of a 16550 is a few bytes, so any address in the
		// BAR's first page is the device itself. Anything else is a firmware
		// inconsistency, and the BAR is the half of it that is verified.
		uint64 barBase = 0;
		if (arch_acpi_spcr_pci_bar(spcr,
				arch_acpi_uart_reg_shift(spcr->base_address), barBase)) {
			const bool inBar = uart.regs.start >= barBase
				&& uart.regs.start < barBase + B_PAGE_SIZE;
			dprintf("acpi: spcr console %#" B_PRIx64 ", pci %04x:%04x at "
				"%u:%02x:%02x.%u has BAR 0 %#" B_PRIx64 "%s\n",
				(uint64)uart.regs.start, spcr->pci_vendor_id,
				spcr->pci_device_id, spcr->pci_segment, spcr->pci_bus_num,
				spcr->pci_vendor_num, spcr->pci_function_num, barBase,
				inBar ? "" : "; spcr address is not that device, using the BAR");
			if (!inBar)
				uart.regs.start = barBase;
		} else {
			dprintf("acpi: spcr pci check did not confirm a BAR; keeping spcr "
				"console %#" B_PRIx64 "\n", (uint64)uart.regs.start);
		}
		uart.regs.size = B_PAGE_SIZE;
		uart.irq = spcr->gisv;
		uart.clock = spcr->clock;
		uart.reg_shift = arch_acpi_uart_reg_shift(spcr->base_address);

		if (kind != NULL)
			arch_acpi_setup_uart(uart, kind);

		dprintf("discovered uart from acpi: base=%lx, irq=%u, clock=%lu, "
			"reg_shift=%d\n", uart.regs.start, uart.irq, uart.clock,
			uart.reg_shift);
	} else {
		acpi_dbg2 *dbg2 = (acpi_dbg2*)acpi_find_table(ACPI_DBG2_SIGNATURE);
		if (dbg2 != NULL) {
			acpi_dbg2_device_info *info = (acpi_dbg2_device_info*)((char*)dbg2
				+ dbg2->offset_dbg_device_info);
			while (info != (acpi_dbg2_device_info*)((char*)dbg2 + dbg2->header.length)) {
				if (info->port_type == ACPI_DBG2_PORT_TYPE_SERIAL && info->num_addresses > 0) {
					uart_info &uart = gKernelArgs.arch_args.uart;
					const char *kind = arch_acpi_uart_kind(info->port_subtype);

					if (kind != NULL)
						strcpy(uart.kind, kind);

					acpi_gas *base_addr = (acpi_gas*)((char*)info + info->base_addr_offset);
					uint32 *base_size = (uint32*)((char*)info + info->addr_size_offset);

					uart.regs.start = base_addr->address;
					uart.regs.size = *base_size;
					uart.irq = 0;
					uart.clock = 0;
					uart.reg_shift = arch_acpi_uart_reg_shift(*base_addr);

					if (kind != NULL)
						arch_acpi_setup_uart(uart, kind);

					dprintf("discovered uart from dbg2 acpi: base=%lx, "
						"reg_shift=%d\n", uart.regs.start, uart.reg_shift);
					break;
				}

				info = (acpi_dbg2_device_info*)((char*)info + info->length);
			}
		}
	}

	acpi_madt *madt = (acpi_madt*)acpi_find_table(ACPI_MADT_SIGNATURE);
	if (madt != NULL) {
		uint64 gicc_base = 0;
		uint64 gicd_base = 0;
		uint64 gicr_base = 0;
		uint64 gicr_size = 0;
		uint64 its_base = 0;
		uint8 version = 0;

		// Every ITS, in MADT order. The IORT routes each PCI root complex to
		// one of them by its MADT GIC ITS ID, and that need not be the first:
		// c9g.metal-48xl has six and wires no device to the first (#1181).
		// Static for the same reason as gicr_bases below.
		static gic_its_info its_entries[INTC_MAX_ITS];
		uint32 its_count = 0;
		bool reportedTooManyIts = false;

		// Redistributor base addresses collected from the GICC entries, for
		// firmware that describes them per-CPU rather than with a GICR
		// structure. Static rather than automatic: the boot loader's stack is
		// not generous enough to spend half a kilobyte on it.
		static uint64 gicr_bases[SMP_MAX_CPUS];
		uint32 gicr_base_count = 0;
		uint32 pe_count = 0;
		bool reportedTooManyCpus = false;

		// The PMU counter-overflow interrupt (MADT GICC "Performance Interrupt
		// GSIV"). Architecturally identical across every PE in a machine, so
		// the first enabled GICC that states a non-zero value sets it and any
		// later disagreement voids it: a value we cannot trust is worse than
		// none, because the kernel would install the overflow handler on the
		// wrong line. Zero means "firmware did not say", which the kernel
		// treats as "no PMU sampling", not as INTID 0.
		uint32 pmu_gsiv = 0;
		bool pmu_gsiv_valid = true;

		// A subtable is allowed to be the last thing in the table but not to
		// run past its end, and a zero length would never advance: both would
		// otherwise leave this loop reading whatever follows the MADT, or
		// spinning.
		acpi_apic *desc = (acpi_apic*)(madt + 1);
		const char *madt_end = (char*)madt + madt->header.length;
		while ((char*)desc + sizeof(acpi_apic) <= madt_end) {
			if (desc->length == 0) {
				dprintf("acpi: zero-length MADT subtable at offset %ld; "
					"stopping\n", (char*)desc - (char*)madt);
				break;
			}
			if ((char*)desc + desc->length > madt_end) {
				dprintf("acpi: MADT subtable at offset %ld overruns the table; "
					"stopping\n", (char*)desc - (char*)madt);
				break;
			}

			if (desc->type == ACPI_MADT_GIC_INTERFACE) {
				acpi_gic_interface *acpi_gicc = (acpi_gic_interface*)desc;
				if (acpi_gicc->cpu_interface_num == 0)
					gicc_base = acpi_gicc->base_address;

				// Every PE the firmware mentions, whether or not it is enabled
				// and whether or not we have room for it. This is what bounds
				// the kernel's walk across a redistributor window, so it has to
				// count the frames it will step over as well as the ones it
				// will use.
				pe_count++;

				// ACPI does not promise that a disabled CPU's redistributor is
				// even accessible, and we now map and read every base rather
				// than just taking the lowest, so skip the ones firmware says
				// are not there.
				if ((acpi_gicc->flags & ACPI_MADT_GICC_ENABLED) == 0) {
					dprintf("acpi: gicc %u is disabled (flags %#x); skipping "
						"it and its redistributor\n",
						acpi_gicc->cpu_interface_num, acpi_gicc->flags);
					desc = (acpi_apic*)((char*)desc + desc->length);
					continue;
				}

				// Record the PMU overflow GSIV from this enabled GICC. The
				// field is per-PE in the table but the same on every core of a
				// machine; take the first non-zero value and treat any later
				// disagreement as untrustworthy rather than guessing which core
				// is right.
				if (acpi_gicc->performance_gsiv != 0) {
					if (pmu_gsiv == 0)
						pmu_gsiv = acpi_gicc->performance_gsiv;
					else if (pmu_gsiv != acpi_gicc->performance_gsiv)
						pmu_gsiv_valid = false;
				}

				// A CPU we have no room for must not abort the rest of this
				// walk: the entry still has to be stepped over, or the loop
				// never advances and the loader spins here for ever.
				platform_cpu_info* cpu = NULL;
				arch_smp_register_cpu(&cpu);
				if (cpu == NULL) {
					if (!reportedTooManyCpus) {
						dprintf("acpi: the MADT describes more CPUs than this "
							"build supports (%d); ignoring the rest\n",
							SMP_MAX_CPUS);
						reportedTooManyCpus = true;
					}
				} else {
					// cpu->id stays the registration index: the interface
					// number need not be dense, unique or even non-zero.
					cpu->interfaceNumber = acpi_gicc->cpu_interface_num;
					cpu->mpidr = acpi_gicc->mpidr;

					// Firmware may describe the redistributors per-CPU here
					// instead of via a GICR structure. Remember every base:
					// unlike a GICR structure, these are not required to
					// describe one contiguous range.
					if (acpi_gicc->gicr_address != 0
						&& gicr_base_count < SMP_MAX_CPUS) {
						gicr_bases[gicr_base_count++] = acpi_gicc->gicr_address;
						if (gicr_base == 0 || acpi_gicc->gicr_address < gicr_base)
							gicr_base = acpi_gicc->gicr_address;
					}
				}
			} else if (desc->type == ACPI_MADT_GIC_DISTRIBUTOR) {
				acpi_gic_distributor *acpi_gicd = (acpi_gic_distributor*)desc;
				gicd_base = acpi_gicd->base_address;
				version = acpi_gicd->gic_version;
			} else if (desc->type == ACPI_MADT_GIC_ITS) {
				acpi_gic_its *acpi_its = (acpi_gic_its*)desc;
				if (its_base == 0)
					its_base = acpi_its->base_address;
				if (its_count < INTC_MAX_ITS) {
					its_entries[its_count].base = acpi_its->base_address;
					its_entries[its_count].translation_id = acpi_its->its_id;
					its_entries[its_count].reserved = 0;
					its_count++;
				} else if (!reportedTooManyIts) {
					dprintf("acpi: the MADT describes more than %d ITSes; "
						"ignoring the rest\n", INTC_MAX_ITS);
					reportedTooManyIts = true;
				}
			} else if (desc->type == ACPI_MADT_GIC_REDISTRIBUTOR) {
				acpi_gic_redistributor *acpi_gicr
					= (acpi_gic_redistributor*)desc;
				gicr_base = acpi_gicr->base_address;
				gicr_size = acpi_gicr->range_length;
			}
			desc = (acpi_apic*)((char*)desc + desc->length);
		}

		intc_info &intc = gKernelArgs.arch_args.interrupt_controller;
		if (version == 2 && gicc_base != 0 && gicd_base != 0) {
			strcpy(intc.kind, INTC_KIND_GICV2);
			intc.regs1.start = gicd_base;
			intc.regs2.start = gicc_base;

			dprintf("discovered gic from acpi: version=%d, gicd=%lx, gicc=%lx\n",
				version, gicd_base, gicc_base);
		} else if (gicd_base != 0 && gicr_base != 0
				&& (version >= 3 || version == 0)) {
			// A GIC version of 0 means "unspecified"; the presence of
			// redistributors is what actually distinguishes v3 from v2.
			strcpy(intc.kind, INTC_KIND_GICV3);
			intc.regs1.start = gicd_base;
			intc.regs1.size = 0x10000;
			intc.regs2.start = gicr_base;
			intc.regs2.size = gicr_size;
			intc.regs3.start = its_base;
			intc.regs3.size = its_base != 0 ? 0x20000 : 0;

			intc.its_count = its_count;
			for (uint32 i = 0; i < its_count; i++) {
				intc.its[i] = its_entries[i];
				dprintf("discovered gic its from acpi: id %u at %lx\n",
					its_entries[i].translation_id, its_entries[i].base);
			}

			intc.pe_count = pe_count;

			// Publish the PMU overflow GSIV only if every enabled GICC agreed.
			// The kernel installs the PMU sampling overflow handler on exactly
			// this INTID; a zero here disables PMU sampling (the software
			// profiling timer still runs), which is the safe default.
			intc.pmu_gsiv = pmu_gsiv_valid ? pmu_gsiv : 0;

			dprintf("discovered gic from acpi: version=%d, gicd=%lx, "
				"gicr=%lx (size %lx), its=%lx, %u pes\n", version, gicd_base,
				gicr_base, gicr_size, its_base, pe_count);
			dprintf("acpi: pmu overflow gsiv (madt gicc performance interrupt) "
				"= %u%s\n", intc.pmu_gsiv,
				pmu_gsiv_valid ? "" : " (giccs disagreed; pmu sampling off)");

			arch_acpi_set_gicr_regions(intc, gicr_bases, gicr_base_count,
				version);
		}
	}

	// What firmware says about the generic timer. Nothing here is required: the
	// kernel has architected INTIDs to fall back on, and every platform measured
	// agrees with them -- which is exactly why a GSIV is only installed once it
	// has been checked, rather than trusted for being present.
	acpi_gtdt *gtdt = (acpi_gtdt*)acpi_find_table(ACPI_GTDT_SIGNATURE);
	if (gtdt != NULL)
		arch_acpi_handle_gtdt(gtdt);

	// Without a device tree there is no "enable-method" property to consult,
	// so the only indication that secondary CPUs can be started via PSCI --
	// and whether to use SMC or HVC -- is the FADT's ARM_BOOT_ARCH field.
	acpi_fadt *fadt = (acpi_fadt*)acpi_find_table(ACPI_FADT_SIGNATURE);
	if (fadt != NULL && fadt->header.length > offsetof(acpi_fadt, minor_version)
		&& (fadt->arm_boot_arch & ACPI_FADT_ARM_PSCI_COMPLIANT) != 0) {
		bool useHvc = (fadt->arm_boot_arch & ACPI_FADT_ARM_PSCI_USE_HVC) != 0;
		arch_smp_set_psci_conduit(useHvc);

		dprintf("discovered psci from acpi: conduit=%s\n",
			useHvc ? "hvc" : "smc");
	}
}
