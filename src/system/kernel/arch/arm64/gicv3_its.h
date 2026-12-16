/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef ARCH_ARM64_GICV3_ITS_H
#define ARCH_ARM64_GICV3_ITS_H

#include <SupportDefs.h>
#include <arch/generic/msi.h>
#include <boot/interrupt_controller.h>
#include <lock.h>

#include "gicv3_regs.h"


// Number of MSI vectors the ITS hands out. Each one consumes an LPI and an
// entry in the kernel's I/O interrupt vector space.
#define GIC_ITS_MAX_VECTORS		256

// Devices the ITS will track. Each gets its own Interrupt Translation Table.
#define GIC_ITS_MAX_DEVICES		32

// Events per device, and therefore the size of each device's ITT.
#define GIC_ITS_EVENTS_PER_DEVICE	32

// Upper bound on the per-CPU ITS collections. One collection is mapped per CPU
// so MSIs can be spread across cores; this caps the fixed collection-target
// array and matches the arm64 SMP_MAX_CPUS (asserted in the implementation).
#define GIC_ITS_MAX_COLLECTIONS		256

// ITSes driven at once. Each has its own tables and command queue; they share
// the LPI space and the vectors above. See gicv3_its_select.h for which one a
// device uses.
#define GIC_ITS_MAX_UNITS			INTC_MAX_ITS

// The DeviceID the ITS keys its device table on is the value the requester
// (via the root-complex and SMMU RID->DeviceID translation described by the
// platform IORT) presents at GITS_TRANSLATER -- it is NOT something software
// chooses. The MAPD DeviceID we program therefore has to equal whatever the
// fabric presents. The PCI bus manager looks it up in the IORT (ECAM
// controller, IORT.cpp) and falls back to the bare 16-bit BDF where there is no
// map: Nitro and c7g.metal present the BDF, c8g.metal-24xl presents 0x30000 + BDF on
// segment 3 (#1172). Never synthesise one with a fixed shift (#260: on c9g the
// segment is not in the DeviceID and the ITS has only 16 bits). The device
// table is sized from GITS_TYPER.Devbits; see gicv3_its_table.h.


struct its_device {
	uint32		requester_id;
	addr_t		itt;
	phys_addr_t	itt_physical;
	bool		valid;
};


class GICv3ITS;


// The redistributor a CPU's collection targets, in both of the forms an ITS
// may want (GITS_TYPER.PTA): the RD_base physical address, or the processor
// number the redistributor reports. Redistributors are shared by every ITS, so
// these are recorded once and each ITS picks the form it uses.
struct its_redistributor_target {
	phys_addr_t	physical;
	uint64		processor;
	bool		valid;
};


// One ITS: its registers, device/collection tables, command queue, and the
// devices mapped on it. A machine may have several (c9g.metal-48xl has six,
// #1181); the IORT says which one each PCI root complex is wired to, by the
// MADT GIC ITS ID kept here as fTranslationID. LPI numbers, the LPI
// configuration and pending tables and the kernel vectors are shared by all of
// them and live in GICv3ITS.
class GICv3ITSUnit {
public:
			status_t			Init(phys_addr_t regs, size_t size,
									uint32 translationID);
			// MAPC every CPU's collection on this ITS, once the redistributors
			// are set up.
			status_t			MapCollections(
									const its_redistributor_target* targets,
									uint32 targetCount);

			// Releases everything Init() set up, for an ITS being given up on.
			void				Teardown();

			uint32				TranslationID() const
									{ return fTranslationID; }
			phys_addr_t			TranslaterPhysical() const
									{ return fTranslaterPhysical; }

private:
	friend class GICv3ITS;

			status_t			_InitTables();
			status_t			_InitCommandQueue();

			its_device*			_DeviceFor(uint32 requesterID);
			status_t			_EnsureDeviceTableLevel2(uint32 deviceID);

			status_t			_SubmitCommand(const uint64* command);
			status_t			_Sync(uint64 target);
			status_t			_MapDevice(uint32 deviceID, phys_addr_t itt,
									uint32 eventIDBits, bool valid);
			status_t			_MapCollection(uint32 collection,
									uint64 target, bool valid);
			status_t			_MapInterrupt(uint32 deviceID, uint32 eventID,
									uint32 lpi, uint32 collection);
			status_t			_MoveInterrupt(uint32 deviceID, uint32 eventID,
									uint32 collection);
			status_t			_Discard(uint32 deviceID, uint32 eventID);
			status_t			_InvalidateCollection(uint32 collection);
			status_t			_InvalidateCollections();

			// Guards a single command-ring submission (fCommandIndex, CWRITER,
			// the CREADR drain). Held only across one _SubmitCommand(), never
			// while sleeping, so SetVectorAffinity() can re-route a vector with
			// interrupts disabled without taking GICv3ITS::fLock.
			// AllocateVectors() holds that lock for its bookkeeping and this
			// briefly per command underneath.
			spinlock			fCommandLock;

			// Set once a command stalls or times out. After either, CWRITER
			// already points past a command the ITS never consumed, so nothing
			// later on this ring can complete: every further submission fails at
			// once instead of spinning out another timeout with interrupts off.
			bool				fCommandQueueDead;

			addr_t				fRegs;
			phys_addr_t			fTranslaterPhysical;
			uint32				fTranslationID;

			// What Teardown() frees: the register mapping, the BASER tables and
			// the command queue.
			area_id				fRegsArea;
			area_id				fTableAreas[GITS_BASER_COUNT];
			uint32				fTableAreaCount;
			area_id				fCommandQueueArea;

			// What Init() actually programmed, so Teardown() only ever writes
			// back registers the kernel set (never firmware's), and only on an
			// ITS that was seen quiescent. fSeenQuiescent is "was quiescent once,
			// so safe to program", not the live state. fBaserProgrammed has bit
			// n set while GITS_BASER<n> holds a valid table of ours.
			bool				fSeenQuiescent;
			uint8				fBaserProgrammed;
			bool				fCommandQueueProgrammed;

			uint32				fIttEntrySize;
			uint32				fEventIDBits;
			uint32				fDeviceIDBits;
			// DeviceID bits the device table actually spans, taken from the
			// table geometry the ITS finally accepted (a 256-page flat table can
			// hold fewer entries than the requested width). A requester ID wider
			// than this cannot be mapped without indexing past the table, so it
			// is rejected in _DeviceFor().
			uint32				fDeviceTableBits;
			bool				fPhysicalTargetAddress;

			// The device table itself. With a two-level table fDeviceTable is
			// the level-1 array and level-2 pages (fDeviceTableGranule bytes,
			// fDeviceLevel2Entries devices each) are allocated on first use.
			addr_t				fDeviceTable;
			bool				fDeviceTableIndirect;
			size_t				fDeviceTableGranule;
			uint32				fDeviceLevel2Entries;

			// One collection per CPU, each targeting that CPU's redistributor,
			// so MSIs can be spread across cores. Collection id == cpu id.
			// fMaxCollections is what the ITS can hold.
			uint64				fCollectionTargets[GIC_ITS_MAX_COLLECTIONS];
			uint32				fCollectionCount;
			uint32				fMaxCollections;

			addr_t				fCommandQueue;
			phys_addr_t			fCommandQueuePhysical;
			uint32				fCommandIndex;

			its_device			fDevices[GIC_ITS_MAX_DEVICES];
};


class GICv3ITS : public MSIInterface {
public:
	virtual						~GICv3ITS() {}

			// Brings up every ITS in `its` (MADT order) that works, and the LPI
			// state they share. Fails only if none does.
			status_t			Init(const gic_its_info* its, uint32 itsCount,
									addr_t gicdRegs,
									const gicr_region* gicrRegions,
									uint32 gicrRegionCount,
									size_t gicrStride);

			// MSIInterface
			status_t			AllocateVectors(uint32 count,
									uint32& startVector, uint64& address,
									uint32& data);
			status_t			AllocateVectors(uint32 requesterID,
									uint32 count, uint32& startVector,
									uint64& address, uint32& data);
			// controllerID is the MADT GIC ITS ID the IORT routes the
			// requester to, or MSI_ANY_CONTROLLER. The doorbell returned in
			// `address` is that ITS's GITS_TRANSLATER.
			status_t			AllocateVectors(uint32 controllerID,
									uint32 requesterID, uint32 count,
									uint32& startVector, uint64& address,
									uint32& data);
			void				FreeVectors(uint32 count, uint32 startVector);

			// Translates an incoming LPI INTID into the kernel interrupt
			// vector it was allocated against, or a negative value if the
			// INTID does not belong to us.
			int32				VectorForLpi(uint32 intid) const;

			// Reports the CPU an allocated MSI vector currently targets, via
			// the ITS collection it was mapped to (collection id == cpu id), or
			// a negative value if the vector is not one of ours. Reads only
			// state fixed at allocation, so it is safe from the interrupt path.
			int32				CurrentCpuForVector(int32 vector) const;

			// Re-routes an allocated MSI vector to the collection that targets
			// the requested CPU (collection id == cpu id) with a MOVI, and
			// returns the CPU it now targets. If the ITS holds fewer collections
			// than there are CPUs the request may fold onto one it can address;
			// the return is always the CPU actually targeted, never negative.
			// Issues ITS commands under a spinlock only (never the fLock mutex),
			// so it is callable with interrupts disabled from the affinity
			// dispatch -- unlike AllocateVectors(), which may sleep.
			int32				SetVectorAffinity(int32 vector, int32 cpu);

private:
			status_t			_InitLpis(addr_t gicdRegs,
									const gicr_region* gicrRegions,
									uint32 gicrRegionCount,
									size_t gicrStride);

			void				_DropUnits();

			int32				_UnitFor(uint32 controllerID,
									uint32 requesterID);

			void				_ReleaseVector(uint32 index);
			void				_SetLpiConfig(uint32 index, uint8 config);
			void				_InvalidateUnits(uint32 unitMask);

			// Guards the vector allocator (fAllocated bitmap, every unit's
			// fDevices, and the sleeping ITT/table allocations) against
			// concurrent AllocateVectors()/FreeVectors() callers. Not taken by
			// VectorForLpi(), which runs from the interrupt path and only reads
			// state that Init() fixes once.
			mutex				fLock;

			GICv3ITSUnit*		fUnits[GIC_ITS_MAX_UNITS];
			uint32				fUnitCount;
			// How many ITSes the firmware described (capped), so a device wired
			// to one that did not come up is reported, not silently re-routed.
			uint32				fConfiguredCount;

			// Each CPU's redistributor, indexed by cpu id (== collection id).
			its_redistributor_target fTargets[GIC_ITS_MAX_COLLECTIONS];
			its_redistributor_target fBootTarget;

			addr_t				fPropertyTable;
			phys_addr_t			fPropertyTablePhysical;
			// Set once any redistributor downgraded GICR_PROPBASER to
			// non-cacheable, or to a shareability other than Inner
			// Shareable (#1216): it then reads the
			// property table around our caches, so every byte written to it
			// is cleaned to the point of coherency before the INVALL that
			// makes the redistributor read it.
			bool				fPropertyTableNeedsClean;
			uint32				fLpiIDBits;

			int32				fVectorBase;
			uint32				fAllocated[GIC_ITS_MAX_VECTORS / 32];
			uint32				fVectorDevice[GIC_ITS_MAX_VECTORS];
			uint32				fVectorEvent[GIC_ITS_MAX_VECTORS];
			uint32				fVectorCollection[GIC_ITS_MAX_VECTORS];
			uint8				fVectorUnit[GIC_ITS_MAX_VECTORS];
};


#endif /* ARCH_ARM64_GICV3_ITS_H */
