/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	arm64_hyp_check -- checks the arm64 EL2 host state on every CPU (#1162).

	usage: arm64_hyp_check [state | selftest | all]

	state     reads the per-CPU registers the hypervisor work depends on and
	          checks them against what the kernel is meant to have set.
	selftest  runs the guest-exit vector table self-test on every CPU (EL2).
	all       both (default).

	Prints one line per CPU and a PASS/FAIL verdict per check; the exit status
	is 0 only if every check passed, 2 if the kernel lacks the conduit.
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <OS.h>

#include <arm64_hyp_syscalls.h>
#include <syscalls.h>


static int sFailures = 0;


static void
verdict(const char* what, bool ok)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		sFailures++;
}


// The Graviton cores, all affected by erratum 4118414 (arch_errata.cpp has
// Linux's full list). Any other Arm Ltd. part is reported, not judged. Of the
// other implementers only NVIDIA Olympus and Microsoft Cobalt 100 are
// affected; the workaround must stay off on the rest.
static int
tlbi_erratum_expected(uint64 midr)
{
	uint32 implementer = (midr >> 24) & 0xff;
	uint32 part = (midr >> 4) & 0xfff;
	if ((implementer == 0x4e && part == 0x010)
		|| (implementer == 0x6d && part == 0xd49)) {
		return 1;
	}
	if (implementer != 0x41)
		return 0;
	switch ((midr >> 4) & 0xfff) {
		case 0xd0c:		// Neoverse-N1, Graviton2
		case 0xd40:		// Neoverse-V1, Graviton3
		case 0xd4f:		// Neoverse-V2, Graviton4
			return 1;
	}
	return -1;
}


static int
check_state()
{
	arm64_hyp_user_state* state
		= (arm64_hyp_user_state*)calloc(1, sizeof(arm64_hyp_user_state));
	status_t status = _kern_generic_syscall(ARM64_HYP_SYSCALLS,
		ARM64_HYP_SYSCALL_GET_STATE, state, sizeof(*state));
	if (status != B_OK) {
		fprintf(stderr, "arm64_hyp GET_STATE: %s\n", strerror(status));
		return 2;
	}

	bool el2 = state->cpus[0].current_el == 2;
	bool threadOk = true, el1Free = true, vbarOk = true, timerOk = true,
		gicOk = true, erratumOk = true, erratumJudged = true;
	// EL0VCTEN | EL1PCTEN | EL1PCEN, and EL0PCTEN/EL0VTEN/EL0PTEN clear.
	const uint64 kCnthctlMask = 0xf03, kCnthctlWant = 0xc02;
	for (uint32 i = 0; i < state->cpu_count; i++) {
		const arm64_hyp_user_cpu_state& c = state->cpus[i];
		printf("cpu %2" B_PRIu32 ": EL%" B_PRIu32 " midr %#" B_PRIx64
			" thread %#" B_PRIx64 " tpidr_el1 %#" B_PRIx64 " tpidr_el2 %#"
			B_PRIx64 " vbar %#" B_PRIx64 "\n",
			c.cpu, c.current_el, c.midr, c.current_thread, c.tpidr_el1,
			c.tpidr_el2, c.vbar);
		uint64 holder = el2 ? c.tpidr_el2 : c.tpidr_el1;
		if (c.current_thread == 0 || holder != c.current_thread)
			threadOk = false;
		if (el2 && c.tpidr_el1 != 0)
			el1Free = false;
		if (c.vbar != c.host_vectors)
			vbarOk = false;
		printf("        cnthctl_el2 %#" B_PRIx64 " cntvoff_el2 %#" B_PRIx64
			" icc_sre_el2 %#" B_PRIx64 " icc_sre_el1 %#" B_PRIx64
			" guest cntkctl %#" B_PRIx64 " tlbi_erratum %" B_PRIu32
			" ich_hcr_el2 %#" B_PRIx64 "\n",
			c.cnthctl_el2, c.cntvoff_el2, c.icc_sre_el2, c.icc_sre_el1,
			c.cntkctl_el1, c.tlbi_erratum, c.ich_hcr_el2);
		if (el2 && ((c.cnthctl_el2 & kCnthctlMask) != kCnthctlWant
				|| c.cntvoff_el2 != 0)) {
			timerOk = false;
		}
		if (el2 && ((c.icc_sre_el2 & 0x9) != 0x9 || c.ich_hcr_el2 != 0))
			gicOk = false;
		int expected = tlbi_erratum_expected(c.midr);
		if (expected < 0)
			erratumJudged = false;
		else if ((int)c.tlbi_erratum != expected)
			erratumOk = false;
	}

	printf("%" B_PRIu32 " CPUs at EL%" B_PRIu32 "\n", state->cpu_count,
		state->cpus[0].current_el);
	verdict(el2 ? "TPIDR_EL2 holds the current thread on every CPU"
		: "TPIDR_EL1 holds the current thread on every CPU", threadOk);
	if (el2)
		verdict("TPIDR_EL1 is unused (0) on every CPU", el1Free);
	verdict("VBAR holds the host vector table on every CPU", vbarOk);
	if (el2) {
		verdict("CNTHCTL_EL2 = EL0VCTEN|EL1PCTEN|EL1PCEN, CNTVOFF_EL2 = 0",
			timerOk);
		verdict("ICC_SRE_EL2.SRE and .Enable set, ICH_HCR_EL2 = 0", gicOk);
	}
	if (erratumJudged) {
		verdict(state->cpus[0].tlbi_erratum
			? "erratum 4118414 workaround active (affected core)"
			: "erratum 4118414 workaround inert (unaffected core)", erratumOk);
	} else {
		printf("INFO: erratum 4118414 workaround %s on MIDR %#" B_PRIx64
			" (not a Graviton core; see arch_errata.cpp)\n",
			state->cpus[0].tlbi_erratum ? "active" : "inert",
			state->cpus[0].midr);
	}

	free(state);
	return 0;
}


static int
check_selftest()
{
	arm64_hyp_user_selftest* result
		= (arm64_hyp_user_selftest*)calloc(1, sizeof(arm64_hyp_user_selftest));
	status_t status = _kern_generic_syscall(ARM64_HYP_SYSCALLS,
		ARM64_HYP_SYSCALL_VECTOR_SELFTEST, result, sizeof(*result));
	if (status == B_NOT_SUPPORTED) {
		printf("SKIP: vector self-test (not running at EL2)\n");
		free(result);
		return 0;
	}
	if (status != B_OK) {
		fprintf(stderr, "arm64_hyp VECTOR_SELFTEST: %s\n", strerror(status));
		return 2;
	}

	uint32 passed = 0;
	for (uint32 i = 0; i < result->cpu_count; i++) {
		const arm64_hyp_user_cpu_selftest& c = result->cpus[i];
		printf("cpu %2" B_PRIu32 ": steps %#" B_PRIx32 "/%#x brk esr %#"
			B_PRIx64 " vbar installed %#" B_PRIx64 " restored %#" B_PRIx64
			" %" B_PRIu64 " ns\n", c.cpu, c.passed, ARM64_HYP_TEST_ALL,
			c.brk_esr, c.vbar_installed, c.vbar_restored, c.nanoseconds);
		if (c.passed == ARM64_HYP_TEST_ALL)
			passed++;
	}
	printf("guest table %#" B_PRIx64 ", host table %#" B_PRIx64 ", %" B_PRIu64
		" exceptions forwarded\n", result->guest_table, result->host_table,
		result->forwarded);

	char what[128];
	snprintf(what, sizeof(what), "vector self-test on %" B_PRIu32 "/%" B_PRIu32
		" CPUs", passed, result->cpu_count);
	verdict(what, passed == result->cpu_count && passed >= 2);
	verdict("one forwarded exception per CPU",
		result->forwarded == result->cpu_count);

	free(result);
	return 0;
}


int
main(int argc, char** argv)
{
	const char* what = argc > 1 ? argv[1] : "all";
	int rc = 0;
	if (strcmp(what, "state") == 0 || strcmp(what, "all") == 0)
		rc |= check_state();
	if (strcmp(what, "selftest") == 0 || strcmp(what, "all") == 0)
		rc |= check_selftest();
	if (rc != 0)
		return 2;
	return sFailures == 0 ? 0 : 1;
}
