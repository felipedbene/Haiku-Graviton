/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_VM_VM_PAGE_SEGMENTS_H
#define _KERNEL_VM_VM_PAGE_SEGMENTS_H


#include <stdint.h>


// Layout of the vm_page array over physical memory. Pure arithmetic, so
// graviton/scripts/haiku-vm-page-segments-selftest can check it on the build
// host.
//
// The array used to cover the whole span from the first to the last physical
// memory range, holes included, at sizeof(vm_page) (80 bytes) per 4 KiB of
// span. On Graviton the holes are large: c9g.metal-48xl has two 192 GiB NUMA
// nodes 1856 GiB apart, and the span cost 43.75 GiB of vm_page, 36 GiB of it
// for the hole (#1173); even c8g.large spent 280 MiB of its 4 GiB on the
// 14 GiB hole below 0x4_0000_0000. Instead the array is cut into segments:
// each covers one run of physical memory, and a hole of at least
// kVMPageMinSparseHolePages starts a new segment and costs nothing. Smaller
// holes (EFI reserved regions between ranges) stay inside a segment as unused
// pages, as before, so a machine has a handful of segments at most and lookups
// stay cheap.
//
// Within a segment, array index and physical page number advance together, so
// a run of consecutive indices inside one segment is physically contiguous.
// Across a segment boundary it is not: page-run allocations stay inside one
// segment.

struct vm_page_segment {
	uint64_t	physicalStart;	// physical page number of the first entry
	uint64_t	count;			// entries, kept holes included
	uint64_t	index;			// index of the first entry in the array
	uint64_t	holes;			// entries for kept (small) holes
};


// 64 MiB at 4 KiB pages: a kept hole of this size costs 1.25 MiB of vm_page.
static const uint64_t kVMPageMinSparseHolePages = 16384;


// Builds the segments for `rangeCount` physical memory ranges, sorted by start
// address and not overlapping (what the boot loader hands over in
// kernel_args), with addresses and sizes in bytes. Returns the number of
// segments written (at most rangeCount, at most maxSegments: once that many
// exist, later holes are kept rather than cut). *totalPages receives the
// length of the array, *holePages how many of its entries are kept holes.
// Range is any type with `start` and `size` members (addr_range).
template<typename Range>
static inline uint32_t
vm_page_build_segments(const Range* ranges, uint32_t rangeCount,
	uint64_t pageSize, uint64_t minSparseHolePages, vm_page_segment* segments,
	uint32_t maxSegments, uint64_t* totalPages, uint64_t* holePages)
{
	uint32_t count = 0;
	uint64_t total = 0;
	uint64_t holes = 0;
	uint64_t end = 0;
		// physical page number one past the last segment

	for (uint32_t i = 0; i < rangeCount; i++) {
		const uint64_t start = ranges[i].start / pageSize;
		const uint64_t pages = ranges[i].size / pageSize;
		if (pages == 0)
			continue;

		if (count == 0 || (start > end && start - end >= minSparseHolePages
				&& count < maxSegments)) {
			if (maxSegments == 0)
				break;
			vm_page_segment& segment = segments[count++];
			segment.physicalStart = start;
			segment.count = pages;
			segment.index = total;
			segment.holes = 0;
			total += pages;
			end = start + pages;
			continue;
		}

		// Extend the last segment over the (small) hole, if any. A range that
		// starts below the end (overlapping, or the floor of an unaligned
		// size) only adds what lies past it.
		vm_page_segment& segment = segments[count - 1];
		if (start + pages <= end)
			continue;
		uint64_t added = start + pages - end;
		if (start > end) {
			holes += start - end;
			segment.holes += start - end;
		}
		segment.count += added;
		total += added;
		end = start + pages;
	}

	*totalPages = total;
	*holePages = holes;
	return count;
}


// The segment holding physical page `physicalPage`, or -1.
static inline int32_t
vm_page_find_segment(const vm_page_segment* segments, uint32_t count,
	uint64_t physicalPage)
{
	uint32_t low = 0;
	uint32_t high = count;
	while (low < high) {
		const uint32_t middle = low + (high - low) / 2;
		if (physicalPage < segments[middle].physicalStart)
			high = middle;
		else if (physicalPage
				>= segments[middle].physicalStart + segments[middle].count)
			low = middle + 1;
		else
			return (int32_t)middle;
	}
	return -1;
}


#endif	// _KERNEL_VM_VM_PAGE_SEGMENTS_H
