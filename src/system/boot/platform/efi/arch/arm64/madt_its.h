/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef EFI_ARM64_MADT_ITS_H
#define EFI_ARM64_MADT_ITS_H


#include <stddef.h>
#include <stdint.h>


// Every GIC ITS structure (type 0xf) in an ACPI MADT, in table order. The
// loader hands this list to the kernel (intc_info.its[]), which brings up an
// ITS per entry and routes each device to the one the IORT names by its GIC
// ITS ID. Keeping only the first entry is exactly #1181: c9g.metal-48xl has
// six ITSes and wires no device to the first. Pure, and reads the raw table
// with explicit little-endian offsets, so graviton/scripts/haiku-iort-selftest
// compiles it on the build host against the dumped c9g.metal MADT.


struct madt_its_entry {
	uint64_t	base;
	uint32_t	translation_id;
};


static const size_t kMadtSubtableStart = 44;
	// ACPI header (36), local interrupt controller address (4), flags (4)
static const uint8_t kMadtGicIts = 0xf;
static const size_t kMadtGicItsLength = 20;


static inline uint64_t
madt_its_read_le(const uint8_t* p, int bytes)
{
	uint64_t value = 0;
	for (int i = bytes - 1; i >= 0; i--)
		value = (value << 8) | p[i];
	return value;
}


// Fills out[] with up to `max` ITS entries and returns how many it found in
// total (which may exceed max: the caller reports the excess). Stops, like the
// rest of the loader's MADT walk, at a zero-length subtable or one that
// overruns the table.
static inline uint32_t
madt_collect_its(const uint8_t* madt, size_t length, madt_its_entry* out,
	uint32_t max)
{
	if (madt == NULL || length < kMadtSubtableStart)
		return 0;

	const uint32_t tableLength = (uint32_t)madt_its_read_le(madt + 4, 4);
	if (tableLength < length)
		length = tableLength;

	uint32_t found = 0;
	size_t at = kMadtSubtableStart;
	while (at + 2 <= length) {
		const uint8_t type = madt[at];
		const uint8_t subLength = madt[at + 1];
		if (subLength == 0 || at + subLength > length)
			break;

		if (type == kMadtGicIts && subLength >= kMadtGicItsLength) {
			if (found < max) {
				out[found].translation_id
					= (uint32_t)madt_its_read_le(madt + at + 4, 4);
				out[found].base = madt_its_read_le(madt + at + 8, 8);
			}
			found++;
		}

		at += subLength;
	}

	return found;
}


#endif	// EFI_ARM64_MADT_ITS_H
