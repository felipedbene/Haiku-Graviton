/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */

/*!	Opens the thread pointer site table of an arm64 kernel add-on.

	The kernel's thread pointer accessors record each MRS/MSR of TPIDR_EL1 in
	the "arm64_tpidr_sites" section (headers/private/kernel/arch/arm64/
	arch_tpidr.h). This object is linked first and tpidr_sites_end.S last, so
	their labels bracket the table the linker builds from every object in
	between, the way crtbegin/crtend bracket .ctors. The kernel ELF loader looks
	the two labels up and rewrites the sites on a VHE host.
*/

	.section arm64_tpidr_sites, "a"
	.balign 4
	.globl arm64_tpidr_sites_begin
	.type arm64_tpidr_sites_begin, %object
arm64_tpidr_sites_begin:
