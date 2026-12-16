/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef ARCH_ARM64_GICV3_ITS_TABLE_H
#define ARCH_ARM64_GICV3_ITS_TABLE_H


#include <stddef.h>
#include <stdint.h>


// Geometry of the ITS device table, from what GITS_TYPER and GITS_BASER
// report. Pure arithmetic, so graviton/scripts/haiku-iort-selftest can check
// it on the build host.
//
// The table has to cover every DeviceID the fabric can present, which can be
// wider than 16 bits (c8g.metal-24xl: Devbits 20, IDs from 0x30000). A flat
// table for 20 bits of 8-byte entries is 8 MiB of contiguous memory, so above
// kItsFlatDeviceTableLimit a two-level (indirect) table is used where the ITS
// supports it: a level-1 array of 8-byte pointers, each naming one
// granule-sized level-2 page that is allocated when a device in its range is
// first mapped. Small tables stay flat, so an ITS with 16 DeviceID bits (the
// Nitro c7g/c8g/c9g.large) gets exactly the table it always had. Metal ITSes
// are wider and do NOT keep the old table: c7g.metal has Devbits 18 (2 MiB
// flat), c8g.metal-24xl has Devbits 20 (8 MiB flat).
//
// The granule is whatever the ITS accepts in GITS_BASER, not a fixed 64K.
// Every metal booted so far accepted the 4K granule it advertises
// ("device table: two-level, ... granule 4096"): c7g.metal and c8g.metal-24xl
// in graviton/evidence/1172, and all six ITSes of c9g.metal-48xl (Devbits 20,
// like c8g.metal-24xl) in graviton/evidence/1180. So c7g.metal gets one 4 KiB
// level-1 page, and c8g.metal-24xl and each c9g.metal-48xl ITS a 16 KiB
// level-1 array. Each level-2 page
// is then 4 KiB, 512 DeviceIDs, and costs 8 KiB of contiguous memory
// (allocate_its_table() over-allocates by the alignment); c8g.metal-24xl's
// DeviceIDs 0x30000-0x3ffff need at most 128 of them, 1 MiB. Linux uses 64K
// pages on the same ITS ("psz 64K") only because it asks for 64K first. If
// Indirect is refused the table is flat instead: 2 MiB (c7g.metal) or, at 4K,
// the 256-granule clamp of 1 MiB and 17 DeviceID bits (c8g.metal-24xl).

static const uint32_t kItsMaxDeviceTableBits = 24;
	// Devbits can be 32; nothing on a PCI fabric needs more than 24, and 24 bits
	// keeps even a flat fallback or a level-1 array small.
static const size_t kItsFlatDeviceTableLimit = 1024 * 1024;
static const uint32_t kItsMaxTablePages = 256;
	// GITS_BASER.Size is 8 bits: at most 256 granules.
static const uint32_t kItsLevel1EntrySize = 8;
static const uint64_t kItsLevel1Valid = 1ull << 63;


struct its_device_table_plan {
	bool		indirect;
	uint32_t	bits;			// DeviceID bits the table can index
	size_t		bytes;			// size of the table GITS_BASER points at
	uint32_t	pages;			// that size in granules (GITS_BASER.Size + 1)
	uint32_t	level2Entries;	// device entries per level-2 page (indirect)
};


static inline uint32_t
its_floor_log2(uint64_t value)
{
	uint32_t bits = 0;
	while (bits < 63 && ((uint64_t)1 << (bits + 1)) <= value)
		bits++;
	return bits;
}


// deviceIDBits is GITS_TYPER.Devbits + 1, entrySize GITS_BASER.Entry_Size + 1,
// granule the page size in bytes. indirectAllowed is whether to try a two-level
// table (the ITS may still refuse it, in which case ask again with false).
static inline its_device_table_plan
its_plan_device_table(uint32_t deviceIDBits, uint32_t entrySize,
	size_t granule, bool indirectAllowed)
{
	its_device_table_plan plan = {};
	uint32_t bits = deviceIDBits;
	if (bits > kItsMaxDeviceTableBits)
		bits = kItsMaxDeviceTableBits;
	if (entrySize == 0 || granule < entrySize)
		return plan;

	const uint64_t flatBytes = ((uint64_t)1 << bits) * entrySize;
	const uint64_t maxBytes = (uint64_t)kItsMaxTablePages * granule;

	if (indirectAllowed && flatBytes > kItsFlatDeviceTableLimit
		&& flatBytes > granule) {
		const uint32_t perPage = (uint32_t)(granule / entrySize);
		const uint64_t level1Entries
			= (((uint64_t)1 << bits) + perPage - 1) / perPage;
		uint64_t bytes = level1Entries * kItsLevel1EntrySize;
		if (bytes > maxBytes)
			bytes = maxBytes;
		plan.indirect = true;
		plan.level2Entries = perPage;
		plan.pages = (uint32_t)((bytes + granule - 1) / granule);
		plan.bytes = (size_t)plan.pages * granule;
		const uint64_t level1Capacity = plan.bytes / kItsLevel1EntrySize;
		const uint32_t capacityBits = its_floor_log2(level1Capacity * perPage);
		plan.bits = capacityBits < bits ? capacityBits : bits;
		return plan;
	}

	uint64_t bytes = flatBytes;
	if (bytes > maxBytes)
		bytes = maxBytes;
	plan.pages = (uint32_t)((bytes + granule - 1) / granule);
	plan.bytes = (size_t)plan.pages * granule;
	const uint32_t capacityBits = its_floor_log2(plan.bytes / entrySize);
	plan.bits = capacityBits < bits ? capacityBits : bits;
	return plan;
}


#endif	// ARCH_ARM64_GICV3_ITS_TABLE_H
