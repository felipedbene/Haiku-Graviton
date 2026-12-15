/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _ECAM_IORT_H
#define _ECAM_IORT_H


#include <stddef.h>
#include <stdint.h>


// Translation of a PCI requester ID (bus/device/function) into the DeviceID
// the GICv3 ITS sees, following the ACPI IO Remapping Table (IORT, Arm DEN 0049).
//
// The DeviceID is what the fabric presents at GITS_TRANSLATER, so software
// cannot choose it; it can only read the firmware's description of it. The
// walk starts at the root complex node of the requester's PCI segment, applies
// the ID mapping that covers the RID, and follows the mapping's output
// reference -- through an SMMU, if there is one -- until it reaches an ITS
// group. That is the same walk as Linux's iort_node_map_id().
//
// Examples, from firmware dumped on the real machines:
//   c8g.metal-24xl: segment 3, RID r -> SMMUv3 0x30000 + r -> ITS 0x30000 + r
//   c7g.metal:      segment 1, RID r -> SMMUv3 r -> ITS r
//   Nitro sizes:    segment 0, RID r -> ITS r (identity)
//   c9g.metal-48xl: segment 2, RID r -> SMMUv3 r -> ITS 4;
//                   segment 3, RID r -> SMMUv3 0x10000 + r -> ITS 3
//
// The code reads the raw table with explicit offsets and checks every one
// against the table length, so it has no ACPICA dependency and can be compiled
// on the build host by graviton/scripts/haiku-iort-selftest.


enum {
	IORT_OK = 0,
	IORT_NO_TABLE,			// table too short or not an IORT
	IORT_NO_ROOT_COMPLEX,	// no root complex node for the segment
	IORT_NO_MAPPING,		// a node on the path has no mapping for the ID
	IORT_BAD_REFERENCE,		// a mapping points outside the table or at junk
	IORT_TOO_DEEP,			// the path did not reach an ITS group
};


// "The ITS group names no ITS": an ITS group node with no identifiers, or one
// too short to hold the first.
static const uint32_t IORT_ITS_ID_NONE = 0xffffffff;


// Maps requesterID on PCI segment `segment` to the DeviceID presented to the
// ITS. On IORT_OK, *deviceID holds it, *itsGroupOffset (if not NULL) the table
// offset of the ITS group node the path ended at, and *itsID (if not NULL) that
// group's first GIC ITS Identifier -- the MADT GIC ITS ID ("translation ID")
// of the ITS the requester's MSIs reach -- or IORT_ITS_ID_NONE. A machine with
// several ITSes needs it: c9g.metal-48xl has six, wires segment 2 to ITS 4 and
// segment 3 to ITS 3, and nothing to the first (#1181).
int iort_map_pci_rid(const uint8_t* table, size_t length, uint32_t segment,
	uint32_t requesterID, uint32_t* deviceID, uint32_t* itsGroupOffset,
	uint32_t* itsID);

const char* iort_strerror(int error);


#endif	// _ECAM_IORT_H
