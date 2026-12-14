/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_ARM64_ARCH_TPIDR_H_
#define _KERNEL_ARCH_ARM64_ARCH_TPIDR_H_


/*!	Which system register holds the current Thread*.

	The kernel keeps the current thread in TPIDR_EL1 when it runs at EL1 (a
	Nitro VM) and in TPIDR_EL2 when it runs at EL2 as a VHE host (bare metal).
	Under VHE, TPIDR_EL1 is not redirected: it is the register a guest's EL1
	owns, so the host must not keep its own state there (#1162). Linux makes the
	same choice for its per-CPU offset (arch/arm64 "this_cpu" accessors switch
	from TPIDR_EL1 to TPIDR_EL2 through an alternative on VHE hosts).

	Every instruction that reads or writes the register is emitted as
	"mrs/msr ..., TPIDR_EL1" and its address is recorded, as a 32-bit offset
	relative to the record, in the "arm64_tpidr_sites" section. On a VHE host
	the records are walked once per image and each instruction is rewritten to
	use TPIDR_EL2, so the accessor stays a single MRS with no branch:
	 - the kernel image, in arch_cpu_preboot_init_percpu() on the boot CPU,
	   before the first thread pointer is written;
	 - each kernel add-on (preloaded or loaded later), by the ELF loader while
	   its text is still writable. Add-ons find their table through the
	   arm64_tpidr_sites_begin/_end labels that the arm64 kernel add-on glue
	   code (src/system/glue/arch/arm64/tpidr_sites_*.S) puts around it.
*/


#define ARM64_TPIDR_SITES_SECTION	"arm64_tpidr_sites"


#ifdef _ASSEMBLER

// Records the address of the instruction that follows the label as a site.
.macro ARM64_TPIDR_SITE label
	.pushsection arm64_tpidr_sites, "a"
	.balign 4
	.long \label - .
	.popsection
.endm

// \reg = the current Thread*
.macro GET_CURRENT_THREAD reg
9999:
	mrs \reg, TPIDR_EL1
	ARM64_TPIDR_SITE 9999b
.endm

#else	// !_ASSEMBLER

#include <SupportDefs.h>


#define ARM64_TPIDR_SITE_RECORD(label)							\
	".pushsection " ARM64_TPIDR_SITES_SECTION ", \"a\"\n"		\
	".balign 4\n"												\
	".long " label " - .\n"										\
	".popsection\n"


struct elf_image_info;

#ifdef __cplusplus
extern "C" {
#endif

/*! True once the kernel image runs with the thread pointer in TPIDR_EL2. */
bool arm64_thread_pointer_in_el2(void);

/*! Rewrites the sites of the kernel image. Called by every CPU, early. */
void arm64_tpidr_patch_kernel(int cpu);

/*! Rewrites the sites of an add-on image whose text is still writable.
	\a begin and \a end are the run-time addresses of the image's
	arm64_tpidr_sites_begin/_end labels, or 0 if it has none. At EL2 the image
	is refused (B_BAD_DATA) if any MRS/MSR of TPIDR_EL1 is left in its text
	afterwards, i.e. it has a thread pointer access that is not recorded.
*/
status_t arm64_tpidr_patch_image(struct elf_image_info* image, addr_t begin,
	addr_t end);

/*! Logs what arm64_tpidr_patch_kernel() did, once dprintf() works. */
void arm64_tpidr_report(void);

#ifdef __cplusplus
}
#endif

#endif	// !_ASSEMBLER


#endif	/* _KERNEL_ARCH_ARM64_ARCH_TPIDR_H_ */
