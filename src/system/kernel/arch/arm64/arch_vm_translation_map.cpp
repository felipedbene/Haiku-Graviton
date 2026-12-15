/*
 * Copyright 2019 Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */


#include <arch/vm_translation_map.h>
#include <boot/kernel_args.h>
#include <string.h>
#include <vm/VMAddressSpace.h>
#include <vm/vm.h>
#include <vm/vm_page.h>

#include "PMAPPhysicalPageMapper.h"
#include "VMSAv8TranslationMap.h"
#include "arm_registers.h"

static char sPhysicalPageMapperData[sizeof(PMAPPhysicalPageMapper)];

// Physical pointer to an empty page table, which is used for break-before-make
// when updating TTBR0_EL1.
static phys_addr_t sEmptyTable;



void
arch_vm_install_empty_table_ttbr0(void)
{
	WRITE_SPECIALREG(TTBR0_EL1, sEmptyTable);
	asm("isb");
}


status_t
arch_vm_translation_map_create_map(bool kernel, VMTranslationMap** _map)
{
	phys_addr_t pt = 0;
	if (kernel) {
		pt = READ_SPECIALREG(TTBR1_EL1) & kTtbrBasePhysAddrMask;
		// Only the boot CPU runs this; the others do the same from
		// arch_cpu_init_percpu() once they enter the kernel proper.
		arm64_install_empty_table_ttbr0_percpu(0);
	}

	*_map = new (std::nothrow) VMSAv8TranslationMap(kernel, pt, 12, 48, 1);

	if (*_map == NULL)
		return B_NO_MEMORY;

	return B_OK;
}


// Replace the EFI loader's records of the physical memory ranges it mapped at
// KERNEL_PMAP_BASE with one record covering the whole window. Those records are
// kernel addresses, so reserve_boot_loader_ranges() reserves them; reserved in
// one piece, the window leaves no hole between RAM ranges for an area created
// before arch_vm_translation_map_init_post_area() -- a debug heap's, say -- to
// land in and keep the "physical map area" from being created.
static void
reserve_physical_map_window(kernel_args* args)
{
	const addr_t windowEnd = KERNEL_PMAP_BASE + (KERNEL_PMAP_SIZE - 1);
	addr_range* ranges = args->virtual_allocated_range;

	uint32 count = 0;
	uint32 insertIndex = UINT32_MAX;
	for (uint32 i = 0; i < args->num_virtual_allocated_ranges; i++) {
		const addr_range range = ranges[i];
		if (range.size == 0)
			continue;
		const addr_t rangeEnd = range.start + (range.size - 1);
		if (range.start >= KERNEL_PMAP_BASE && rangeEnd <= windowEnd)
			continue;
		if (range.start <= windowEnd && rangeEnd >= KERNEL_PMAP_BASE) {
			panic("boot loader range %#" B_PRIx64 " - %#" B_PRIx64 " straddles the "
				"physical map window", range.start, (uint64)rangeEnd);
		}

		if (insertIndex == UINT32_MAX && range.start > windowEnd)
			insertIndex = count;
		ranges[count++] = range;
	}

	if (count >= MAX_VIRTUAL_ALLOCATED_RANGE)
		panic("no room to record the physical map window in the kernel args");
	if (insertIndex == UINT32_MAX)
		insertIndex = count;

	memmove(&ranges[insertIndex + 1], &ranges[insertIndex],
		(count - insertIndex) * sizeof(addr_range));
	ranges[insertIndex].start = KERNEL_PMAP_BASE;
	ranges[insertIndex].size = KERNEL_PMAP_SIZE;
	args->num_virtual_allocated_ranges = count + 1;
}


status_t
arch_vm_translation_map_init(kernel_args* args, VMPhysicalPageMapper** _physicalPageMapper)
{
	reserve_physical_map_window(args);

	// nuke TTBR0 mapping, we use identity mapping in kernel space at KERNEL_PMAP_BASE
	memset((void*) (KERNEL_PMAP_BASE + READ_SPECIALREG(TTBR0_EL1)), 0, B_PAGE_SIZE);

	uint64_t mair = READ_SPECIALREG(MAIR_EL1);
	uint64_t mmfr1 = READ_SPECIALREG(ID_AA64MMFR1_EL1);
	uint64_t mmfr2 = READ_SPECIALREG(ID_AA64MMFR2_EL1);

	ASSERT(VMSAv8TranslationMap::fHwFeature == 0);
	uint64_t hafdbs = ID_AA64MMFR1_HAFDBS(mmfr1);
	if (hafdbs == ID_AA64MMFR1_HAFDBS_AF) {
		VMSAv8TranslationMap::fHwFeature = VMSAv8TranslationMap::HW_ACCESS;
	}
	if (hafdbs == ID_AA64MMFR1_HAFDBS_AF_DBS) {
		VMSAv8TranslationMap::fHwFeature
			= VMSAv8TranslationMap::HW_ACCESS | VMSAv8TranslationMap::HW_DIRTY;
	}
	if (ID_AA64MMFR2_CNP(mmfr2) == ID_AA64MMFR2_CNP_IMPL) {
		VMSAv8TranslationMap::fHwFeature |= VMSAv8TranslationMap::HW_COMMON_NOT_PRIVATE;
	}

	VMSAv8TranslationMap::fMair = mair;

	*_physicalPageMapper = new (&sPhysicalPageMapperData) PMAPPhysicalPageMapper();

	// Create an empty page table for use when we don't want a userspace page table.
	// vm_allocate_early_physical_page() (vm/vm_init.cpp:260) hands back the
	// page as the boot loader left it, so clear it through the physical map
	// before anything can load it into TTBR0: every kernel-team thread runs
	// with this table, and a stale descriptor in it would turn a NULL
	// dereference into an external abort or an access to a random physical
	// address instead of a translation fault (#1167). Linux likewise points
	// TTBR0 at a zero-filled reserved_pg_dir (cpu_set_reserved_ttbr0() in
	// arch/arm64/include/asm/mmu_context.h). The DSB makes the zeroes visible
	// to the table walker before the first TTBR0 write (Arm ARM DDI 0487,
	// translation table walks are ordered after a DSB of the table writes).
	sEmptyTable = vm_allocate_early_physical_page(args) << PAGE_SHIFT;
	memset((void*)(KERNEL_PMAP_BASE + sEmptyTable), 0, B_PAGE_SIZE);
	asm volatile("dsb ishst" ::: "memory");

	return B_OK;
}


// Check for #1167: with the empty table in TTBR0, a stage 1 walk of a low
// address must end in a level 0 translation fault (PAR_EL1.FST 0b000100,
// Arm ARM DDI 0487): with the 4K granule and the 48-bit TTBR0 range the
// loader sets up (TCR_TxSZ(16), boot/platform/efi/arch/arm64/arch_mmu.cpp:115)
// the walk starts at level 0, and an all-zero level 0 table stops it there.
// A fault at a deeper level means a stale table descriptor in the empty
// table, a successful translation means a stale TLB entry or descriptor, and
// an external abort on the walk is taken as a Data Abort at the AT itself.
// Either way the CPU stops here, at boot, instead of on some kernel thread's
// NULL dereference later.
// AT S1E1R may be answered from the TLB, so this is only meaningful after the
// local TLB invalidate in arm64_install_empty_table_ttbr0_percpu(); with no
// valid descriptor in the table, nothing can be cached for these addresses
// afterwards, so the check cannot report a stale hit that is not real.
// Under VHE (HCR_EL2.{E2H,TGE} = {1,1}) AT S1E1R translates in the EL2&0
// regime, whose TTBR0 is the one TTBR0_EL1 writes are redirected to, so the
// check holds at EL1 and EL2.
static void
check_empty_table_ttbr0(int cpu)
{
	const uint64 ttbr0 = READ_SPECIALREG(TTBR0_EL1);
	const uint64 kAddresses[] = { 0, 0x1000, 0x100000000UL, 0x7ffffffff000UL };
	bool ok = (ttbr0 & kTtbrBasePhysAddrMask) == sEmptyTable
		&& (ttbr0 >> 48) == 0;
	uint64 par = 0;
	for (size_t i = 0; ok && i < B_COUNT_OF(kAddresses); i++) {
		// The ISB between AT and the PAR_EL1 read is required for the read to
		// see this AT's result; Linux's __translate_far_to_hpfar()
		// (arch/arm64/kvm/hyp/include/hyp/fault.h) uses the same sequence.
		asm volatile("at s1e1r, %1\n\tisb\n\tmrs %0, par_el1"
			: "=r"(par) : "r"(kAddresses[i]) : "memory");
		ok = (par & PAR_F) != 0
			&& ((par & PAR_FST_MASK) >> PAR_FST_SHIFT) == 0x04;
	}
	dprintf("arm64: cpu %d: empty TTBR0 table %#" B_PRIxPHYSADDR " (TTBR0 %#"
		B_PRIx64 "): %s, last PAR_EL1 %#" B_PRIx64 "\n", cpu, sEmptyTable,
		ttbr0, ok ? "walks end in a level 0 translation fault"
			: "UNEXPECTED walk result", par);
	if (!ok) {
		panic("arm64: cpu %d: empty TTBR0 table does not fault cleanly (#1167)",
			cpu);
	}
}


// Put this CPU on the empty table and drop every TLB entry it still holds for
// the boot loader's identity map. The loader maps its code, data and the EFI
// regions in TTBR0 with global descriptors (DefaultCodeAttribute in
// boot/platform/efi/arch/arm64/arch_mmu.h has no nG bit), and keeps running
// through them after arm64_mmu_setup()'s TLBI, so those entries match under
// every ASID: zeroing the tables does not remove them, and without this they
// would let kernel threads (ASID 0) and user teams (any ASID) reach loader
// and firmware memory at low addresses. Linux removes its global idmap the
// same way: cpu_uninstall_idmap() (arch/arm64/include/asm/mmu_context.h) is
// cpu_set_reserved_ttbr0() followed by local_flush_tlb_all(), which is the
// "dsb nshst; tlbi vmalle1; dsb nsh; isb" below
// (arch/arm64/include/asm/tlbflush.h). Under VHE, TLBI VMALLE1 executed at
// EL2 applies to the EL2&0 regime, so the same sequence works at EL1 and EL2.
// The flush is local on purpose: each CPU calls this for itself, the boot CPU
// from arch_vm_translation_map_create_map() and the others from
// arch_cpu_init_percpu(), before any of them runs a user team.
void
arm64_install_empty_table_ttbr0_percpu(int cpu)
{
	arch_vm_install_empty_table_ttbr0();
	asm volatile(
		"dsb nshst\n\t"
		"tlbi vmalle1\n\t"
		"dsb nsh\n\t"
		"isb" ::: "memory");

	check_empty_table_ttbr0(cpu);
}


status_t
arch_vm_translation_map_init_post_sem(kernel_args* args)
{
	dprintf("arch_vm_translation_map_init_post_sem\n");

	return B_OK;
}


status_t
arch_vm_translation_map_init_post_area(kernel_args* args)
{
	dprintf("arch_vm_translation_map_init_post_area\n");

	// reserve_boot_loader_ranges() has reserved the window (see
	// reserve_physical_map_window()). Drop the reservation and create the area
	// in its place; the area takes over keeping the window allocated, and
	// unreserve_boot_loader_ranges() later finds nothing left to unreserve.
	vm_unreserve_address_range(VMAddressSpace::KernelID(),
		(void*)KERNEL_PMAP_BASE, KERNEL_PMAP_SIZE);

	// Create an area covering the physical map area.
	void* address = (void*) KERNEL_PMAP_BASE;
	area_id area = vm_create_null_area(VMAddressSpace::KernelID(), "physical map area", &address,
		B_EXACT_ADDRESS, KERNEL_PMAP_SIZE, 0);
	if (area < 0) {
		panic("arch_vm_translation_map_init_post_area(): failed to create the physical map "
			"area: %s", strerror(area));
	}

	if (args->arch_args.uart.kind[0] != 0) {
		// debug uart is already mapped by the efi loader
		address = (void*)args->arch_args.uart.regs.start;
		area = vm_create_null_area(VMAddressSpace::KernelID(),
			"debug uart map area", &address, B_EXACT_ADDRESS,
			ROUNDUP(args->arch_args.uart.regs.size, B_PAGE_SIZE), 0);
		if (area < 0) {
			dprintf("arch_vm_translation_map_init_post_area(): failed to create the debug uart "
				"map area: %s\n", strerror(area));
		}
	}

	return B_OK;
}

// TODO: reuse some bits from VMSAv8TranslationMap

static uint64_t page_bits = 12;
static uint64_t tsz = 16;


static uint64_t*
TableFromPa(phys_addr_t pa)
{
	return reinterpret_cast<uint64_t*>(KERNEL_PMAP_BASE + pa);
}


static void
map_page_early(phys_addr_t ptPa, int level, addr_t va, phys_addr_t pa,
	kernel_args* args)
{
	int tableBits = page_bits - 3;
	uint64_t tableMask = (1UL << tableBits) - 1;

	int shift = tableBits * (3 - level) + page_bits;

	int index = (va >> shift) & tableMask;
	uint64_t* pte = &TableFromPa(ptPa)[index];

	if (level == 3) {
		atomic_set64((int64*) pte, pa | 0x3);
		asm("dsb ish");
	} else {
		uint64_t pteVal = atomic_get64((int64*) pte);
		int type = pteVal & 0x3;

		phys_addr_t table;
		if (type == 0x3) {
			table = pteVal & kPteAddrMask;
		} else {
			table = vm_allocate_early_physical_page(args) << page_bits;
			// One line per table page is fine on a small guest, but mapping
			// the vm_page array of a metal box with a 1856 GiB hole between
			// its NUMA nodes pulls 22447 of them (c9g.metal-48xl, #1181): 670
			// KB of serial that pushes the loader and early kernel out of
			// get-console-output's buffer. Keep the first few and then a
			// running count.
			static uint32 sPulledPages = 0;
			sPulledPages++;
			if (sPulledPages <= 8 || (sPulledPages % 4096) == 0) {
				dprintf("early: pulling page %lx (%" B_PRIu32 " so far)\n",
					table, sPulledPages);
			}
			uint64_t* newTableVa = TableFromPa(table);

			if (type == 0x1) {
				int shift = tableBits * (3 - (level + 1)) + page_bits;
				int entrySize = 1UL << shift;

				for (int i = 0; i < (1 << tableBits); i++)
					newTableVa[i] = pteVal + i * entrySize;
			} else {
				memset(newTableVa, 0, 1 << page_bits);
			}

			asm("dsb ish");

			atomic_set64((int64*) pte, table | 0x3);
		}

		map_page_early(table, level + 1, va, pa, args);
	}
}


status_t
arch_vm_translation_map_early_map(kernel_args* args, addr_t va, phys_addr_t pa, uint8 attributes)
{
	int va_bits = 64 - tsz;
	uint64_t va_mask = (1UL << va_bits) - 1;
	ASSERT((va & ~va_mask) == ~va_mask);

	phys_addr_t ptPa = READ_SPECIALREG(TTBR1_EL1) & kTtbrBasePhysAddrMask;
	int level = VMSAv8TranslationMap::CalcStartLevel(va_bits, page_bits);
	va &= va_mask;
	pa |= VMSAv8TranslationMap::GetMemoryAttr(attributes, 0, true);

	map_page_early(ptPa, level, va, pa, args);

	return B_OK;
}


bool
arch_vm_translation_map_is_kernel_page_accessible(addr_t va, uint32 protection)
{
	if (protection & B_KERNEL_WRITE_AREA) {
		asm("at s1e1w, %0" : : "r"((uint64_t) va));
		asm volatile("isb");
		return (READ_SPECIALREG(PAR_EL1) & PAR_F) == 0;
	} else {
		asm("at s1e1r, %0" : : "r"((uint64_t) va));
		asm volatile("isb");
		return (READ_SPECIALREG(PAR_EL1) & PAR_F) == 0;
	}
}
