/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	Moves the current-thread pointer from TPIDR_EL1 to TPIDR_EL2 on a VHE host.

	See arch_tpidr.h for the scheme. This is the "alternatives" approach Linux
	uses for the same register on VHE (an MRS of TPIDR_EL1 rewritten to TPIDR_EL2
	once the CPU feature is known), reimplemented here for the one pair of
	instructions DeBeOS needs: there is no per-access branch, and at EL1 the
	instructions stay as they were compiled.
*/


#include <arch/arm64/arch_tpidr.h>

#include <KernelExport.h>

#include <arch/cpu.h>
#include <elf.h>
#include <elf_priv.h>


//#define TRACE_ARM64_TPIDR
#ifdef TRACE_ARM64_TPIDR
#	define TRACE(x...) dprintf("arm64 tpidr: " x)
#else
#	define TRACE(x...) ;
#endif


// The site table of the kernel image itself (src/system/ldscripts/arm64/
// kernel.ld).
extern "C" const int32 __arm64_kernel_tpidr_sites_begin[]
	__attribute__((visibility("hidden")));
extern "C" const int32 __arm64_kernel_tpidr_sites_end[]
	__attribute__((visibility("hidden")));


// MRS/MSR with the Rt field (bits 4:0) masked out. The rest of the encoding is
// op0:op1:CRn:CRm:op2 (ARM DDI 0487, C5.2.4 TPIDR_EL1 = 3,0,13,0,4 and
// D23.2.177 TPIDR_EL2 = 3,4,13,0,2) and the L (read) bit.
static const uint32 kRtMask = 0x1f;
static const uint32 kMrsTpidrEl1 = 0xd538d080;
static const uint32 kMsrTpidrEl1 = 0xd518d080;
static const uint32 kMrsTpidrEl2 = 0xd53cd040;
static const uint32 kMsrTpidrEl2 = 0xd51cd040;


static bool sInEL2 = false;
static int32 sKernelPatchDone = 0;

// Kept for the report in arm64_tpidr_report(), which runs once dprintf works.
static int32 sKernelSites = 0;
static int32 sKernelBadSites = 0;
static uint32* sKernelFirstBadSite = NULL;


static inline uint32*
site_address(const int32* record)
{
	return (uint32*)((addr_t)record + *record);
}


static inline bool
replacement_for(uint32 instruction, uint32* _replacement)
{
	uint32 rt = instruction & kRtMask;
	switch (instruction & ~kRtMask) {
		case kMrsTpidrEl1:
			*_replacement = kMrsTpidrEl2 | rt;
			return true;
		case kMsrTpidrEl1:
			*_replacement = kMsrTpidrEl2 | rt;
			return true;
		case kMrsTpidrEl2:
		case kMsrTpidrEl2:
			// already patched
			*_replacement = instruction;
			return true;
	}
	return false;
}


/*!	Checks every site first and patches only if all of them are what the
	compiler was asked to emit, so an image is never left half-converted.
	Returns the number of sites, or -1 if one of them is not an MRS/MSR of
	TPIDR_EL1 (*_badSite is then set to it).
*/
static int32
patch_sites(const int32* begin, const int32* end, uint32** _badSite)
{
	int32 count = 0;
	for (const int32* record = begin; record < end; record++, count++) {
		uint32 replacement = 0;
		if (!replacement_for(*site_address(record), &replacement)) {
			*_badSite = site_address(record);
			return -1;
		}
	}

	if (count == 0)
		return 0;

	for (const int32* record = begin; record < end; record++) {
		uint32* site = site_address(record);
		uint32 replacement = 0;
		replacement_for(*site, &replacement);
		*(volatile uint32*)site = replacement;
	}

	// Make the new instructions visible to instruction fetch on every CPU:
	// clean to the point of unification, then invalidate the I-cache lines
	// (both broadcast to the inner shareable domain), as arch_cpu_sync_icache()
	// does for one range. The sites are scattered, so it is done per site.
	for (const int32* record = begin; record < end; record++) {
		asm volatile("dc cvau, %0" : : "r"(site_address(record)) : "memory");
	}
	asm volatile("dsb ish" : : : "memory");
	for (const int32* record = begin; record < end; record++) {
		asm volatile("ic ivau, %0" : : "r"(site_address(record)) : "memory");
	}
	asm volatile("dsb ish\n\tisb" : : : "memory");

	return count;
}


bool
arm64_thread_pointer_in_el2(void)
{
	return sInEL2;
}


/*!	Runs on every CPU from arch_cpu_preboot_init_percpu(), before
	thread_preboot_init_percpu() writes the first thread pointer. The boot CPU
	patches the kernel image while the others wait, so no CPU executes a site
	in the middle of the rewrite.

	This depends on the boot loader mapping kernel text writable
	(DefaultCodeAttribute in src/system/boot/platform/efi/arch/arm64/arch_mmu.h
	has no AP bits); elf_init() write-protects it only later. If the loader
	ever maps it read-only, the first store in patch_sites() faults here, before
	VBAR or dprintf() are set up: a silent hang on VHE hosts only.
*/
void
arm64_tpidr_patch_kernel(int cpu)
{
	bool atEL2 = (READ_SPECIALREG(CurrentEL) >> 2) == 2;

	if (cpu == 0) {
		if (atEL2) {
			// The loader only stays at EL2 with HCR_EL2.E2H set (arch_start.cpp
			// drops a non-VHE EL2 to EL1), so EL2 here means a VHE host.
			uint32* badSite = NULL;
			int32 count = patch_sites(__arm64_kernel_tpidr_sites_begin,
				__arm64_kernel_tpidr_sites_end, &badSite);
			if (count < 0) {
				// Leave everything on TPIDR_EL1. That still works, it just does
				// not free TPIDR_EL1 for a guest; arm64_tpidr_report() says so.
				sKernelBadSites = 1;
				sKernelFirstBadSite = badSite;
			} else {
				sKernelSites = count;
				sInEL2 = true;
			}
		}
		__atomic_store_n(&sKernelPatchDone, 1, __ATOMIC_RELEASE);
	} else {
		while (__atomic_load_n(&sKernelPatchDone, __ATOMIC_ACQUIRE) == 0)
			asm volatile("yield");
		// Discard anything this CPU fetched before the rewrite.
		asm volatile("isb" : : : "memory");
	}

	if (sInEL2) {
		// Neither register holds anything the kernel needs yet. Start both from
		// zero, so TPIDR_EL1 is demonstrably unused from here on.
		WRITE_SPECIALREG(TPIDR_EL2, 0);
		WRITE_SPECIALREG(TPIDR_EL1, 0);
	}
}


/*!	Counts the MRS/MSR of TPIDR_EL1 left in [start, start + size). Kernel add-on
	text and read-only data share one segment and are only scanned for these
	two exact encodings, which constant data is very unlikely to contain.
*/
static int32
count_el1_accesses(addr_t start, size_t size, uint32** _first)
{
	int32 count = 0;
	const uint32* end = (const uint32*)(start + (size & ~(size_t)3));
	for (const uint32* word = (const uint32*)start; word < end; word++) {
		uint32 masked = *word & ~kRtMask;
		if (masked != kMrsTpidrEl1 && masked != kMsrTpidrEl1)
			continue;
		if (count++ == 0)
			*_first = (uint32*)word;
	}
	return count;
}


status_t
arm64_tpidr_patch_image(struct elf_image_info* image, addr_t begin, addr_t end)
{
	if (!sInEL2)
		return B_OK;

	if (begin != 0 && end != 0) {
		uint32* badSite = NULL;
		int32 count = patch_sites((const int32*)begin, (const int32*)end,
			&badSite);
		if (count < 0) {
			dprintf("arm64: add-on \"%s\": thread pointer site %p is not an "
				"MRS/MSR of TPIDR_EL1 (%#" B_PRIx32 "), refusing to load it\n",
				image->name, badSite, *badSite);
			return B_BAD_DATA;
		}
		TRACE("%s: %" B_PRId32 " sites\n", image->name, count);
	}

	// Whatever still names TPIDR_EL1 now was not recorded: an add-on built
	// without the arm64 kernel add-on glue (before #1162, or out of tree), or
	// an access that bypasses arch_thread.h. At EL2 it would read zero and the
	// first use would fault, so refuse the image instead.
	uint32* first = NULL;
	int32 left = count_el1_accesses(image->text_region.start,
		image->text_region.size, &first);
	if (left > 0) {
		dprintf("arm64: add-on \"%s\" has %" B_PRId32 " thread pointer "
			"access%s not in its site table (first at %p); refusing to load it "
			"on a VHE host. Rebuild it with the arm64 kernel add-on glue.\n",
			image->name, left, left == 1 ? "" : "es", first);
		return B_BAD_DATA;
	}

	return B_OK;
}


void
arm64_tpidr_report(void)
{
	if (sKernelBadSites != 0) {
		dprintf("arm64: kernel thread pointer site %p is not an MRS/MSR of "
			"TPIDR_EL1 (%#" B_PRIx32 "); keeping the thread pointer in "
			"TPIDR_EL1\n", sKernelFirstBadSite, *sKernelFirstBadSite);
	} else if (sInEL2) {
		dprintf("arm64: VHE host, thread pointer in TPIDR_EL2 (%" B_PRId32
			" kernel sites patched)\n", sKernelSites);
	} else {
		dprintf("arm64: thread pointer in TPIDR_EL1\n");
	}
}
