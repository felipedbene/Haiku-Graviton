/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "IORT.h"

#include <string.h>


// Layout, Arm DEN 0049 (IORT), all little-endian.
static const size_t kHeaderSize = 36;			// standard ACPI table header
static const size_t kNodeCountOffset = 36;
static const size_t kNodeArrayOffset = 40;
static const size_t kMinTableSize = 48;

static const size_t kNodeType = 0;				// uint8
static const size_t kNodeLength = 1;			// uint16
static const size_t kNodeRevision = 3;			// uint8
static const size_t kNodeMappingCount = 8;		// uint32
static const size_t kNodeMappingOffset = 12;	// uint32
static const size_t kNodeHeaderSize = 16;

static const size_t kMappingSize = 20;
static const size_t kMappingInputBase = 0;
static const size_t kMappingIdCount = 4;		// number of IDs minus one
static const size_t kMappingOutputBase = 8;
static const size_t kMappingOutputReference = 12;
static const size_t kMappingFlags = 16;
static const uint32_t kMappingSingle = 1;

enum {
	kNodeItsGroup = 0,
	kNodeNamedComponent = 1,
	kNodeRootComplex = 2,
	kNodeSmmuV1V2 = 3,
	kNodeSmmuV3 = 4,
	kNodePmcg = 5,
};

// ITS group node data
static const size_t kItsGroupCount = 16;		// uint32 number of ITSes
static const size_t kItsGroupIdentifiers = 20;	// uint32[count]

// Root complex node data
static const size_t kRcSegment = 28;			// uint32 PCI Segment Number
static const size_t kRcMinLength = 36;

// SMMUv3 node data
static const size_t kSmmuV3Flags = 24;
static const uint32_t kSmmuV3DeviceIdValid = 1u << 4;	// revision >= 5
static const size_t kSmmuV3EventGsiv = 44;
static const size_t kSmmuV3PriGsiv = 48;
static const size_t kSmmuV3GerrGsiv = 52;
static const size_t kSmmuV3SyncGsiv = 56;
static const size_t kSmmuV3IdMappingIndex = 64;	// revision >= 1
static const size_t kSmmuV3MinLength = 68;

// A legitimate path is RC -> (SMMU) -> ITS; allow some slack, but stop on
// loops in broken firmware.
static const int kMaxHops = 8;


static uint32_t
read32(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
		| ((uint32_t)p[3] << 24);
}


static uint16_t
read16(const uint8_t* p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}


// The node at `offset`, or NULL if its header or its claimed length does not
// fit the table.
static const uint8_t*
node_at(const uint8_t* table, size_t length, size_t offset)
{
	if (offset < kHeaderSize || offset > length
		|| length - offset < kNodeHeaderSize) {
		return NULL;
	}
	const uint8_t* node = table + offset;
	const uint16_t nodeLength = read16(node + kNodeLength);
	if (nodeLength < kNodeHeaderSize || nodeLength > length - offset)
		return NULL;
	return node;
}


// The SMMUv3 mapping that carries the SMMU's own MSIs, which a stream ID must
// not be routed through. Like Linux's iort_get_id_mapping_index(): the index
// field exists from node revision 1; from revision 5 (IORT E.e) the
// DEVICEID_VALID flag says whether it is meaningful, and before that it is
// only meaningful when the SMMU's interrupts are not all wired (if they are,
// the SMMU raises no MSIs of its own). -1 means none. Independently of this,
// map_through() never honours a single mapping on an SMMU node, so a missed
// index cannot collapse every stream onto one DeviceID.
static int64_t
smmu_v3_own_mapping_index(const uint8_t* node)
{
	const uint16_t nodeLength = read16(node + kNodeLength);
	if (node[kNodeRevision] < 1 || nodeLength < kSmmuV3MinLength)
		return -1;

	if (node[kNodeRevision] >= 5) {
		if ((read32(node + kSmmuV3Flags) & kSmmuV3DeviceIdValid) == 0)
			return -1;
	} else if (read32(node + kSmmuV3EventGsiv) != 0
		&& read32(node + kSmmuV3PriGsiv) != 0
		&& read32(node + kSmmuV3GerrGsiv) != 0
		&& read32(node + kSmmuV3SyncGsiv) != 0) {
		return -1;
	}

	const uint32_t index = read32(node + kSmmuV3IdMappingIndex);
	if (index >= read32(node + kNodeMappingCount))
		return -1;
	return index;
}


// Applies the first mapping of `node` that covers `id`. Returns the output ID
// and the offset of the node it leads to.
static int
map_through(const uint8_t* node, uint32_t id, uint32_t* outID,
	uint32_t* outReference)
{
	const uint16_t nodeLength = read16(node + kNodeLength);
	const uint32_t count = read32(node + kNodeMappingCount);
	const uint32_t arrayOffset = read32(node + kNodeMappingOffset);
	if (count == 0)
		return IORT_NO_MAPPING;
	if (arrayOffset < kNodeHeaderSize || arrayOffset > nodeLength
		|| (nodeLength - arrayOffset) / kMappingSize < count) {
		return IORT_BAD_REFERENCE;
	}

	const uint8_t type = node[kNodeType];
	const int64_t skip = type == kNodeSmmuV3
		? smmu_v3_own_mapping_index(node) : -1;

	// A match on the last ID of a range is kept only as a fallback: firmware
	// that wrote "number of IDs" instead of "number minus one" produces
	// adjacent ranges overlapping by one, and the next range is the right one
	// for that ID. Only a range that starts at the ID may replace the
	// fallback; any other later range that also covers it is a conflicting
	// mapping and is ignored, so the fallback stands. That is Linux's rule
	// (drivers/acpi/arm64/iort.c, iort_id_map(): -EAGAIN for the end-of-range
	// match, then with check_overlap set "if (rid_in != map->input_base)
	// return -ENXIO;").
	bool haveFallback = false;
	uint32_t fallbackID = 0;
	uint32_t fallbackReference = 0;

	for (uint32_t i = 0; i < count; i++) {
		if ((int64_t)i == skip)
			continue;

		const uint8_t* map = node + arrayOffset + i * kMappingSize;
		const uint32_t flags = read32(map + kMappingFlags);
		const uint32_t outputBase = read32(map + kMappingOutputBase);
		const uint32_t reference = read32(map + kMappingOutputReference);

		if ((flags & kMappingSingle) != 0) {
			// A single mapping names one output ID and ignores the input: the
			// node's own ID. Linux honours it only on root complex and named
			// component nodes; on an SMMU it is the SMMU's own MSI mapping
			// and must never be applied to the streams passing through.
			if (type != kNodeRootComplex && type != kNodeNamedComponent)
				continue;
			*outID = outputBase;
			*outReference = reference;
			return IORT_OK;
		}

		const uint32_t inputBase = read32(map + kMappingInputBase);
		const uint32_t idCount = read32(map + kMappingIdCount);
		// The range is inclusive: ID Count is the number of IDs minus one.
		if (id < inputBase || (uint64_t)id > (uint64_t)inputBase + idCount)
			continue;
		if (haveFallback && id != inputBase)
			continue;

		if (idCount != 0 && (uint64_t)id == (uint64_t)inputBase + idCount) {
			if (!haveFallback) {
				haveFallback = true;
				fallbackID = outputBase + (id - inputBase);
				fallbackReference = reference;
			}
			continue;
		}

		*outID = outputBase + (id - inputBase);
		*outReference = reference;
		return IORT_OK;
	}

	if (haveFallback) {
		*outID = fallbackID;
		*outReference = fallbackReference;
		return IORT_OK;
	}

	return IORT_NO_MAPPING;
}


// The first GIC ITS Identifier of an ITS group node, which is what Linux uses
// (iort_dev_find_its_id(), index 0), or IORT_ITS_ID_NONE. node_at() has already
// checked that the node's claimed length fits the table.
static uint32_t
its_group_first_id(const uint8_t* node)
{
	const uint16_t nodeLength = read16(node + kNodeLength);
	if (nodeLength < kItsGroupIdentifiers + 4
		|| read32(node + kItsGroupCount) == 0) {
		return IORT_ITS_ID_NONE;
	}
	return read32(node + kItsGroupIdentifiers);
}


int
iort_map_pci_rid(const uint8_t* table, size_t length, uint32_t segment,
	uint32_t requesterID, uint32_t* deviceID, uint32_t* itsGroupOffset,
	uint32_t* itsID)
{
	if (table == NULL || length < kMinTableSize
		|| memcmp(table, "IORT", 4) != 0) {
		return IORT_NO_TABLE;
	}
	const uint32_t tableLength = read32(table + 4);
	if (tableLength < length)
		length = tableLength;
	if (length < kMinTableSize)
		return IORT_NO_TABLE;

	const uint32_t nodeCount = read32(table + kNodeCountOffset);
	size_t offset = read32(table + kNodeArrayOffset);

	const uint8_t* node = NULL;
	for (uint32_t i = 0; i < nodeCount; i++) {
		const uint8_t* candidate = node_at(table, length, offset);
		if (candidate == NULL)
			return IORT_NO_TABLE;
		if (candidate[kNodeType] == kNodeRootComplex
			&& read16(candidate + kNodeLength) >= kRcMinLength
			&& read32(candidate + kRcSegment) == segment) {
			node = candidate;
			break;
		}
		offset += read16(candidate + kNodeLength);
	}
	if (node == NULL)
		return IORT_NO_ROOT_COMPLEX;

	uint32_t id = requesterID;
	for (int hop = 0; hop < kMaxHops; hop++) {
		uint32_t reference;
		int status = map_through(node, id, &id, &reference);
		if (status != IORT_OK)
			return status;

		const uint8_t* next = node_at(table, length, reference);
		if (next == NULL)
			return IORT_BAD_REFERENCE;

		switch (next[kNodeType]) {
			case kNodeItsGroup:
				*deviceID = id;
				if (itsGroupOffset != NULL)
					*itsGroupOffset = reference;
				if (itsID != NULL)
					*itsID = its_group_first_id(next);
				return IORT_OK;
			case kNodeSmmuV1V2:
			case kNodeSmmuV3:
				node = next;
				break;
			default:
				// A root complex never maps onto a named component, a PMCG
				// or another root complex.
				return IORT_BAD_REFERENCE;
		}
	}

	return IORT_TOO_DEEP;
}


const char*
iort_strerror(int error)
{
	switch (error) {
		case IORT_OK:				return "ok";
		case IORT_NO_TABLE:			return "no usable IORT";
		case IORT_NO_ROOT_COMPLEX:	return "no root complex node for the segment";
		case IORT_NO_MAPPING:		return "no ID mapping covers the requester";
		case IORT_BAD_REFERENCE:	return "mapping points outside the table";
		case IORT_TOO_DEEP:			return "mapping path does not reach an ITS";
	}
	return "unknown";
}
