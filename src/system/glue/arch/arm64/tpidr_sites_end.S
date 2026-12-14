/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */

/*!	Closes the thread pointer site table of an arm64 kernel add-on; see
	tpidr_sites_begin.S.
*/

	.section arm64_tpidr_sites, "a"
	.balign 4
	.globl arm64_tpidr_sites_end
	.type arm64_tpidr_sites_end, %object
arm64_tpidr_sites_end:
