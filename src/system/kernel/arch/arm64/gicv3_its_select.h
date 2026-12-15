/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef ARCH_ARM64_GICV3_ITS_SELECT_H
#define ARCH_ARM64_GICV3_ITS_SELECT_H


#include <stdint.h>


// Which ITS a device's MSIs go to. Pure, so graviton/scripts/haiku-iort-selftest
// can check it on the build host against dumped firmware tables.
//
// The ITS a requester's writes reach is fixed by the fabric, and the firmware
// describes it: the IORT walk from the requester's root complex ends at an ITS
// group whose first GIC ITS Identifier is the MADT GIC ITS ID ("translation
// ID") of that ITS (Arm DEN 0049 3.1.1.1; Linux iort_dev_find_its_id() and
// its_pmsi/its_pci lookups by that ID). An MSI programmed with another ITS's
// doorbell is never translated: on c9g.metal-48xl the six ITSes are 2, 3, 4,
// 5, 8 and 11, segment 2 (ENA) is wired to ITS 4 and segment 3 (NVMe) to ITS
// 3, and the first ITS, which DeBeOS used to program alone, serves no device
// (#1181).
//
// translationIDs are the IDs of the ITSes that came up, in MADT order.
// wantedID is the IORT's answer, or kItsAnyTranslationID when there is none (no
// IORT, device tree, a requester the IORT does not map). Returns the index of
// the ITS to use, or -1 when the IORT names an ITS that is not among them.
//
// With a single ITS the answer is always that ITS, whatever the IORT says,
// because that is exactly what every single-ITS machine (Nitro, c7g.metal,
// c8g.metal-24xl) has always done and works on: a mismatched ID there is a
// firmware quirk not worth losing MSIs over.

static const uint32_t kItsAnyTranslationID = 0xffffffff;


static inline int32_t
its_select_unit(const uint32_t* translationIDs, uint32_t count,
	uint32_t wantedID)
{
	if (count == 0)
		return -1;
	if (count == 1 || wantedID == kItsAnyTranslationID)
		return 0;

	for (uint32_t i = 0; i < count; i++) {
		if (translationIDs[i] == wantedID)
			return (int32_t)i;
	}

	return -1;
}


#endif	// ARCH_ARM64_GICV3_ITS_SELECT_H
