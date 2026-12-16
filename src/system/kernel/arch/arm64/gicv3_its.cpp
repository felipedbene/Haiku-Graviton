/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

#include <new>
#include <string.h>

#include <cpu.h>
#include <interrupts.h>
#include <kernel.h>
#include <smp.h>
#include <util/AutoLock.h>
#include <vm/vm.h>
#include <KernelExport.h>

#include "gicv3_its.h"
#include "gicv3_its_select.h"
#include "gicv3_its_table.h"
#include "gicv3_regs.h"


//#define TRACE_ITS
#ifdef TRACE_ITS
#	define TRACE(x...) dprintf("gicv3-its: " x)
#else
#	define TRACE(x...) ;
#endif
#define ERROR(x...) dprintf("gicv3-its: " x)


// The ITS walks its tables with its own DMA reads, so every table has to be
// physically contiguous and aligned more strictly than a page in some cases.
// Over-allocate and take an aligned window inside the region; because the area
// is contiguous, a virtual offset is also a physical one.
static status_t
allocate_its_table(const char* name, size_t size, size_t alignment,
	area_id& areaID, addr_t& virtualAddress, phys_addr_t& physicalAddress)
{
	const size_t total = ROUNDUP(size + alignment, B_PAGE_SIZE);

	void* address = NULL;
	areaID = create_area(name, &address, B_ANY_KERNEL_ADDRESS, total,
		B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
	if (areaID < 0)
		return areaID;

	physical_entry entry;
	status_t status = get_memory_map(address, total, &entry, 1);
	if (status != B_OK) {
		delete_area(areaID);
		return status;
	}

	const phys_addr_t aligned = ROUNDUP(entry.address, alignment);
	virtualAddress = (addr_t)address + (aligned - entry.address);
	physicalAddress = aligned;

	memset((void*)virtualAddress, 0, size);
	return B_OK;
}


// Whether any CPU the kernel actually runs on lives behind this redistributor.
// An emulated GIC hands out a redistributor per PE the platform could ever have,
// so on a machine with more PEs than SMP_MAX_CPUS -- or with CPUs firmware
// disabled -- a good many of them belong to nobody.
static bool
redistributor_has_cpu(uint32 affinity)
{
	const int32 cpuCount = smp_get_num_cpus();
	for (int32 i = 0; i < cpuCount; i++) {
		if (gic_packed_affinity(gCPU[i].arch.mpidr) == affinity)
			return true;
	}

	return false;
}


// The index of the CPU that sits behind this redistributor, or -1 if none. The
// index doubles as the ITS collection id, so an MSI mapped to collection i is
// delivered to CPU i's redistributor.
static int32
cpu_for_affinity(uint32 affinity)
{
	const int32 cpuCount = smp_get_num_cpus();
	for (int32 i = 0; i < cpuCount; i++) {
		if (gic_packed_affinity(gCPU[i].arch.mpidr) == affinity)
			return i;
	}

	return -1;
}


// Whether a GICR_PROPBASER/PENDBASER readback says the redistributor may
// access the table around the CPU caches: Device or Normal Non-cacheable, or
// any shareability other than the Inner Shareable we asked for (Non-shareable
// or Outer Shareable). A different shareability means the GIC's accesses and
// the CPU's Inner Shareable mapping of the table use mismatched attributes,
// and the Arm ARM (DDI 0487, "Mismatched memory attributes") gives no
// coherency between them without cache maintenance. Linux
// cleans to PoC on any shareability change (its_cpu_init_lpis() sets
// RDIST_FLAGS_PROPBASE_NEEDS_FLUSHING when (tmp ^ val) has shareability bits
// set) but not on a cacheability-only downgrade; this also cleans for Device
// and Normal Non-cacheable, which is stricter. Linux additionally rewrites
// PROPBASER/PENDBASER to Non-cacheable when the GIC reports Non-shareable; that
// is not needed here, since every byte the GIC reads is cleaned to PoC anyway.
static bool
redistributor_bypasses_caches(uint64 readback)
{
	return (readback & GICR_BASER_CACHE_MASK) <= GICR_BASER_CACHE_NC
		|| (readback & GICR_BASER_SHARE_MASK) != GICR_BASER_SHAREABILITY;
}


status_t
GICv3ITSUnit::Init(phys_addr_t regs, size_t size, uint32 translationID)
{
	B_INITIALIZE_SPINLOCK(&fCommandLock);

	memset(fDevices, 0, sizeof(fDevices));
	memset(fCollectionTargets, 0, sizeof(fCollectionTargets));
	fCollectionCount = 0;
	fCommandIndex = 0;
	fTranslationID = translationID;
	fRegs = 0;
	fRegsArea = -1;
	fCommandQueueArea = -1;
	fTableAreaCount = 0;
	fSeenQuiescent = false;
	fCommandQueueDead = false;
	fBaserProgrammed = 0;
	fCommandQueueProgrammed = false;

	if (size == 0)
		size = 0x20000;

	area_id area = vm_map_physical_memory(B_SYSTEM_TEAM, "intc-gicv3-its",
		(void**)&fRegs, B_ANY_KERNEL_ADDRESS, size,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, regs, false);
	if (area < 0) {
		ERROR("unable to map the ITS registers\n");
		fRegs = 0;
		return area;
	}
	fRegsArea = area;

	fTranslaterPhysical = regs + GITS_TRANSLATER;

	const uint64 typer = gic_read64(fRegs + GITS_TYPER);
	if ((typer & GITS_TYPER_PHYSICAL) == 0) {
		ERROR("ITS does not support physical LPIs\n");
		return B_NOT_SUPPORTED;
	}

	fIttEntrySize = GITS_TYPER_ITT_SIZE(typer);
	fEventIDBits = GITS_TYPER_ID_BITS(typer);
	fDeviceIDBits = GITS_TYPER_DEV_BITS(typer);
	// Set to the table's real width once _InitTables() allocates the device
	// table; a device baser is mandatory, but default it here so a requester-ID
	// bounds check can never read a stale value.
	fDeviceTableBits = 0;
	fDeviceTable = 0;
	fDeviceTableIndirect = false;
	fDeviceTableGranule = 0;
	fDeviceLevel2Entries = 0;
	fPhysicalTargetAddress = (typer & GITS_TYPER_PTA) != 0;

	// How many collections the ITS can hold. CIL narrows the CollectionID space
	// to CIDbits; otherwise it is the full 16 bits. HCC counts collections the
	// implementation keeps in hardware registers, which need no memory table.
	// We only ever need one per CPU, so this is a ceiling we stay well under.
	fMaxCollections = (typer & GITS_TYPER_CIL) != 0
		? (1u << GITS_TYPER_CID_BITS(typer)) : (1u << 16);
	const uint32 hcc = GITS_TYPER_HCC(typer);
	if (hcc > fMaxCollections)
		fMaxCollections = hcc;

	dprintf("gicv3-its: ITS id %" B_PRIu32 " at %#" B_PRIxPHYSADDR ": typer %#"
		B_PRIx64 ": itt entry size %" B_PRIu32 ", %" B_PRIu32 " event id bits, %"
		B_PRIu32 " device id bits, pta %d, up to %" B_PRIu32 " collections\n",
		fTranslationID, regs, typer, fIttEntrySize, fEventIDBits, fDeviceIDBits,
		fPhysicalTargetAddress ? 1 : 0, fMaxCollections);

	// The ITS must be quiescent before its tables can be reprogrammed:
	// writing GITS_BASER<n> or GITS_CBASER while GITS_CTLR.Quiescent is 0 is
	// UNPREDICTABLE. With one ITS this used to be a best-effort wait; now every
	// ITS the MADT lists is touched, including ones firmware may have left
	// busy, so an ITS that will not go quiet is left alone (and only the
	// devices wired to it lose MSIs) rather than reprogrammed under its feet.
	gic_write32(fRegs + GITS_CTLR, 0);
	const bigtime_t quiesceStart = system_time();
	while ((gic_read32(fRegs + GITS_CTLR) & GITS_CTLR_QUIESCENT) == 0) {
		if (system_time() - quiesceStart > 1000000) {
			ERROR("ITS id %" B_PRIu32 " did not become quiescent within 1 s; "
				"not reprogramming it\n", fTranslationID);
			return B_BUSY;
		}
		arch_cpu_pause();
	}
	fSeenQuiescent = true;

	status_t status = _InitTables();
	if (status != B_OK)
		return status;

	status = _InitCommandQueue();
	if (status != B_OK)
		return status;

	gic_write32(fRegs + GITS_CTLR, GITS_CTLR_ENABLED);
	return B_OK;
}


// Undoes Init() and whatever MapCollections() managed, for an ITS that is
// being given up on. Devices are never mapped on a unit before it is
// published, so there are no ITTs or level-2 pages to free.
//
// Only registers the kernel programmed are written back, and only once the ITS
// is quiescent again: writing GITS_BASER<n> or GITS_CBASER while it is not is
// UNPREDICTABLE, which is exactly why Init() gives up on an ITS that will not
// go quiet (#1210). Such an ITS was never programmed, so it is left entirely
// alone. If one that was programmed does not go quiet here, its tables and
// command queue are leaked rather than freed: the ITS may still be reading
// them, and a page handed back to the allocator under a live DMA reader is far
// worse than a few pages lost for the rest of the boot.
void
GICv3ITSUnit::Teardown()
{
	bool release = true;
	if (fRegs != 0 && fSeenQuiescent
		&& (fBaserProgrammed != 0 || fCommandQueueProgrammed)) {
		gic_write32(fRegs + GITS_CTLR, 0);
		const bigtime_t start = system_time();
		bool quiet = true;
		while ((gic_read32(fRegs + GITS_CTLR) & GITS_CTLR_QUIESCENT) == 0) {
			if (system_time() - start > 1000000) {
				quiet = false;
				break;
			}
			arch_cpu_pause();
		}

		if (quiet) {
			for (int i = 0; i < GITS_BASER_COUNT; i++) {
				if ((fBaserProgrammed & (1u << i)) == 0)
					continue;
				const addr_t reg = fRegs + GITS_BASER + i * 8;
				gic_write64(reg, gic_read64(reg) & ~GITS_BASER_VALID);
			}
			fBaserProgrammed = 0;
			if (fCommandQueueProgrammed)
				gic_write64(fRegs + GITS_CBASER, 0);
			fCommandQueueProgrammed = false;
		} else {
			ERROR("ITS id %" B_PRIu32 " did not become quiescent within 1 s "
				"after being disabled; leaving its tables in place and leaking "
				"them\n", fTranslationID);
			release = false;
		}
	}

	if (release) {
		if (fCommandQueueArea >= 0)
			delete_area(fCommandQueueArea);
		for (uint32 i = 0; i < fTableAreaCount; i++)
			delete_area(fTableAreas[i]);
	}
	if (fRegsArea >= 0)
		delete_area(fRegsArea);

	fCommandQueueArea = -1;
	fTableAreaCount = 0;
	fRegsArea = -1;
	fRegs = 0;
}


// One collection per CPU, each aimed at that CPU's redistributor, so an MSI
// can be delivered to any core. Collection id equals cpu id, which is what the
// round-robin in GICv3ITS::AllocateVectors and CurrentCpuForVector rely on. The
// redistributors are shared by every ITS; only the form of the target (GITS_
// TYPER.PTA) is this ITS's own.
status_t
GICv3ITSUnit::MapCollections(const its_redistributor_target* targets,
	uint32 targetCount)
{
	// One collection per CPU, so long as the ITS can hold that many. If it
	// holds fewer, the round-robin folds the extra CPUs back onto the ones it
	// can address -- still spread, just not one-to-one.
	fCollectionCount = min_c((uint32)smp_get_num_cpus(),
		min_c(fMaxCollections, (uint32)GIC_ITS_MAX_COLLECTIONS));
	if (fCollectionCount == 0)
		fCollectionCount = 1;

	for (uint32 cpu = 0; cpu < targetCount && cpu < GIC_ITS_MAX_COLLECTIONS;
			cpu++) {
		if (!targets[cpu].valid)
			continue;
		fCollectionTargets[cpu] = fPhysicalTargetAddress
			? (targets[cpu].physical >> 16) : targets[cpu].processor;
	}

	// A redistributor may hold LPI configuration it cached before this ITS
	// targeted it, so each new collection is invalidated as it is mapped
	// (Linux its_cpu_init_collection(): MAPC, then INVALL of that collection).
	for (uint32 collection = 0; collection < fCollectionCount; collection++) {
		status_t status = _MapCollection(collection,
			fCollectionTargets[collection], true);
		if (status != B_OK)
			return status;
		status = _InvalidateCollection(collection);
		if (status != B_OK)
			return status;
	}

	return B_OK;
}


status_t
GICv3ITS::Init(const gic_its_info* its, uint32 itsCount, addr_t gicdRegs,
	const gicr_region* gicrRegions, uint32 gicrRegionCount, size_t gicrStride)
{
	// Nothing in Init() takes fLock: it runs single-threaded during boot, and
	// the interface is not reachable from anywhere else until the
	// msi_set_interface() at the end publishes it.
	mutex_init(&fLock, "gicv3 its");
	const bigtime_t initStart = system_time();

	STATIC_ASSERT(GIC_ITS_MAX_COLLECTIONS >= SMP_MAX_CPUS);
	STATIC_ASSERT(MSI_ANY_CONTROLLER == kItsAnyTranslationID);
	STATIC_ASSERT(GIC_ITS_MAX_UNITS <= 256);
		// fVectorUnit is a uint8

	memset(fAllocated, 0, sizeof(fAllocated));
	memset(fTargets, 0, sizeof(fTargets));
	memset(&fBootTarget, 0, sizeof(fBootTarget));
	fUnitCount = 0;
	fConfiguredCount = min_c(itsCount, (uint32)GIC_ITS_MAX_UNITS);

	// Bring up every ITS. One that fails costs only the devices wired to it,
	// so carry on with the rest; the boot fails MSI altogether only if none
	// comes up -- which, with one ITS, is exactly what it always did.
	status_t status = B_NAME_NOT_FOUND;
	for (uint32 i = 0; i < itsCount && fUnitCount < GIC_ITS_MAX_UNITS; i++) {
		GICv3ITSUnit* unit = new(std::nothrow) GICv3ITSUnit;
		if (unit == NULL) {
			status = B_NO_MEMORY;
			break;
		}

		status = unit->Init(its[i].base, 0x20000, its[i].translation_id);
		if (status != B_OK) {
			ERROR("ITS id %" B_PRIu32 " at %#" B_PRIx64 " failed: %s; devices "
				"wired to it get no MSIs\n", its[i].translation_id,
				its[i].base, strerror(status));
			unit->Teardown();
			delete unit;
			continue;
		}

		fUnits[fUnitCount++] = unit;
	}
	if (fUnitCount == 0)
		return status;

	status = _InitLpis(gicdRegs, gicrRegions, gicrRegionCount, gicrStride);
	if (status != B_OK) {
		_DropUnits();
		return status;
	}

	// Independent per-vector assignment records: each LPI travels through its
	// own ITS collection, so its target CPU is tracked and steered per vector.
	// A shared record would collapse the whole ITS vector space onto one CPU
	// and defeat the per-CPU collections mapped just below. LPIs, and so the
	// vectors, are shared by every ITS.
	status = allocate_io_interrupt_vectors(GIC_ITS_MAX_VECTORS, &fVectorBase,
		INTERRUPT_TYPE_IRQ, true);
	if (status != B_OK) {
		ERROR("unable to allocate interrupt vectors for MSIs\n");
		_DropUnits();
		return status;
	}

	// An ITS whose collections cannot all be mapped is dropped on its own:
	// before msi_set_interface() nothing has been routed through it, so the
	// others are unaffected, and only the devices wired to it lose MSIs.
	uint32 kept = 0;
	for (uint32 i = 0; i < fUnitCount; i++) {
		GICv3ITSUnit* unit = fUnits[i];
		status = unit->MapCollections(fTargets, GIC_ITS_MAX_COLLECTIONS);
		if (status != B_OK) {
			ERROR("ITS id %" B_PRIu32 ": mapping its collections failed: %s; "
				"devices wired to it get no MSIs\n", unit->fTranslationID,
				strerror(status));
			unit->Teardown();
			delete unit;
			continue;
		}
		fUnits[kept++] = unit;
	}
	fUnitCount = kept;
	if (fUnitCount == 0) {
		free_io_interrupt_vectors(GIC_ITS_MAX_VECTORS, fVectorBase);
		return status;
	}

	for (uint32 i = 0; i < fUnitCount; i++) {
		GICv3ITSUnit* unit = fUnits[i];
		dprintf("gicv3-its: ready, %d vectors from %" B_PRId32 ", %" B_PRIu32
			" collection(s), translater %#" B_PRIxPHYSADDR " (ITS id %" B_PRIu32
			", %" B_PRIu32 " of %" B_PRIu32 ")\n", GIC_ITS_MAX_VECTORS,
			fVectorBase, unit->fCollectionCount, unit->fTranslaterPhysical,
			unit->fTranslationID, i + 1, fUnitCount);
	}

	// Say plainly when the firmware described more ITSes than came up: a device
	// the IORT wires to a missing one cannot get MSIs, whatever we pick.
	if (fUnitCount < fConfiguredCount) {
		ERROR("only %" B_PRIu32 " of the %" B_PRIu32 " ITSes the MADT lists "
			"came up; devices the IORT wires to the others get no MSIs\n",
			fUnitCount, fConfiguredCount);
	}

	// The command traffic grows with ITSes x CPUs (c9g.metal-48xl: 6 x 192),
	// so say what bringing them up cost.
	dprintf("gicv3-its: %" B_PRIu32 " ITS(es) up in %" B_PRId64 " us\n",
		fUnitCount, system_time() - initStart);

	msi_set_interface(static_cast<MSIInterface*>(this));
	return B_OK;
}


// Gives up on every ITS that came up, for an Init() that fails after they did
// (#1215). The caller deletes the controller on failure and ~GICv3ITS() does
// not touch the units, so without this every ITS stayed enabled, with valid
// tables and a command queue, and its GICv3ITSUnit leaked. Nothing has been
// routed through any of them yet (msi_set_interface() has not run), so each is
// torn down exactly as a MapCollections() failure drops one.
//
// The LPI configuration and pending tables _InitLpis() may have handed to
// redistributors are deliberately not freed: GICR_CTLR.EnableLPIs is a one-way
// latch, so a redistributor that has it set can keep reading them.
void
GICv3ITS::_DropUnits()
{
	for (uint32 i = 0; i < fUnitCount; i++) {
		fUnits[i]->Teardown();
		delete fUnits[i];
		fUnits[i] = NULL;
	}
	fUnitCount = 0;
}


// GITS_BASER's Size field counts granules chosen by its page-size field, and
// the address is laid out differently for the 64 KB granule: bits [47:16] hold
// the address and bits [15:12] hold address bits [51:48], where the smaller
// granules simply use bits [47:12].
static size_t
its_baser_granule(uint64 baser)
{
	switch ((baser & GITS_BASER_PAGE_SIZE_MASK) >> 8) {
		case 0:		return 4 * 1024;
		case 1:		return 16 * 1024;
		default:	return 64 * 1024;
	}
}


static uint64
its_baser_encode_address(phys_addr_t physical, size_t granule)
{
	if (granule == 64 * 1024) {
		return (physical & 0x0000ffffffff0000ull)
			| (((physical >> 48) & 0xf) << 12);
	}

	return physical & 0x0000fffffffff000ull;
}


status_t
GICv3ITSUnit::_InitTables()
{
	for (int i = 0; i < GITS_BASER_COUNT; i++) {
		const addr_t reg = fRegs + GITS_BASER + i * 8;
		uint64 baser = gic_read64(reg);

		const uint32 type = GITS_BASER_TYPE(baser);
		if (type != GITS_BASER_TYPE_DEVICE
			&& type != GITS_BASER_TYPE_COLLECTION) {
			continue;
		}

		const uint32 entrySize = GITS_BASER_ENTRY_SIZE(baser);
		uint64 entries = 0;
		if (type == GITS_BASER_TYPE_DEVICE) {
			// Sized from GITS_TYPER.Devbits by its_plan_device_table() inside
			// the loop below, since the plan depends on the granule the ITS
			// accepts. The DeviceIDs that reach us are whatever the fabric
			// presents (see gicv3_its.h): the bare BDF on Nitro, but
			// 0x30000 + BDF on c8g.metal-24xl, whose ITS has 20 DeviceID bits.
		} else {
			// One collection per CPU so MSIs can be spread across cores, but
			// never fewer than the 16 this has always requested, and never more
			// than the implementation can hold.
			uint32 wanted = max_c((uint32)smp_get_num_cpus(), (uint32)16);
			if (wanted > fMaxCollections)
				wanted = fMaxCollections;
			entries = wanted;
		}

		const size_t bytes = entries * entrySize;
		bool tryIndirect = type == GITS_BASER_TYPE_DEVICE;
		its_device_table_plan plan = {};
		addr_t tableVirtual = 0;

		// Ask for the granule the ITS already advertises. If it insists on a
		// different one the allocation is wrong -- both its alignment and the
		// layout of the address we program -- so adopt what it reports and try
		// again. Getting this wrong is silent: the ITS simply reads its tables
		// from the wrong physical address, finds no device for any incoming
		// message and drops every interrupt.
		size_t granule = its_baser_granule(baser);
		area_id area = -1;
		uint64 readback = 0;
		// The geometry the ITS finally accepted, kept outside the retry loop so
		// it can still be reported after it.
		phys_addr_t tablePhysical = 0;
		size_t tableSize = 0;

		for (int attempt = 0; attempt < 4; attempt++) {
			size_t size;
			uint32 pages;
			if (type == GITS_BASER_TYPE_DEVICE) {
				plan = its_plan_device_table(fDeviceIDBits, entrySize, granule,
					tryIndirect);
				if (plan.pages == 0) {
					ERROR("unusable device table geometry: entry size %"
						B_PRIu32 ", granule %" B_PRIuSIZE "\n", entrySize,
						granule);
					return B_ERROR;
				}
				size = plan.bytes;
				pages = plan.pages;
			} else {
				size = ROUNDUP(bytes, granule);
				pages = size / granule;
				if (pages > kItsMaxTablePages) {
					pages = kItsMaxTablePages;
					size = (size_t)pages * granule;
				}
			}

			addr_t table;
			phys_addr_t physical;
			status_t status = allocate_its_table("gicv3-its-table", size,
				granule, area, table, physical);
			if (status != B_OK) {
				ERROR("unable to allocate table type %" B_PRIu32 "\n", type);
				return status;
			}

			tablePhysical = physical;
			tableSize = size;
			tableVirtual = table;

			uint64 pageSize = GITS_BASER_PAGE_SIZE_64K;
			if (granule == 4 * 1024)
				pageSize = GITS_BASER_PAGE_SIZE_4K;
			else if (granule == 16 * 1024)
				pageSize = GITS_BASER_PAGE_SIZE_16K;

			baser = GITS_BASER_VALID | (plan.indirect ? GITS_BASER_INDIRECT : 0)
				| pageSize | GITS_BASER_INNER_CACHE
				| GITS_BASER_SHAREABILITY
				| its_baser_encode_address(physical, granule)
				| (uint64)(pages - 1);
			gic_write64(reg, baser);
			fBaserProgrammed |= 1u << i;

			readback = gic_read64(reg);
			if ((readback & GITS_BASER_VALID) == 0) {
				ERROR("ITS rejected table type %" B_PRIu32 "\n", type);
				fBaserProgrammed &= ~(1u << i);
				delete_area(area);
				return B_ERROR;
			}

			const size_t accepted = its_baser_granule(readback);
			if (accepted == granule) {
				// GITS_BASER.Indirect is RES0 where two-level tables are not
				// implemented; then fall back to the flat table.
				if (plan.indirect && (readback & GITS_BASER_INDIRECT) == 0) {
					TRACE("device table: ITS has no two-level tables\n");
					gic_write64(reg, 0);
					fBaserProgrammed &= ~(1u << i);
					delete_area(area);
					area = -1;
					tryIndirect = false;
					continue;
				}
				break;
			}

			// It wants a different granule. Start over with that one.
			TRACE("table type %" B_PRIu32 ": ITS wants a %" B_PRIuSIZE
				" byte granule, not %" B_PRIuSIZE "\n", type, accepted,
				granule);
			gic_write64(reg, 0);
			fBaserProgrammed &= ~(1u << i);
			delete_area(area);
			area = -1;
			granule = accepted;
		}

		// From here on the table belongs to the unit, so Teardown() frees it
		// on any later failure.
		if (area >= 0 && fTableAreaCount < GITS_BASER_COUNT)
			fTableAreas[fTableAreaCount++] = area;

		if (area < 0 || its_baser_granule(gic_read64(reg)) != granule) {
			ERROR("could not agree a page size for table type %" B_PRIu32
				"\n", type);
			return B_ERROR;
		}

		// An implementation is allowed to ignore what we asked for. If it
		// downgraded the table to non-cacheable then it reads around our
		// caches, and every update would need cleaning to the point of
		// coherency; we do not do that, so say so instead of failing
		// mysteriously later.
		if ((readback & GITS_BASER_CACHE_MASK) != GITS_BASER_INNER_CACHE
			|| (readback & GITS_BASER_SHARE_MASK)
				!= GITS_BASER_SHAREABILITY) {
			ERROR("ITS downgraded table type %" B_PRIu32 " to cache %"
				B_PRIu64 " share %" B_PRIu64 "; LPI delivery may not work\n",
				type, (uint64)((readback & GITS_BASER_CACHE_MASK) >> 59),
				(uint64)((readback & GITS_BASER_SHARE_MASK) >> 10));
		}

		// Record how many DeviceID bits the device table the ITS accepted can
		// actually index. The 256-page clamp can leave the table narrower than
		// Devbits, so the plan derives the width from the geometry that stuck
		// rather than from what we asked for -- the DeviceID bounds check in
		// _DeviceFor() relies on this being exact.
		if (type == GITS_BASER_TYPE_DEVICE) {
			fDeviceTableBits = plan.bits;
			fDeviceTable = tableVirtual;
			fDeviceTableIndirect = plan.indirect;
			fDeviceTableGranule = granule;
			fDeviceLevel2Entries = plan.level2Entries;
			dprintf("gicv3-its: device table: %s, %" B_PRIuSIZE " bytes, %"
				B_PRIu32 " DeviceID bits (ITS has %" B_PRIu32 "), entry %"
				B_PRIu32 " bytes, granule %" B_PRIuSIZE "\n",
				plan.indirect ? "two-level" : "flat", tableSize, plan.bits,
				fDeviceIDBits, entrySize, granule);
		}

		TRACE("table type %" B_PRIu32 ": %" B_PRIuSIZE " bytes at %#"
			B_PRIxPHYSADDR "\n", type, tableSize, tablePhysical);
	}

	return B_OK;
}


status_t
GICv3ITSUnit::_InitCommandQueue()
{
	area_id area;
	status_t status = allocate_its_table("gicv3-its-cmdq",
		GITS_CMD_QUEUE_SIZE, GITS_CMD_QUEUE_SIZE, area, fCommandQueue,
		fCommandQueuePhysical);
	if (status != B_OK) {
		ERROR("unable to allocate the command queue\n");
		return status;
	}
	fCommandQueueArea = area;

	const uint64 cbaser = GITS_CBASER_VALID | GITS_CBASER_INNER_CACHE
		| GITS_CBASER_SHAREABILITY
		| (fCommandQueuePhysical & 0x000ffffffffff000ull)
		| (uint64)((GITS_CMD_QUEUE_SIZE / B_PAGE_SIZE) - 1);
	gic_write64(fRegs + GITS_CBASER, cbaser);
	fCommandQueueProgrammed = true;
	gic_write64(fRegs + GITS_CWRITER, 0);
	fCommandIndex = 0;

	// The ITS is allowed to ignore the requested cacheability/shareability for
	// the command queue exactly as it may for the tables (see _InitTables). A
	// silent downgrade means it fetches commands around our caches while we
	// never clean them, so it can see stale command-queue contents; say so
	// instead of failing mysteriously later.
	const uint64 cbaserReadback = gic_read64(fRegs + GITS_CBASER);
	if ((cbaserReadback & GITS_CBASER_CACHE_MASK) != GITS_CBASER_INNER_CACHE
		|| (cbaserReadback & GITS_CBASER_SHARE_MASK)
			!= GITS_CBASER_SHAREABILITY) {
		ERROR("ITS downgraded the command queue to cache %" B_PRIu64 " share %"
			B_PRIu64 "; command delivery may not work\n",
			(uint64)((cbaserReadback & GITS_CBASER_CACHE_MASK) >> 59),
			(uint64)((cbaserReadback & GITS_CBASER_SHARE_MASK) >> 10));
	}

	return B_OK;
}


status_t
GICv3ITS::_InitLpis(addr_t gicdRegs, const gicr_region* gicrRegions,
	uint32 gicrRegionCount, size_t gicrStride)
{
	// The LPI configuration table is shared by every redistributor, so it is
	// allocated once. One byte per LPI. Never claim more INTID bits than the
	// distributor implements.
	fLpiIDBits = min_c((uint32)14,
		(uint32)GICD_TYPER_IDBITS(gic_read32(gicdRegs + GICD_TYPER)));
	if ((1ul << fLpiIDBits) <= GIC_LPI_BASE) {
		ERROR("distributor implements no LPI INTID space\n");
		return B_NOT_SUPPORTED;
	}
	const size_t propSize = (1ul << fLpiIDBits) - GIC_LPI_BASE;
	fPropertyTableNeedsClean = false;

	area_id area;
	status_t status = allocate_its_table("gicv3-lpi-config", propSize,
		B_PAGE_SIZE, area, fPropertyTable, fPropertyTablePhysical);
	if (status != B_OK) {
		ERROR("unable to allocate the LPI configuration table\n");
		return status;
	}

	// Every LPI starts disabled at the driver's usual priority; AllocateVectors
	// enables the ones it hands out.
	memset((void*)fPropertyTable, GIC_PRIORITY_DEFAULT, propSize);

	const uint64 propbaser = (fPropertyTablePhysical & 0x000ffffffffff000ull)
		| GICR_BASER_INNER_CACHE | GICR_BASER_SHAREABILITY
		| (uint64)(fLpiIDBits - 1);

	// Each redistributor needs its own pending table, and LPIs have to be
	// enabled on all of them even though only the boot CPU is targeted today.
	// GICR_TYPER.Last ends the region it is in, not the walk: firmware that
	// describes the redistributors per-CPU may hand us several regions.
	// The collection every LPI is delivered to must name the redistributor of
	// the CPU that will handle it. Init() runs on the boot CPU, so that is this
	// PE's own affinity -- picking the first redistributor in the first region
	// instead would name whichever one happens to sit at the lowest address.
	const uint32 bootAffinity
		= gic_packed_affinity(READ_SPECIALREG(MPIDR_EL1));

	const size_t pendingSize
		= ROUNDUP((1ul << fLpiIDBits) / 8, GICR_PENDBASER_ALIGNMENT);

	bool haveTarget = false;
	uint32 redistributors = 0;
	uint32 skipped = 0;
	for (uint32 region = 0; region < gicrRegionCount; region++) {
		addr_t frame = gicrRegions[region].base;
		phys_addr_t framePhysical = gicrRegions[region].physicalBase;

		for (uint32 i = 0; i < gicrRegions[region].count; i++) {
			const uint64 typer = gic_read64(frame + GICR_TYPER);
			const uint32 affinity = (uint32)(typer >> 32);

			// Skip the ones no CPU sits behind. Each costs a physically
			// contiguous pending table, and GICR_CTLR.EnableLPIs is a one-way
			// latch -- there is no reason to spend either on a PE that will
			// never be started.
			if (!redistributor_has_cpu(affinity)) {
				skipped++;
				if ((typer & GICR_TYPER_LAST) != 0)
					break;
				frame += gicrRegions[region].stride;
				framePhysical += gicrRegions[region].stride;
				continue;
			}

			addr_t pending;
			phys_addr_t pendingPhysical;
			status = allocate_its_table("gicv3-lpi-pending", pendingSize,
				GICR_PENDBASER_ALIGNMENT, area, pending, pendingPhysical);
			if (status != B_OK) {
				// One physically contiguous pending table per redistributor, so
				// this is where a large machine runs out: say what it costs and
				// what is lost, because the caller only logs and carries on with
				// no MSI at all.
				ERROR("unable to allocate an LPI pending table for "
					"redistributor %" B_PRIu32 " of %" B_PRIu32 " (%"
					B_PRIuSIZE " KiB contiguous each); MSI will be "
					"unavailable\n", redistributors, gicrRegionCount,
					pendingSize / 1024);
				return status;
			}

			gic_write64(frame + GICR_PROPBASER, propbaser);
			// PENDBASER Physical_Address is bits [51:16]; keep the full
			// architected width (was truncated to [47:16], dropping [51:48]).
			gic_write64(frame + GICR_PENDBASER,
				(pendingPhysical & 0x000fffffffff0000ull)
					| GICR_BASER_INNER_CACHE | GICR_BASER_SHAREABILITY);

			// A redistributor may quietly downgrade the cacheability or
			// shareability of these registers, just like the ITS tables. A
			// downgraded PROPBASER makes it read the LPI configuration table
			// around our caches, so an LPI we enable there can silently never
			// enable on this PE -- invisible without this readback. Both
			// registers are only writable while LPIs are disabled, so check
			// them before latching GICR_CTLR.EnableLPIs.
			const uint64 propReadback = gic_read64(frame + GICR_PROPBASER);
			if ((propReadback & GICR_BASER_CACHE_MASK) != GICR_BASER_INNER_CACHE
				|| (propReadback & GICR_BASER_SHARE_MASK)
					!= GICR_BASER_SHAREABILITY) {
				ERROR("redistributor %" B_PRIu32 " downgraded PROPBASER to "
					"cache %" B_PRIu64 " share %" B_PRIu64 "\n", redistributors,
					(uint64)((propReadback & GICR_BASER_CACHE_MASK) >> 7),
					(uint64)((propReadback & GICR_BASER_SHARE_MASK) >> 10));
			}
			// Then it reads the table around our caches (#1216): clean the
			// whole of it once, before the first EnableLPIs lets any
			// redistributor read it, and every byte changed from now on (see
			// _SetLpiConfig()). The table is shared, so one redistributor
			// that bypasses the caches is enough.
			if (redistributor_bypasses_caches(propReadback)
				&& !fPropertyTableNeedsClean) {
				ERROR("redistributor %" B_PRIu32 " reads the LPI property "
					"table around the caches; cleaning every update to it to "
					"the point of coherency\n", redistributors);
				fPropertyTableNeedsClean = true;
				gic_clean_dcache_poc((const void*)fPropertyTable, propSize);
			}

			const uint64 pendReadback = gic_read64(frame + GICR_PENDBASER);
			if ((pendReadback & GICR_BASER_CACHE_MASK) != GICR_BASER_INNER_CACHE
				|| (pendReadback & GICR_BASER_SHARE_MASK)
					!= GICR_BASER_SHAREABILITY) {
				ERROR("redistributor %" B_PRIu32 " downgraded PENDBASER to "
					"cache %" B_PRIu64 " share %" B_PRIu64 "\n", redistributors,
					(uint64)((pendReadback & GICR_BASER_CACHE_MASK) >> 7),
					(uint64)((pendReadback & GICR_BASER_SHARE_MASK) >> 10));
			}
			// The pending table must read as zero (nothing pending) when
			// EnableLPIs latches. Only the redistributor writes it after that,
			// so one clean of the zeroed table is all it needs (Linux cleans
			// it at allocation for the same reason).
			if (redistributor_bypasses_caches(pendReadback))
				gic_clean_dcache_poc((const void*)pending, pendingSize);

			gic_write32(frame + GICR_CTLR,
				gic_read32(frame + GICR_CTLR) | GICR_CTLR_ENABLE_LPIS);

			redistributors++;

			// Collections name their target either by physical redistributor
			// address or by the processor number the redistributor reports,
			// whichever each ITS wants (GITS_TYPER.PTA), so record both. One
			// per CPU, indexed by the CPU id (== the collection id), so MSIs can
			// be routed to any core -- not just the boot CPU.
			its_redistributor_target target;
			target.physical = framePhysical;
			target.processor = GICR_TYPER_PROC_NUM(typer);
			target.valid = true;
			const int32 cpu = cpu_for_affinity(affinity);
			if (cpu >= 0 && cpu < (int32)GIC_ITS_MAX_COLLECTIONS)
				fTargets[cpu] = target;

			if (affinity == bootAffinity) {
				fBootTarget = target;
				haveTarget = true;
			}

			if ((typer & GICR_TYPER_LAST) != 0)
				break;

			frame += gicrRegions[region].stride;
			framePhysical += gicrRegions[region].stride;
		}
	}

	if (!haveTarget) {
		ERROR("no redistributor for the boot cpu's affinity %#" B_PRIx32
			"; MSI will be unavailable\n", bootAffinity);
		return B_ERROR;
	}

	dprintf("gicv3-its: lpis enabled on %" B_PRIu32 " redistributor(s), %"
		B_PRIu32 " skipped as cpu-less, %" B_PRIu32 " lpi intid bits, %"
		B_PRIuSIZE " KiB of pending tables, boot redistributor %#"
		B_PRIxPHYSADDR " (processor %" B_PRIu64 ")\n", redistributors, skipped,
		fLpiIDBits, (redistributors * pendingSize) / 1024,
		fBootTarget.physical, fBootTarget.processor);

	// The count should be exactly the CPUs we run on. Anything else means the
	// affinity match above is not seeing what it thinks it is, and the
	// consequence -- LPIs enabled on the wrong set of redistributors -- is
	// quiet, so say it out loud here.
	if (redistributors != (uint32)smp_get_num_cpus()) {
		ERROR("lpis enabled on %" B_PRIu32 " redistributor(s) for %" B_PRId32
			" cpu(s)\n", redistributors, smp_get_num_cpus());
	}

	return B_OK;
}


// Commands are 32 bytes and consumed from a ring; GITS_CWRITER is the producer
// index in bytes and GITS_CREADR the consumer's.
status_t
GICv3ITSUnit::_SubmitCommand(const uint64* command)
{
	// One command's worth of ring manipulation is atomic against any other
	// submitter. The lock also lets SetVectorAffinity() re-route a vector from
	// an interrupts-disabled context without taking fLock (which may sleep):
	// the ring write, the CWRITER advance and the CREADR drain all happen while
	// interrupts are off, so a concurrent submit cannot interleave the ring.
	InterruptsSpinLocker locker(fCommandLock);

	if (fCommandQueueDead)
		return B_ERROR;

	const addr_t slot = fCommandQueue + fCommandIndex * GITS_CMD_SIZE;
	for (int i = 0; i < 4; i++)
		gic_write64(slot + i * 8, command[i]);

	// Make sure the command is visible to the ITS before the index advances.
	__asm__ __volatile__("dsb sy" ::: "memory");

	fCommandIndex = (fCommandIndex + 1) % (GITS_CMD_QUEUE_SIZE / GITS_CMD_SIZE);
	gic_write64(fRegs + GITS_CWRITER, fCommandIndex * GITS_CMD_SIZE);

	const uint64 target = fCommandIndex * GITS_CMD_SIZE;
	for (int i = 0; i < 1000000; i++) {
		const uint64 readr = gic_read64(fRegs + GITS_CREADR);
		if ((readr & ~0x1full) == target)
			return B_OK;
		if ((readr & 1) != 0) {
			ERROR("ITS id %" B_PRIu32 ": command queue stalled at %#" B_PRIx64
				" on command %#" B_PRIx64 "; no further commands will be sent "
				"to it\n", fTranslationID, readr, command[0]);
			fCommandQueueDead = true;
			return B_ERROR;
		}
	}

	ERROR("ITS id %" B_PRIu32 ": timed out waiting for the command queue to "
		"drain on command %#" B_PRIx64 "; no further commands will be sent to "
		"it\n", fTranslationID, command[0]);
	fCommandQueueDead = true;
	return B_TIMED_OUT;
}


// SYNC ensures earlier commands affecting a given redistributor have completed.
// A MAPTI to a new collection has to be synced against that collection's
// target, not always the boot CPU's.
status_t
GICv3ITSUnit::_Sync(uint64 target)
{
	uint64 command[4] = { GITS_CMD_SYNC, 0, target << 16, 0 };
	return _SubmitCommand(command);
}


status_t
GICv3ITSUnit::_MapDevice(uint32 deviceID, phys_addr_t itt, uint32 eventIDBits,
	bool valid)
{
	uint64 command[4];
	command[0] = GITS_CMD_MAPD | ((uint64)deviceID << 32);
	command[1] = eventIDBits - 1;
	// MAPD ITT_addr is bits [51:8]; keep the full architected width (was
	// truncated to [47:8], dropping [51:48]).
	command[2] = (itt & 0x000fffffffffff00ull)
		| (valid ? (1ull << 63) : 0);
	command[3] = 0;
	return _SubmitCommand(command);
}


status_t
GICv3ITSUnit::_MapCollection(uint32 collection, uint64 target, bool valid)
{
	uint64 command[4];
	command[0] = GITS_CMD_MAPC;
	command[1] = 0;
	command[2] = (uint64)collection | (target << 16)
		| (valid ? (1ull << 63) : 0);
	command[3] = 0;
	return _SubmitCommand(command);
}


status_t
GICv3ITSUnit::_MapInterrupt(uint32 deviceID, uint32 eventID, uint32 lpi,
	uint32 collection)
{
	uint64 command[4];
	command[0] = GITS_CMD_MAPTI | ((uint64)deviceID << 32);
	command[1] = (uint64)eventID | ((uint64)lpi << 32);
	command[2] = collection;
	command[3] = 0;
	return _SubmitCommand(command);
}


// Re-routes an already-mapped (DeviceID, EventID) to a different collection.
// Unlike MAPTI this keeps the LPI's existing ITT entry and only changes which
// collection -- and therefore which redistributor/CPU -- it is delivered to.
status_t
GICv3ITSUnit::_MoveInterrupt(uint32 deviceID, uint32 eventID, uint32 collection)
{
	uint64 command[4];
	command[0] = GITS_CMD_MOVI | ((uint64)deviceID << 32);
	command[1] = eventID;
	command[2] = collection;
	command[3] = 0;
	return _SubmitCommand(command);
}


// The counterpart of MAPTI: it removes the (DeviceID, EventID) entry from the
// device's ITT and clears the LPI's pending state. The architecture requires it
// before that EventID may be mapped again, which INVALL does not cover -- INVALL
// only makes the ITS re-read the property table, and never touches the ITT.
status_t
GICv3ITSUnit::_Discard(uint32 deviceID, uint32 eventID)
{
	uint64 command[4];
	command[0] = GITS_CMD_DISCARD | ((uint64)deviceID << 32);
	command[1] = eventID;
	command[2] = 0;
	command[3] = 0;
	return _SubmitCommand(command);
}


// INVALL names one collection (ICID, DW2[15:0]) and makes the redistributor
// that collection targets drop the LPI configuration it has cached, so it
// re-reads the property table. The SYNC against that same redistributor waits
// for it to finish (Linux its_send_invall(), whose SYNC goes to the
// collection's target). Each CPU has its own collection, and so its own
// redistributor and cache, on every ITS: invalidating collection 0 alone left
// every other CPU holding whatever it had cached (#1207).
status_t
GICv3ITSUnit::_InvalidateCollection(uint32 collection)
{
	uint64 command[4] = { GITS_CMD_INVALL, 0, (uint64)(collection & 0xffff),
		0 };
	status_t status = _SubmitCommand(command);
	if (status != B_OK)
		return status;
	return _Sync(fCollectionTargets[collection]);
}


// After a change to the shared LPI property table, every collection on this
// ITS is invalidated rather than only the ones the changed LPIs are routed to
// now: a redistributor may cache an LPI's configuration before it is ever
// delivered.
//
// Linux changes one LPI with INV (lpi_update_config() -> its_send_inv()) and
// keeps INVALL for its_cpu_init_collection(). INVALL of every collection is
// deliberately a superset of that here; do not "optimise" it to INV:
//  - INV reaches only the redistributor of the event's *current* collection,
//    so after SetVectorAffinity() (MOVI) the old CPU's redistributor keeps
//    whatever it cached;
//  - on free, INV needs the ITT entry, so it would have to precede DISCARD.
// It costs one INVALL and one SYNC per CPU, and is only paid when vectors are
// allocated or freed, never on the interrupt path.
//
// Stops at the first failure: the queue is then dead (see fCommandQueueDead),
// and carrying on would only cost more failures.
status_t
GICv3ITSUnit::_InvalidateCollections()
{
	for (uint32 collection = 0; collection < fCollectionCount; collection++) {
		const status_t status = _InvalidateCollection(collection);
		if (status != B_OK)
			return status;
	}
	return B_OK;
}


// Writes the property-table byte of the LPI behind vector `index`. Callers
// follow up with an INVALL (and a dsb before it), which is what makes the
// redistributors read the change; if one reads the table around the caches
// the byte is cleaned to the point of coherency here first (#1216).
void
GICv3ITS::_SetLpiConfig(uint32 index, uint8 config)
{
	volatile uint8* byte = (volatile uint8*)fPropertyTable + index;
	*byte = config;
	if (fPropertyTableNeedsClean)
		gic_clean_dcache_poc((const void*)byte, 1);
}


// Undoes one vector's worth of AllocateVectors(). The caller owns the INVALLs
// and SYNCs that have to follow, since releasing a run of vectors needs only one
// of each. Nothing happens for a vector that is not allocated: fVectorDevice and
// fVectorEvent are only meaningful while the bit is set, so a stray DISCARD
// built from them could unmap an event belonging to some other device.
void
GICv3ITS::_ReleaseVector(uint32 index)
{
	if ((fAllocated[index / 32] & (1u << (index % 32))) == 0)
		return;

	const uint32 lpi = GIC_LPI_BASE + index;
	_SetLpiConfig(index, GIC_PRIORITY_DEFAULT);

	// If the DISCARD did not go through, the ITT entry may still translate
	// the device's writes into this LPI, so the vector is kept allocated (its
	// LPI stays disabled) rather than handed to another device.
	if (fUnits[fVectorUnit[index]]->_Discard(fVectorDevice[index],
			fVectorEvent[index]) != B_OK) {
		ERROR("vector %" B_PRIu32 " (LPI %" B_PRIu32 ") could not be "
			"discarded; not reusing it\n", fVectorBase + index, lpi);
		return;
	}

	fAllocated[index / 32] &= ~(1u << (index % 32));
}


// With a two-level device table, the level-2 page covering a DeviceID has to
// exist before the MAPD that uses it. Pages are allocated on first use and
// never freed (they are shared by every DeviceID in their range). A page is
// one granule: at the 4K every metal so far accepts, 512 DeviceIDs for 8 KiB
// of contiguous memory (see gicv3_its_table.h).
status_t
GICv3ITSUnit::_EnsureDeviceTableLevel2(uint32 deviceID)
{
	if (!fDeviceTableIndirect)
		return B_OK;

	const uint32 index = deviceID / fDeviceLevel2Entries;
	uint64* level1 = (uint64*)fDeviceTable;
	if ((level1[index] & kItsLevel1Valid) != 0)
		return B_OK;

	area_id area;
	addr_t page;
	phys_addr_t physical;
	status_t status = allocate_its_table("gicv3-its-device-l2",
		fDeviceTableGranule, fDeviceTableGranule, area, page, physical);
	if (status != B_OK) {
		ERROR("unable to allocate a level-2 device table page\n");
		return status;
	}

	// Level-1 entry: Valid (bit 63) and the page's physical address in
	// [51:12]. The ITS reads it with its own (inner-shareable, cacheable)
	// accesses; make the zeroed page and the entry visible before the MAPD
	// (full-system dsb, as Linux its_alloc_table_entry() does).
	level1[index] = kItsLevel1Valid | (physical & 0x000ffffffffff000ull);
	asm volatile("dsb sy" ::: "memory");

	TRACE("device table: level-2 page %" B_PRIu32 " at %#" B_PRIxPHYSADDR
		"\n", index, physical);
	return B_OK;
}


its_device*
GICv3ITSUnit::_DeviceFor(uint32 requesterID)
{
	// requesterID is the DeviceID the fabric presents (the PCI bus manager
	// translates the BDF through the IORT). One wider than the device table can
	// address would index past the table's end. The table is sized from
	// GITS_TYPER.Devbits, so this means broken firmware tables or a clamp;
	// refuse it rather than let a MAPD alias onto, or run off, another device's
	// entry -- the failure surfaces as a device that gets no MSIs, which is far
	// easier to diagnose than silent interrupt cross-talk.
	if (fDeviceTableBits < 32
		&& requesterID >= (1u << fDeviceTableBits)) {
		ERROR("DeviceID %#" B_PRIx32 " exceeds the %" B_PRIu32 "-bit ITS "
			"device table\n", requesterID, fDeviceTableBits);
		return NULL;
	}

	for (int i = 0; i < GIC_ITS_MAX_DEVICES; i++) {
		if (fDevices[i].valid && fDevices[i].requester_id == requesterID)
			return &fDevices[i];
	}

	for (int i = 0; i < GIC_ITS_MAX_DEVICES; i++) {
		if (fDevices[i].valid)
			continue;

		// The ITT must be 256-byte aligned and large enough for every event
		// this device may raise.
		size_t size = GIC_ITS_EVENTS_PER_DEVICE * fIttEntrySize;
		if (size < 256)
			size = 256;

		area_id area;
		addr_t itt;
		phys_addr_t physical;
		if (allocate_its_table("gicv3-its-itt", size, 256, area, itt,
				physical) != B_OK) {
			return NULL;
		}

		if (_EnsureDeviceTableLevel2(requesterID) != B_OK) {
			delete_area(area);
			return NULL;
		}

		fDevices[i].requester_id = requesterID;
		fDevices[i].itt = itt;
		fDevices[i].itt_physical = physical;
		fDevices[i].valid = true;

		uint32 bits = 1;
		while ((1u << bits) < GIC_ITS_EVENTS_PER_DEVICE)
			bits++;

		if (_MapDevice(requesterID, physical, bits, true) != B_OK) {
			fDevices[i].valid = false;
			delete_area(area);
			return NULL;
		}

		dprintf("gicv3-its: ITS id %" B_PRIu32 ": mapped DeviceID %#" B_PRIx32
			", doorbell %#" B_PRIxPHYSADDR "\n", fTranslationID, requesterID,
			fTranslaterPhysical);
		TRACE("mapped device %#" B_PRIx32 " itt %#" B_PRIxPHYSADDR "\n",
			requesterID, physical);
		return &fDevices[i];
	}

	ERROR("out of device slots\n");
	return NULL;
}


status_t
GICv3ITS::AllocateVectors(uint32 count, uint32& startVector, uint64& address,
	uint32& data)
{
	// Without knowing which device will emit the message there is nothing to
	// program into the ITS; callers must use the requester-aware variant.
	return B_NOT_SUPPORTED;
}


status_t
GICv3ITS::AllocateVectors(uint32 requesterID, uint32 count,
	uint32& startVector, uint64& address, uint32& data)
{
	return AllocateVectors(MSI_ANY_CONTROLLER, requesterID, count, startVector,
		address, data);
}


// Which ITS this requester's MSIs must be programmed for. The IORT decides
// (gicv3_its_select.h); this only turns its answer into a running ITS, and says
// so when there is none, since a doorbell on the wrong ITS is silently dropped.
int32
GICv3ITS::_UnitFor(uint32 controllerID, uint32 requesterID)
{
	uint32 ids[GIC_ITS_MAX_UNITS];
	for (uint32 i = 0; i < fUnitCount; i++)
		ids[i] = fUnits[i]->fTranslationID;

	int32 index = its_select_unit(ids, fUnitCount, controllerID);
	if (index < 0)
		index = 0;

	// Any answer other than the ITS the IORT names is a guess, and an MSI on
	// the wrong ITS is silently dropped (#1181), so never make it quietly. With
	// a single ITS in the MADT a differing ID is a firmware quirk and that ITS
	// is the only possible target; otherwise the named one did not come up.
	const uint32 chosen = fUnits[index]->fTranslationID;
	if (controllerID != MSI_ANY_CONTROLLER && controllerID != chosen) {
		if (fConfiguredCount <= 1) {
			dprintf("gicv3-its: DeviceID %#" B_PRIx32 ": the IORT names ITS id %"
				B_PRIu32 " but the only ITS is id %" B_PRIu32 "; using it\n",
				requesterID, controllerID, chosen);
		} else {
			ERROR("DeviceID %#" B_PRIx32 ": the IORT routes it to ITS id %"
				B_PRIu32 ", which is not running; using ITS id %" B_PRIu32
				", so its MSIs will probably be lost\n", requesterID,
				controllerID, chosen);
		}
	}

	return index;
}


status_t
GICv3ITS::AllocateVectors(uint32 controllerID, uint32 requesterID,
	uint32 count, uint32& startVector, uint64& address, uint32& data)
{
	if (count == 0 || count > GIC_ITS_EVENTS_PER_DEVICE)
		return B_BAD_VALUE;

	// A mutex rather than a spinlock: every path from here reaches
	// _SubmitCommand(), which spins on GITS_CREADR for as long as it takes the
	// ITS to drain the queue, and this is only ever called from a driver's
	// attach path -- msi_allocate_vectors_for_device() is reached through the
	// PCI bus manager, which maps areas immediately either side of the call, so
	// the caller can already block and interrupts are enabled.
	MutexLocker locker(fLock);
	const bigtime_t allocateStart = system_time();

	const int32 unitIndex = _UnitFor(controllerID, requesterID);
	GICv3ITSUnit* unit = fUnits[unitIndex];

	its_device* device = unit->_DeviceFor(requesterID);
	if (device == NULL)
		return B_NO_MEMORY;

	// Find a run of free vectors.
	int32 found = -1;
	for (uint32 base = 0; base + count <= GIC_ITS_MAX_VECTORS; base++) {
		bool free = true;
		for (uint32 i = 0; i < count && free; i++) {
			if ((fAllocated[(base + i) / 32] & (1u << ((base + i) % 32))) != 0)
				free = false;
		}
		if (free) {
			found = base;
			break;
		}
	}
	if (found < 0)
		return B_BUSY;

	for (uint32 i = 0; i < count; i++) {
		const uint32 index = found + i;
		const uint32 lpi = GIC_LPI_BASE + index;

		// Spread this device's events across the per-CPU collections so its
		// interrupts do not all pile onto the boot CPU. A device's events are
		// numbered from zero, so event 0 lands on CPU 0, event 1 on CPU 1, and
		// so on -- for ENA that puts the io queue's interrupt on a non-boot CPU
		// while the management interrupt stays on CPU 0.
		const uint32 collection = i % unit->fCollectionCount;

		fAllocated[index / 32] |= 1u << (index % 32);
		fVectorDevice[index] = requesterID;
		fVectorEvent[index] = i;
		fVectorCollection[index] = collection;
		fVectorUnit[index] = (uint8)unitIndex;

		// Enable the LPI in the shared configuration table before it is
		// mapped, then let the ITS pick the change up.
		_SetLpiConfig(index, GIC_PRIORITY_DEFAULT | GIC_LPI_CONFIG_ENABLE);

		status_t status = unit->_MapInterrupt(requesterID, i, lpi, collection);
		const bool mapped = status == B_OK;
		if (mapped) {
			// A MAPTI to a new collection takes effect once it is synced
			// against that collection's redistributor target. A SYNC that
			// fails leaves the queue dead (fCommandQueueDead), so the
			// allocation fails here rather than at the next command (#1220).
			status = unit->_Sync(unit->fCollectionTargets[collection]);
		}
		if (status != B_OK) {
			// Returning with the earlier vectors still committed would leak
			// them for the rest of the boot -- FreeVectors() is never called
			// for a request that failed -- and leave their LPIs enabled in the
			// shared property table with nothing mapped behind them. A MAPTI
			// that failed gets its LPI disabled but no DISCARD: a stalled one
			// was not executed, so its vector is free again; one that timed
			// out may still be executed by an ITS that is merely slow, so its
			// vector is kept, like one whose DISCARD fails. A MAPTI whose SYNC
			// failed was consumed, so it is released like the earlier ones.
			// The byte goes through _SetLpiConfig() like every other
			// property-table write, so it is cleaned to PoC if a redistributor
			// reads around the caches (#1216).
			if (!mapped) {
				_SetLpiConfig(index, GIC_PRIORITY_DEFAULT);
				if (status != B_TIMED_OUT)
					fAllocated[index / 32] &= ~(1u << (index % 32));
			}

			const uint32 release = mapped ? i + 1 : i;
			for (uint32 j = 0; j < release; j++)
				_ReleaseVector((uint32)found + j);

			__asm__ __volatile__("dsb sy" ::: "memory");

			unit->_InvalidateCollections();

			return status;
		}
	}

	__asm__ __volatile__("dsb sy" ::: "memory");

	// Without these INVALLs a redistributor may keep the LPIs disabled that
	// were just enabled, so the device would never interrupt; if they did not
	// complete the queue is dead, and the allocation is undone rather than
	// reported as working (#1220). The DISCARDs cannot reach a dead queue
	// either, so _ReleaseVector() only disables the LPIs and keeps the vectors.
	status_t status = unit->_InvalidateCollections();
	if (status != B_OK) {
		ERROR("ITS id %" B_PRIu32 ": invalidating the LPI configuration for "
			"DeviceID %#" B_PRIx32 " failed: %s; not using its vectors\n",
			unit->fTranslationID, requesterID, strerror(status));
		for (uint32 j = 0; j < count; j++)
			_ReleaseVector((uint32)found + j);
		__asm__ __volatile__("dsb sy" ::: "memory");
		return status;
	}

	startVector = fVectorBase + found;
	address = unit->fTranslaterPhysical;
	data = 0;	// EventIDs are per device and start at zero

	dprintf("gicv3-its: ITS id %" B_PRIu32 ": allocated %" B_PRIu32 " vector(s) "
		"from %" B_PRIu32 " for DeviceID %#" B_PRIx32 " in %" B_PRId64 " us\n",
		unit->fTranslationID, count, startVector, requesterID,
		system_time() - allocateStart);
	return B_OK;
}


void
GICv3ITS::FreeVectors(uint32 count, uint32 startVector)
{
	MutexLocker locker(fLock);
	const bigtime_t freeStart = system_time();
	const uint32 requested = count;

	// Every ITS a released vector was mapped on needs its collections
	// invalidated; a run of vectors normally belongs to one device, and so to
	// one ITS. With nothing released, the first ITS gets them, as it always
	// did.
	uint32 unitMask = 0;
	int32 index = (int32)startVector - fVectorBase;
	while (count > 0 && index >= 0 && index < GIC_ITS_MAX_VECTORS) {
		if ((fAllocated[index / 32] & (1u << (index % 32))) != 0)
			unitMask |= 1u << fVectorUnit[index];
		_ReleaseVector((uint32)index);

		index++;
		count--;
	}
	if (unitMask == 0)
		unitMask = 1;

	__asm__ __volatile__("dsb sy" ::: "memory");

	_InvalidateUnits(unitMask);

	dprintf("gicv3-its: freed %" B_PRIu32 " vector(s) from %" B_PRIu32 " in %"
		B_PRId64 " us\n", requested, startVector, system_time() - freeStart);
}


void
GICv3ITS::_InvalidateUnits(uint32 unitMask)
{
	for (uint32 i = 0; i < fUnitCount; i++) {
		if ((unitMask & (1u << i)) == 0)
			continue;
		fUnits[i]->_InvalidateCollections();
	}
}


int32
GICv3ITS::VectorForLpi(uint32 intid) const
{
	const uint32 index = intid - GIC_LPI_BASE;
	if (intid < GIC_LPI_BASE || index >= GIC_ITS_MAX_VECTORS)
		return -1;

	return fVectorBase + index;
}


int32
GICv3ITS::CurrentCpuForVector(int32 vector) const
{
	const int32 index = vector - fVectorBase;
	if (vector < fVectorBase || index >= GIC_ITS_MAX_VECTORS)
		return -1;

	if ((fAllocated[index / 32] & (1u << (index % 32))) == 0)
		return -1;

	// A collection was mapped one-to-one onto each CPU, so the collection id an
	// event was routed to is the CPU id it is delivered on.
	return (int32)fVectorCollection[index];
}


int32
GICv3ITS::SetVectorAffinity(int32 vector, int32 cpu)
{
	const int32 index = vector - fVectorBase;
	if (vector < fVectorBase || index >= GIC_ITS_MAX_VECTORS)
		return -1;

	if ((fAllocated[index / 32] & (1u << (index % 32))) == 0)
		return -1;

	GICv3ITSUnit* unit = fUnits[fVectorUnit[index]];

	// Collection id == cpu id, but the ITS may hold fewer collections than
	// there are CPUs. If the requested CPU has no collection of its own, fold
	// it onto one that exists so the interrupt still lands somewhere sane --
	// and report the CPU actually targeted, never the one we could not reach.
	if (unit->fCollectionCount == 0)
		return (int32)fVectorCollection[index];
	uint32 collection = (uint32)cpu;
	if (collection >= unit->fCollectionCount)
		collection %= unit->fCollectionCount;

	// Already there: nothing to move, and re-issuing MOVI would be needless
	// command-queue traffic from the (possibly hot) affinity dispatch.
	if (fVectorCollection[index] == collection)
		return (int32)collection;

	// Re-route the mapped event to the new collection, then make the change
	// visible by syncing against that collection's redistributor. MOVI keeps
	// the ITT entry, so no MAPTI/DISCARD is needed. Issued under fCommandLock
	// (inside _SubmitCommand) only, so this is safe with interrupts disabled.
	status_t status = unit->_MoveInterrupt(fVectorDevice[index],
		fVectorEvent[index], collection);
	if (status != B_OK) {
		// A stalled MOVI was not executed, so the vector still targets its old
		// collection. One that timed out (#1220) may yet be executed by an ITS
		// that is merely slow, and nothing tells us if it was: the old CPU is
		// then a guess. It is kept because the queue is dead now
		// (fCommandQueueDead) -- nothing can move the vector again, and all
		// that rides on the record is which CPU the affinity code believes
		// takes the interrupt, not whether it is delivered.
		return (int32)fVectorCollection[index];
	}
	// The MOVI was consumed, so the vector now targets the new collection even
	// if this SYNC fails; it only waits for the redistributor to catch up.
	unit->_Sync(unit->fCollectionTargets[collection]);

	fVectorCollection[index] = collection;
	return (int32)collection;
}
