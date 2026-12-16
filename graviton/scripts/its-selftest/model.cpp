/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 *
 * Host-side model of GICv3 ITSes and redistributors, driving the real
 * src/system/kernel/arch/arm64/gicv3_its.cpp through its public interface
 * (GICv3ITS::Init, AllocateVectors, FreeVectors, SetVectorAffinity). Built and
 * run by graviton/scripts/haiku-its-selftest; see that script for what it
 * covers and what it leaves to hardware.
 *
 * The model is deliberately the least forgiving GIC the architecture allows
 * (Arm IHI 0069, GICv3/v4 spec):
 *  - a redistributor may cache LPI configuration at any time once
 *    GICR_CTLR.EnableLPIs is set, so it caches every LPI's byte when LPIs are
 *    enabled and again whenever an LPI is mapped or moved to it, and only
 *    forgets it on INVALL (of a collection that targets it) or INV;
 *  - writing GITS_BASER<n> or GITS_CBASER while the ITS is enabled or not
 *    quiescent is recorded as a violation (UNPREDICTABLE in the spec);
 *  - freeing memory a valid GITS_BASER<n> or GITS_CBASER still points at is a
 *    violation (the ITS may be reading it).
 */

#include <array>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "gicv3_its.h"
#include "gicv3_regs.h"


// #pragma mark - world


static const addr_t kItsMmioBase = 0x7e0000000000ull;
static const addr_t kItsMmioStride = 0x100000ull;
static const addr_t kGicdMmio = 0x7d0000000000ull;
static const addr_t kGicrMmio = 0x7c0000000000ull;
static const phys_addr_t kGicrPhysical = 0x40000000000ull;
static const size_t kGicrStride = 0x20000;


struct ModelIts {
	phys_addr_t	base;
	uint32		id;

	// Fault injection.
	bool		neverQuiet;			// GITS_CTLR.Quiescent is never set
	bool		stuckOnceEnabled;	// quiet at boot, never again once enabled
	int			failMapcAt;			// the Nth MAPC stalls the queue (sticky)
	int			failMaptiAt;		// the Nth MAPTI stalls the queue (sticky)
	int			hangMaptiAt;		// the queue stops at the Nth MAPTI, no
									// Stalled bit, and never moves again
	int			hangDiscardAt;		// the same at the Nth DISCARD
	int			hangSyncAt;			// ... at the Nth SYNC
	int			hangInvallAt;		// ... at the Nth INVALL
	// GITS_BASER fault injection (#1180): Indirect is RES0 (no two-level
	// tables), and the ITS supports only one page size, which every
	// GITS_BASER write reads back with instead of the one asked for.
	bool		noIndirect;
	bool		forcePageSize;
	uint64		forcedPageSize;		// GITS_BASER_PAGE_SIZE_*
	int			discardCount;
	int			syncCount;
	int			invallCount;
	bool		hung;
	int			submissionsWhileHung;	// CWRITER writes once hung: each
									// one is a submission that times out

	bool		everEnabled;
	int			mapcCount;
	int			maptiCount;

	uint32		ctlr;
	uint64		typer;
	uint64		baser[GITS_BASER_COUNT];
	uint64		cbaser;
	uint64		cwriter;
	uint64		creadr;

	int			tableWrites;
	std::vector<std::string> violations;

	std::map<uint32, uint32> collections;		// ICID -> RD index
	std::set<uint32> devices;
	std::map<uint64, std::pair<uint32, uint32> > itt;	// dev:event -> lpi, ICID
	std::vector<std::array<uint64, 4> > commands;

	bool Quiescent() const
	{
		if (neverQuiet)
			return false;
		if (stuckOnceEnabled && everEnabled)
			return false;
		return (ctlr & GITS_CTLR_ENABLED) == 0;
	}
};


struct ModelRedistributor {
	// Fault injection (#1216): the redistributor downgrades PROPBASER /
	// PENDBASER to bypassAttrs (InnerCache and Shareability fields; Normal
	// Non-cacheable, Non-shareable unless a test picks otherwise) and reads
	// those tables around the CPU caches -- it sees only what was cleaned to
	// PoC.
	bool		propBypassesCaches;
	bool		pendBypassesCaches;
	uint64		bypassAttrs;

	uint64		mpidr;
	uint64		propbaser;
	uint64		pendbaser;
	uint32		ctlr;
	std::map<uint32, uint8> cache;		// LPI INTID -> cached config byte
};


struct ModelArea {
	uint8*		memory;
	size_t		size;
	bool		freed;
	std::string	name;
};


static std::vector<ModelIts> sIts;
static std::vector<ModelRedistributor> sRds;
static std::map<area_id, ModelArea> sAreas;
static area_id sNextArea;
static std::vector<std::string> sGlobalViolations;
static std::string sLog;
static bool sVerbose;
static bigtime_t sTime;
static int32 sCpuCount;
static MSIInterface* sInterface;
// What MPIDR_EL1 reads on the boot CPU; normally CPU 0's, but a test can make
// it name no redistributor at all (#1215).
static uint64 sBootMpidr;
static bool sFailVectorAllocation;

// What a redistributor that bypasses the caches sees of the LPI property
// table: the bytes as of the last clean to PoC of each, starting as the area's
// fill (the driver's memset stays in the cache until it is cleaned). Indexed
// by LPI - GIC_LPI_BASE.
static std::vector<uint8> sPropertyAtPoc;
// Every gic_clean_dcache_poc() range, in order.
static std::vector<std::pair<uint64, size_t> > sCleans;

cpu_ent gCPU[SMP_MAX_CPUS];


static void
reset_world(int32 cpus)
{
	sIts.clear();
	sRds.clear();
	for (auto& area : sAreas)
		free(area.second.memory);
	sAreas.clear();
	sNextArea = 1;
	sGlobalViolations.clear();
	sLog.clear();
	sTime = 1000000;
	sCpuCount = cpus;
	sInterface = NULL;
	sPropertyAtPoc.clear();
	sCleans.clear();
	sFailVectorAllocation = false;

	memset(gCPU, 0, sizeof(gCPU));
	sRds.resize(cpus);
	for (int32 i = 0; i < cpus; i++) {
		// Aff0 counts to 16 and Aff1 above it, like Graviton's clusters; the
		// layout only has to be unique.
		gCPU[i].arch.mpidr = (uint64)(i % 16) | ((uint64)(i / 16) << 8);
		sRds[i].mpidr = gCPU[i].arch.mpidr;
		sRds[i].bypassAttrs = GICR_BASER_CACHE_NC;
	}
	sBootMpidr = gCPU[0].arch.mpidr;
}


static ModelIts&
add_its(uint32 id)
{
	ModelIts its = {};
	its.base = 0x10000000000ull + sIts.size() * 0x100000ull;
	its.id = id;
	// Physical LPIs, 8-byte ITT entries, 16 EventID bits, 16 DeviceID bits,
	// PTA = 0 (collections target processor numbers), no HCC, no CIL.
	its.typer = GITS_TYPER_PHYSICAL | (7ull << 4) | (15ull << 8) | (15ull << 13);
	// BASER0 device table, BASER1 collection table, both 8-byte entries.
	its.baser[0] = ((uint64)GITS_BASER_TYPE_DEVICE << 56) | (7ull << 48);
	its.baser[1] = ((uint64)GITS_BASER_TYPE_COLLECTION << 56) | (7ull << 48);
	sIts.push_back(its);
	return sIts.back();
}


static void
violation(const std::string& what)
{
	sGlobalViolations.push_back(what);
}


static uint64
baser_address(uint64 baser)
{
	if ((baser & GITS_BASER_PAGE_SIZE_MASK) == GITS_BASER_PAGE_SIZE_64K) {
		return (baser & 0x0000ffffffff0000ull)
			| (((baser >> 12) & 0xf) << 48);
	}
	return baser & 0x0000fffffffff000ull;
}


static bool
area_contains(const ModelArea& area, uint64 address)
{
	const uint64 start = (uint64)(addr_t)area.memory;
	return address >= start && address < start + area.size;
}


static uint8*
physical_to_host(uint64 address)
{
	// create_area() hands out host memory and get_memory_map() reports its
	// address as the physical one, so the two are the same here.
	return (uint8*)(addr_t)address;
}


static uint64
property_table()
{
	// Every redistributor is given the same table.
	return sRds[0].propbaser & 0x000ffffffffff000ull;
}


static uint8
property_byte(uint32 lpi)
{
	return physical_to_host(property_table())[lpi - GIC_LPI_BASE];
}


// The byte as this redistributor reads it.
static uint8
property_byte_seen_by(uint32 rd, uint32 lpi)
{
	if (!sRds[rd].propBypassesCaches)
		return property_byte(lpi);
	const uint32 offset = lpi - GIC_LPI_BASE;
	return offset < sPropertyAtPoc.size() ? sPropertyAtPoc[offset] : 0xa5;
}


static void
cache_config(uint32 rd, uint32 lpi)
{
	if (rd >= sRds.size() || (sRds[rd].ctlr & GICR_CTLR_ENABLE_LPIS) == 0)
		return;
	sRds[rd].cache[lpi] = property_byte_seen_by(rd, lpi);
}


// #1216: every byte of the property table a cache-bypassing redistributor
// reads must already be at PoC when it is told to read it.
static void
check_property_at_poc(uint32 rd, const char* when)
{
	if (!sRds[rd].propBypassesCaches)
		return;
	for (uint32 i = 0; i < GIC_ITS_MAX_VECTORS; i++) {
		if (property_byte_seen_by(rd, GIC_LPI_BASE + i)
				!= property_byte(GIC_LPI_BASE + i)) {
			char buffer[160];
			snprintf(buffer, sizeof(buffer), "%s: redistributor %u reads LPI %u "
				"as %#x at PoC, the cache has %#x (not cleaned)", when, rd,
				GIC_LPI_BASE + i, property_byte_seen_by(rd, GIC_LPI_BASE + i),
				property_byte(GIC_LPI_BASE + i));
			violation(buffer);
			return;
		}
	}
}


// #pragma mark - ITS command execution


static void
execute(ModelIts& its, const uint64* c)
{
	std::array<uint64, 4> copy = { c[0], c[1], c[2], c[3] };
	its.commands.push_back(copy);

	const uint32 device = (uint32)(c[0] >> 32);
	const uint32 event = (uint32)c[1];
	const uint64 key = ((uint64)device << 32) | event;

	switch (c[0] & 0xff) {
		case GITS_CMD_MAPD:
			if ((c[2] >> 63) != 0)
				its.devices.insert(device);
			else
				its.devices.erase(device);
			break;
		case GITS_CMD_MAPC:
		{
			const uint32 icid = (uint32)(c[2] & 0xffff);
			if ((c[2] >> 63) != 0)
				its.collections[icid] = (uint32)((c[2] >> 16) & 0xffffffffull);
			else
				its.collections.erase(icid);
			break;
		}
		case GITS_CMD_MAPTI:
		{
			const uint32 lpi = (uint32)(c[1] >> 32);
			const uint32 icid = (uint32)(c[2] & 0xffff);
			if (its.devices.count(device) == 0)
				violation("MAPTI for an unmapped DeviceID");
			its.itt[key] = std::make_pair(lpi, icid);
			auto target = its.collections.find(icid);
			if (target != its.collections.end())
				cache_config(target->second, lpi);
			break;
		}
		case GITS_CMD_MOVI:
		{
			auto entry = its.itt.find(key);
			if (entry == its.itt.end()) {
				violation("MOVI of an unmapped event");
				break;
			}
			entry->second.second = (uint32)(c[2] & 0xffff);
			auto target = its.collections.find(entry->second.second);
			if (target != its.collections.end())
				cache_config(target->second, entry->second.first);
			break;
		}
		case GITS_CMD_DISCARD:
			its.itt.erase(key);
			break;
		case GITS_CMD_INV:
		{
			auto entry = its.itt.find(key);
			if (entry == its.itt.end())
				break;
			auto target = its.collections.find(entry->second.second);
			if (target != its.collections.end()
				&& target->second < sRds.size()) {
				sRds[target->second].cache.erase(entry->second.first);
			}
			break;
		}
		case GITS_CMD_INVALL:
		{
			auto target = its.collections.find((uint32)(c[2] & 0xffff));
			if (target != its.collections.end()
				&& target->second < sRds.size()) {
				const uint32 rd = target->second;
				check_property_at_poc(rd, "INVALL");
				sRds[rd].cache.clear();
				// One that reads around the caches re-reads at once, so
				// whatever it finds at PoC is what it keeps.
				if (sRds[rd].propBypassesCaches) {
					for (uint32 i = 0; i < GIC_ITS_MAX_VECTORS; i++)
						cache_config(rd, GIC_LPI_BASE + i);
				}
			}
			break;
		}
		case GITS_CMD_SYNC:
			break;
		default:
			violation("unknown ITS command");
			break;
	}
}


static void
process_queue(ModelIts& its)
{
	if ((its.creadr & 1) != 0)
		return;		// a stalled queue stays stalled (no CWRITER.Retry here)
	if (its.hung) {
		its.submissionsWhileHung++;
		return;
	}
	// An ITS only reads its command queue while it is enabled.
	if ((its.ctlr & GITS_CTLR_ENABLED) == 0)
		return;

	const uint64 base = its.cbaser & 0x000ffffffffff000ull;
	const uint64 size = ((its.cbaser & 0xff) + 1) * 4096;
	if ((its.cbaser & GITS_CBASER_VALID) == 0) {
		violation("CWRITER written with no valid command queue");
		return;
	}

	while (its.creadr != its.cwriter) {
		const uint64* command = (const uint64*)physical_to_host(base + its.creadr);
		const uint32 type = command[0] & 0xff;
		if (type == GITS_CMD_MAPC && ++its.mapcCount == its.failMapcAt) {
			its.creadr |= 1;
			return;
		}
		if (type == GITS_CMD_DISCARD && ++its.discardCount == its.hangDiscardAt) {
			its.hung = true;
			return;
		}
		if (type == GITS_CMD_SYNC && ++its.syncCount == its.hangSyncAt) {
			its.hung = true;
			return;
		}
		if (type == GITS_CMD_INVALL && ++its.invallCount == its.hangInvallAt) {
			its.hung = true;
			return;
		}
		if (type == GITS_CMD_MAPTI) {
			++its.maptiCount;
			if (its.maptiCount == its.failMaptiAt) {
				// As on hardware: Stalled stays set until CWRITER.Retry,
				// which the driver never writes.
				its.creadr |= 1;
				return;
			}
			if (its.maptiCount == its.hangMaptiAt) {
				its.hung = true;
				return;
			}
		}
		execute(its, command);
		its.creadr = (its.creadr + GITS_CMD_SIZE) % size;
	}
}


// #pragma mark - MMIO


// The driver also goes through gic_write64() for the command queue, which is
// ordinary memory: let that through to the area it belongs to.
static bool
in_live_area(addr_t address, size_t bytes)
{
	for (const auto& entry : sAreas) {
		const ModelArea& area = entry.second;
		if (area.memory != NULL && area_contains(area, address)
			&& area_contains(area, address + bytes - 1)) {
			if (area.freed)
				violation("access to freed " + area.name);
			return true;
		}
	}
	return false;
}


static bool
decode_its(addr_t address, ModelIts*& its, uint32& offset)
{
	if (address < kItsMmioBase
		|| address >= kItsMmioBase + kItsMmioStride * sIts.size()) {
		return false;
	}
	its = &sIts[(address - kItsMmioBase) / kItsMmioStride];
	offset = (uint32)((address - kItsMmioBase) % kItsMmioStride);
	return true;
}


static bool
decode_rd(addr_t address, uint32& rd, uint32& offset)
{
	if (address < kGicrMmio || address >= kGicrMmio + kGicrStride * sRds.size())
		return false;
	rd = (uint32)((address - kGicrMmio) / kGicrStride);
	offset = (uint32)((address - kGicrMmio) % kGicrStride);
	return true;
}


static void
its_table_write(ModelIts& its, const char* what)
{
	its.tableWrites++;
	if ((its.ctlr & GITS_CTLR_ENABLED) != 0 || !its.Quiescent()) {
		char buffer[128];
		snprintf(buffer, sizeof(buffer), "ITS id %u: %s written while %s",
			its.id, what, (its.ctlr & GITS_CTLR_ENABLED) != 0
				? "enabled" : "not quiescent");
		its.violations.push_back(buffer);
	}
}


uint64
gic_read64(addr_t address)
{
	ModelIts* its;
	uint32 offset, rd;
	if (decode_its(address, its, offset)) {
		if (offset == GITS_TYPER)
			return its->typer;
		if (offset == GITS_CBASER)
			return its->cbaser;
		if (offset == GITS_CWRITER)
			return its->cwriter;
		if (offset == GITS_CREADR)
			return its->creadr;
		if (offset >= GITS_BASER && offset < GITS_BASER + 8 * GITS_BASER_COUNT)
			return its->baser[(offset - GITS_BASER) / 8];
		return 0;
	}
	if (decode_rd(address, rd, offset)) {
		if (offset == GICR_TYPER) {
			const uint64 affinity = gic_packed_affinity(sRds[rd].mpidr);
			return (affinity << 32) | ((uint64)rd << 8)
				| (rd + 1 == sRds.size() ? GICR_TYPER_LAST : 0);
		}
		// Downgraded: the InnerCache and Shareability of bypassAttrs.
		const uint64 downgrade = GICR_BASER_CACHE_MASK | GICR_BASER_SHARE_MASK;
		if (offset == GICR_PROPBASER) {
			return sRds[rd].propBypassesCaches
				? (sRds[rd].propbaser & ~downgrade) | sRds[rd].bypassAttrs
				: sRds[rd].propbaser;
		}
		if (offset == GICR_PENDBASER) {
			return sRds[rd].pendBypassesCaches
				? (sRds[rd].pendbaser & ~downgrade) | sRds[rd].bypassAttrs
				: sRds[rd].pendbaser;
		}
		return 0;
	}
	if (in_live_area(address, 8))
		return *(volatile uint64*)address;
	violation("64-bit read of unmodelled MMIO");
	return 0;
}


void
gic_write64(addr_t address, uint64 value)
{
	ModelIts* its;
	uint32 offset, rd;
	if (decode_its(address, its, offset)) {
		if (offset == GITS_CBASER) {
			its_table_write(*its, "GITS_CBASER");
			its->cbaser = value;
			its->creadr = 0;
			return;
		}
		if (offset == GITS_CWRITER) {
			its->cwriter = value & 0xfffe0ull;
			process_queue(*its);
			return;
		}
		if (offset >= GITS_BASER && offset < GITS_BASER + 8 * GITS_BASER_COUNT) {
			const uint32 n = (offset - GITS_BASER) / 8;
			char what[32];
			snprintf(what, sizeof(what), "GITS_BASER%u", n);
			its_table_write(*its, what);
			// Type and entry size are read-only; the rest is taken as asked.
			const uint64 readOnly = (7ull << 56) | (0x1full << 48);
			its->baser[n] = (its->baser[n] & readOnly) | (value & ~readOnly);
			if (its->noIndirect)
				its->baser[n] &= ~GITS_BASER_INDIRECT;
			if (its->forcePageSize) {
				its->baser[n] = (its->baser[n] & ~GITS_BASER_PAGE_SIZE_MASK)
					| its->forcedPageSize;
			}
			return;
		}
		violation("64-bit write to unmodelled ITS register");
		return;
	}
	if (decode_rd(address, rd, offset)) {
		if (offset == GICR_PROPBASER) {
			sRds[rd].propbaser = value;
			if (sPropertyAtPoc.empty())
				sPropertyAtPoc.assign(GIC_ITS_MAX_VECTORS, 0xa5);
		} else if (offset == GICR_PENDBASER)
			sRds[rd].pendbaser = value;
		return;
	}
	if (in_live_area(address, 8)) {
		*(volatile uint64*)address = value;
		return;
	}
	violation("64-bit write to unmodelled MMIO");
}


uint32
gic_read32(addr_t address)
{
	ModelIts* its;
	uint32 offset, rd;
	if (decode_its(address, its, offset)) {
		if (offset == GITS_CTLR)
			return its->ctlr | (its->Quiescent() ? GITS_CTLR_QUIESCENT : 0);
		return 0;
	}
	if (decode_rd(address, rd, offset)) {
		if (offset == GICR_CTLR)
			return sRds[rd].ctlr;
		return 0;
	}
	if (address == kGicdMmio + GICD_TYPER)
		return 15u << 19;	// 16 INTID bits
	violation("32-bit read of unmodelled MMIO");
	return 0;
}


void
gic_write32(addr_t address, uint32 value)
{
	ModelIts* its;
	uint32 offset, rd;
	if (decode_its(address, its, offset)) {
		if (offset == GITS_CTLR) {
			its->ctlr = value & GITS_CTLR_ENABLED;
			if ((value & GITS_CTLR_ENABLED) != 0) {
				its->everEnabled = true;
				if (its->cwriter != (its->creadr & ~0x1full))
					process_queue(*its);
			}
			return;
		}
		violation("32-bit write to unmodelled ITS register");
		return;
	}
	if (decode_rd(address, rd, offset)) {
		if (offset == GICR_CTLR) {
			const bool wasEnabled = (sRds[rd].ctlr & GICR_CTLR_ENABLE_LPIS) != 0;
			sRds[rd].ctlr = value;
			if (!wasEnabled && (value & GICR_CTLR_ENABLE_LPIS) != 0) {
				check_property_at_poc(rd, "EnableLPIs");
				if (sRds[rd].pendBypassesCaches) {
					// The zeroed pending table must be at PoC by now.
					const uint64 table = sRds[rd].pendbaser
						& 0x000fffffffff0000ull;
					const size_t size = ROUNDUP((1ul << 16) / 8,
						GICR_PENDBASER_ALIGNMENT);
					bool cleaned = false;
					for (const auto& clean : sCleans) {
						if (clean.first <= table
							&& clean.first + clean.second >= table + size) {
							cleaned = true;
						}
					}
					if (!cleaned) {
						violation("redistributor " + std::to_string(rd)
							+ ": EnableLPIs with a cache-bypassing pending "
							"table that was never cleaned to PoC");
					}
				}
				// Free to start caching now: take every LPI we hand out.
				for (uint32 i = 0; i < GIC_ITS_MAX_VECTORS; i++)
					cache_config(rd, GIC_LPI_BASE + i);
			}
		}
		return;
	}
	violation("32-bit write to unmodelled MMIO");
}


// #pragma mark - kernel services


void
gic_clean_dcache_poc(const void* address, size_t size)
{
	const uint64 start = (uint64)(addr_t)address;
	sCleans.push_back(std::make_pair(start, size));
	if (sPropertyAtPoc.empty())
		return;
	const uint64 table = property_table();
	for (uint32 i = 0; i < sPropertyAtPoc.size(); i++) {
		if (table + i >= start && table + i < start + size)
			sPropertyAtPoc[i] = physical_to_host(table)[i];
	}
}


int32 smp_get_num_cpus() { return sCpuCount; }
void arch_cpu_pause() { sTime += 1000; }
bigtime_t system_time() { return sTime += 10; }
uint64 model_read_mpidr() { return sBootMpidr; }


extern "C" void
dprintf(const char* format, ...)
{
	char buffer[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	sLog += buffer;
	if (sVerbose)
		fputs(buffer, stdout);
}


area_id
create_area(const char* name, void** address, uint32, size_t size, uint32,
	uint32)
{
	ModelArea area;
	area.memory = (uint8*)aligned_alloc(4096, ROUNDUP(size, 4096));
	memset(area.memory, 0xa5, size);
	area.size = size;
	area.freed = false;
	area.name = name;
	*address = area.memory;
	const area_id id = sNextArea++;
	sAreas[id] = area;
	return id;
}


status_t
delete_area(area_id id)
{
	auto found = sAreas.find(id);
	if (found == sAreas.end())
		return B_BAD_VALUE;
	ModelArea& area = found->second;
	if (area.freed)
		violation("area deleted twice: " + area.name);
	if (area.memory == NULL) {
		area.freed = true;	// a register mapping: nothing to check
		return B_OK;
	}

	for (const ModelIts& its : sIts) {
		for (int i = 0; i < GITS_BASER_COUNT; i++) {
			if ((its.baser[i] & GITS_BASER_VALID) != 0
				&& area_contains(area, baser_address(its.baser[i]))) {
				violation("ITS id " + std::to_string(its.id) + ": " + area.name
					+ " freed while GITS_BASER" + std::to_string(i)
					+ " still points at it");
			}
		}
		if ((its.cbaser & GITS_CBASER_VALID) != 0
			&& area_contains(area, its.cbaser & 0x000ffffffffff000ull)) {
			violation("ITS id " + std::to_string(its.id) + ": " + area.name
				+ " freed while GITS_CBASER still points at it");
		}
	}
	// Kept allocated: the model may still be asked to read it.
	area.freed = true;
	return B_OK;
}


status_t
get_memory_map(const void* address, size_t size, physical_entry* table, int32)
{
	table[0].address = (phys_addr_t)(addr_t)address;
	table[0].size = size;
	return B_OK;
}


area_id
vm_map_physical_memory(team_id, const char* name, void** address, uint32,
	addr_t size, uint32, phys_addr_t physical, bool)
{
	for (size_t i = 0; i < sIts.size(); i++) {
		if (sIts[i].base == physical) {
			*address = (void*)(kItsMmioBase + kItsMmioStride * i);
			ModelArea area = { NULL, size, false, name };
			const area_id id = sNextArea++;
			sAreas[id] = area;
			return id;
		}
	}
	return B_ERROR;
}


status_t
allocate_io_interrupt_vectors(int32 count, int32* startVector, interrupt_type,
	bool)
{
	if (sFailVectorAllocation)
		return B_NO_MEMORY;
	*startVector = 100;
	return B_OK;
}


void free_io_interrupt_vectors(int32, int32) {}


extern "C" void
msi_set_interface(MSIInterface* interface)
{
	sInterface = interface;
}


// #pragma mark - test helpers


static int sFailures;
static int sChecks;
static std::string sTest;


static void
check(bool condition, const std::string& what)
{
	sChecks++;
	if (condition)
		return;
	sFailures++;
	printf("FAIL %s: %s\n", sTest.c_str(), what.c_str());
}


static GICv3ITS*
boot()
{
	std::vector<gic_its_info> info;
	for (const ModelIts& its : sIts) {
		gic_its_info entry = {};
		entry.base = its.base;
		entry.translation_id = its.id;
		info.push_back(entry);
	}

	gicr_region region = {};
	region.base = kGicrMmio;
	region.physicalBase = kGicrPhysical;
	region.size = kGicrStride * sRds.size();
	region.stride = kGicrStride;
	region.count = (uint32)sRds.size();

	GICv3ITS* controller = new GICv3ITS;
	const status_t status = controller->Init(info.data(), (uint32)info.size(),
		kGicdMmio, &region, 1, kGicrStride);
	if (status != B_OK) {
		delete controller;
		return NULL;
	}
	return controller;
}


static ModelIts*
its_by_id(uint32 id)
{
	for (ModelIts& its : sIts) {
		if (its.id == id)
			return &its;
	}
	return NULL;
}


static uint64
doorbell(uint32 id)
{
	return its_by_id(id)->base + GITS_TRANSLATER;
}


// Every byte every redistributor holds must be the one in the table: a stale
// enable keeps a freed LPI live, a stale disable never delivers a new one.
static void
check_caches(const std::string& when)
{
	int stale = 0;
	std::string first;
	for (size_t rd = 0; rd < sRds.size(); rd++) {
		for (const auto& entry : sRds[rd].cache) {
			if (entry.second == property_byte(entry.first))
				continue;
			if (stale++ == 0) {
				char buffer[160];
				snprintf(buffer, sizeof(buffer), "redistributor %zu caches LPI "
					"%u as %#x, table has %#x", rd, entry.first, entry.second,
					property_byte(entry.first));
				first = buffer;
			}
		}
	}
	check(stale == 0, when + ": " + std::to_string(stale)
		+ " stale cached LPI configuration(s), first: " + first);
}


static void
check_no_violations()
{
	for (const std::string& v : sGlobalViolations)
		check(false, v);
	for (const ModelIts& its : sIts) {
		for (const std::string& v : its.violations)
			check(false, v);
	}
}


static std::set<uint32>
invall_icids(const ModelIts& its)
{
	std::set<uint32> icids;
	for (const auto& c : its.commands) {
		if ((c[0] & 0xff) == GITS_CMD_INVALL)
			icids.insert((uint32)(c[2] & 0xffff));
	}
	return icids;
}


static size_t
count_commands(const ModelIts& its, uint32 type)
{
	size_t n = 0;
	for (const auto& c : its.commands) {
		if ((c[0] & 0xff) == type)
			n++;
	}
	return n;
}


static bool
logged(const char* text)
{
	return sLog.find(text) != std::string::npos;
}


// Which redistributor an allocated event is delivered to, per the model ITS.
static int32
rd_of(const ModelIts& its, uint32 device, uint32 event)
{
	auto entry = its.itt.find(((uint64)device << 32) | event);
	if (entry == its.itt.end())
		return -1;
	auto target = its.collections.find(entry->second.second);
	return target == its.collections.end() ? -1 : (int32)target->second;
}


// #pragma mark - tests


static void
test_multi_its_routing()
{
	reset_world(8);
	add_its(2);
	add_its(3);
	add_its(4);
	GICv3ITS* its = boot();
	check(its != NULL && sInterface != NULL, "Init failed with three good ITSes");
	if (its == NULL)
		return;

	const uint32 ids[] = { 2, 3, 4 };
	for (uint32 i = 0; i < 3; i++) {
		uint32 start, data;
		uint64 address;
		const uint32 device = 0x100 + i;
		check(its->AllocateVectors(ids[i], device, 2, start, address, data)
			== B_OK, "AllocateVectors on ITS id " + std::to_string(ids[i]));
		check(address == doorbell(ids[i]), "ITS id " + std::to_string(ids[i])
			+ " handed out another ITS's doorbell");
		check(its_by_id(ids[i])->devices.count(device) == 1,
			"DeviceID not mapped on the ITS the IORT names");
	}
	check_caches("after allocating on three ITSes");
	check_no_violations();
	delete its;
}


// #1207: every collection is invalidated when it is mapped, on every ITS.
static void
test_invall_every_collection_at_init()
{
	reset_world(8);
	add_its(2);
	add_its(3);
	GICv3ITS* its = boot();
	check(its != NULL, "Init failed");
	if (its == NULL)
		return;

	for (const ModelIts& model : sIts) {
		std::set<uint32> want;
		for (uint32 c = 0; c < 8; c++)
			want.insert(c);
		check(invall_icids(model) == want, "ITS id " + std::to_string(model.id)
			+ ": not every collection got an INVALL at boot");
	}
	check_no_violations();
	delete its;
}


// #1207: a newly enabled LPI must not be left disabled in the cache of the
// redistributor it is routed to.
static void
test_invall_allocate()
{
	reset_world(8);
	add_its(2);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 4, start, address, data) == B_OK,
		"AllocateVectors");
	check_caches("after AllocateVectors (events on collections 0..3)");
	check_no_violations();
	delete its;
}


// #1207: freeing after a vector moved CPUs, and allocating the LPIs again.
static void
test_invall_free_after_move_and_realloc()
{
	reset_world(8);
	add_its(2);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 4, start, address, data) == B_OK,
		"AllocateVectors");
	check(its->SetVectorAffinity(start + 2, 6) == 6, "SetVectorAffinity");
	check(rd_of(sIts[0], 0x10, 2) == 6, "MOVI did not reach CPU 6");
	check_caches("after MOVI to CPU 6");

	its->FreeVectors(4, start);
	check_caches("after FreeVectors (a vector had moved to CPU 6)");
	check(sIts[0].itt.empty(), "FreeVectors left ITT entries");

	uint32 again;
	check(its->AllocateVectors(2, 0x10, 4, again, address, data) == B_OK,
		"AllocateVectors again");
	check(again == start, "the freed vectors were not reused");
	check_caches("after re-allocating the freed LPIs");
	check_no_violations();
	delete its;
}


static size_t
count_logged(const char* text)
{
	size_t n = 0;
	for (size_t at = sLog.find(text); at != std::string::npos;
			at = sLog.find(text, at + 1)) {
		n++;
	}
	return n;
}


// An allocation whose third MAPTI stalls (sticky, as on hardware). The rollback's DISCARDs cannot
// run, so the two mapped events stay in the ITT: their vectors must not be
// handed to another device, their LPIs must be disabled, and nothing more is
// sent to the stalled ITS.
static void
test_rollback_real_stall()
{
	reset_world(8);
	add_its(2).failMaptiAt = 3;
	add_its(3);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 4, start, address, data) != B_OK,
		"AllocateVectors succeeded although its third MAPTI stalled");
	for (uint32 i = 0; i < 4; i++) {
		check((property_byte(GIC_LPI_BASE + i) & GIC_LPI_CONFIG_ENABLE) == 0,
			"LPI " + std::to_string(GIC_LPI_BASE + i) + " left enabled");
	}
	check(its_by_id(2)->itt.size() == 2, "expected the two mapped events to "
		"stay in the ITT of the stalled ITS, found "
		+ std::to_string(its_by_id(2)->itt.size()));

	uint32 other;
	check(its->AllocateVectors(3, 0x20, 2, other, address, data) == B_OK
		&& address == doorbell(3), "AllocateVectors on the healthy ITS");
	check(other - 100 >= 2, "a vector still mapped on the stalled ITS (index "
		+ std::to_string(other - 100) + ") was handed to another device");

	const size_t before = its_by_id(2)->commands.size();
	check(its->AllocateVectors(2, 0x11, 1, start, address, data) != B_OK,
		"AllocateVectors on the stalled ITS succeeded");
	check(its_by_id(2)->commands.size() == before,
		"commands executed on the stalled ITS");
	check(count_logged("command queue stalled") == 1, std::to_string(
		count_logged("command queue stalled")) + " stall reports, want 1 "
		"(later submissions should fail without touching the ITS)");
	check_no_violations();
	delete its;
}


static int
timed_out_submissions(const ModelIts& its)
{
	// The submission that hit the hang, plus every later one.
	return its.hung ? 1 + its.submissionsWhileHung : 0;
}


// Review of #1213: a queue that stops advancing with no Stalled bit set.
// Each submission then spins out the full drain timeout with interrupts off,
// so a failure must stop the command stream at once -- not run an INVALL per
// collection (192 on c9g.metal-48xl) into the same dead ring. Trunk takes 4
// timeouts here.
static void
test_hung_queue_allocate_bounded()
{
	reset_world(192);
	add_its(4).hangMaptiAt = 2;
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(4, 0x200, 3, start, address, data) != B_OK,
		"AllocateVectors succeeded on a hung queue");
	const int timeouts = timed_out_submissions(sIts[0]);
	check(timeouts == 1, std::to_string(timeouts) + " timed-out submissions "
		"after the hang, want 1");
	check((property_byte(GIC_LPI_BASE) & GIC_LPI_CONFIG_ENABLE) == 0
		&& (property_byte(GIC_LPI_BASE + 1) & GIC_LPI_CONFIG_ENABLE) == 0,
		"LPIs left enabled after the hang");
	check_no_violations();
	delete its;
}


// The same on the free path: the first DISCARD hangs.
static void
test_hung_queue_free_bounded()
{
	reset_world(192);
	add_its(4).hangDiscardAt = 1;
	add_its(5);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(4, 0x200, 3, start, address, data) == B_OK,
		"AllocateVectors");
	its->FreeVectors(3, start);
	const int timeouts = timed_out_submissions(*its_by_id(4));
	check(timeouts == 1, std::to_string(timeouts) + " timed-out submissions "
		"after the hang, want 1");
	for (uint32 i = 0; i < 3; i++) {
		check((property_byte(GIC_LPI_BASE + i) & GIC_LPI_CONFIG_ENABLE) == 0,
			"LPI " + std::to_string(GIC_LPI_BASE + i) + " left enabled");
	}

	uint32 other;
	check(its->AllocateVectors(5, 0x300, 1, other, address, data) == B_OK,
		"AllocateVectors on the healthy ITS");
	check(other - start >= 3, "a vector whose DISCARD never completed was "
		"handed to another device");
	check_no_violations();
	delete its;
}


// #1207 at c9g.metal-48xl scale: 192 CPUs, six ITSes with the IDs that
// machine reports, a vector moved to CPU 130 (Aff1 8), then freed.
static void
test_invall_c9g_scale()
{
	reset_world(192);
	const uint32 ids[] = { 2, 3, 4, 5, 8, 11 };
	for (uint32 id : ids)
		add_its(id);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}

	for (const ModelIts& model : sIts) {
		check(invall_icids(model).size() == 192, "ITS id "
			+ std::to_string(model.id) + ": "
			+ std::to_string(invall_icids(model).size())
			+ " of 192 collections invalidated at boot");
	}

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(4, 0x200, 3, start, address, data) == B_OK,
		"AllocateVectors on ITS id 4");
	check(address == doorbell(4), "ENA's ITS id 4 not used");
	check(its->SetVectorAffinity(start + 1, 130) == 130,
		"SetVectorAffinity to CPU 130");
	check_caches("after allocating on ITS id 4");

	std::vector<size_t> before;
	for (const ModelIts& model : sIts)
		before.push_back(count_commands(model, GITS_CMD_INVALL));
	its->FreeVectors(3, start);
	check_caches("after FreeVectors at 192 CPUs");
	for (size_t i = 0; i < sIts.size(); i++) {
		const size_t issued = count_commands(sIts[i], GITS_CMD_INVALL)
			- before[i];
		const size_t want = sIts[i].id == 4 ? 192 : 0;
		check(issued == want, "ITS id " + std::to_string(sIts[i].id) + ": "
			+ std::to_string(issued) + " INVALLs on free, want "
			+ std::to_string(want));
	}
	check_no_violations();
	delete its;
}


// #1210: an ITS that never goes quiet is never reprogrammed -- not by Init(),
// and not by the cleanup after it gives up -- and the others still come up.
static void
test_busy_its_left_alone()
{
	reset_world(8);
	add_its(2);
	add_its(5).neverQuiet = true;
	add_its(8);
	GICv3ITS* its = boot();
	check(its != NULL, "Init failed although two ITSes work");
	if (its == NULL)
		return;

	const ModelIts& busy = *its_by_id(5);
	check(busy.tableWrites == 0, "the busy ITS had "
		+ std::to_string(busy.tableWrites) + " table register write(s)");
	check(busy.commands.empty(), "commands were sent to the busy ITS");
	check(logged("ITS id 5 did not become quiescent"), "B_BUSY not reported");
	check(logged("only 2 of the 3 ITSes"), "missing ITS not reported");

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(8, 0x30, 1, start, address, data) == B_OK
		&& address == doorbell(8), "ITS id 8 after the busy one is unusable");

	// The IORT naming the ITS that is not running: reported, and the
	// documented fallback (the first running ITS) is used.
	check(its->AllocateVectors(5, 0x40, 1, start, address, data) == B_OK,
		"AllocateVectors for a device wired to the busy ITS");
	check(address == doorbell(2), "fallback is not the first running ITS");
	check(logged("routes it to ITS id 5, which is not running"),
		"device wired to a non-running ITS not reported");
	check_no_violations();
	delete its;
}


// #1210: no ITS goes quiet: no MSI, and none of them touched.
static void
test_all_busy()
{
	reset_world(4);
	add_its(2).neverQuiet = true;
	add_its(3).neverQuiet = true;
	GICv3ITS* its = boot();
	check(its == NULL, "Init succeeded with no usable ITS");
	check(sInterface == NULL, "MSI interface published with no usable ITS");
	for (const ModelIts& model : sIts) {
		check(model.tableWrites == 0, "ITS id " + std::to_string(model.id)
			+ " reprogrammed although never quiescent");
	}
	check_no_violations();
	delete its;
}


// #1210: MapCollections fails on one ITS. It is dropped, its tables are
// invalidated before they are freed, and the others are unaffected.
static void
test_mapc_failure_drops_one_its()
{
	reset_world(8);
	add_its(2);
	add_its(3).failMapcAt = 2;
	add_its(4);
	GICv3ITS* its = boot();
	check(its != NULL, "Init failed although two ITSes work");
	if (its == NULL)
		return;

	const ModelIts& failed = *its_by_id(3);
	check((failed.baser[0] & GITS_BASER_VALID) == 0
		&& (failed.baser[1] & GITS_BASER_VALID) == 0,
		"the dropped ITS still has valid tables");
	check((failed.cbaser & GITS_CBASER_VALID) == 0,
		"the dropped ITS still has a valid command queue");
	check(logged("ITS id 3: mapping its collections failed"),
		"MapCollections failure not reported");

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(4, 0x50, 2, start, address, data) == B_OK
		&& address == doorbell(4), "ITS id 4 after the dropped one is unusable");
	check(its->AllocateVectors(3, 0x60, 1, start, address, data) == B_OK
		&& address == doorbell(2), "device wired to the dropped ITS: wrong "
		"fallback");
	check(logged("routes it to ITS id 3, which is not running"),
		"device wired to the dropped ITS not reported");
	check(its_by_id(3)->devices.empty(), "a device was mapped on the dropped ITS");
	check_caches("after the dropped ITS");
	check_no_violations();
	delete its;
}


// #1210: as above, but once enabled the failing ITS never goes quiet again.
// Its registers must not be written, and its tables must not be freed under
// it: they are leaked.
static void
test_mapc_failure_its_stays_busy()
{
	reset_world(8);
	add_its(2);
	ModelIts& model = add_its(3);
	model.failMapcAt = 1;
	model.stuckOnceEnabled = true;
	GICv3ITS* its = boot();
	check(its != NULL, "Init failed although one ITS works");
	if (its == NULL)
		return;

	check(logged("ITS id 3 did not become quiescent within 1 s after being "
		"disabled"), "stuck ITS not reported on teardown");
	check_no_violations();
	delete its;
}


// One ITS whose MADT ID is not the one the IORT names (a single-ITS firmware
// quirk): still used, and said so -- as every single-ITS machine always has.
static void
test_single_its_mismatched_id()
{
	reset_world(4);
	add_its(0);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}
	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(7, 0x70, 1, start, address, data) == B_OK
		&& address == doorbell(0), "single ITS not used");
	check(logged("the only ITS is id 0; using it"), "quirk not reported");
	check(its->AllocateVectors(MSI_ANY_CONTROLLER, 0x71, 1, start, address,
		data) == B_OK && address == doorbell(0), "MSI_ANY_CONTROLLER");
	check_no_violations();
	delete its;
}


// #1216: half the redistributors downgrade PROPBASER and PENDBASER to the
// default bypassAttrs, non-cacheable and non-shareable (the share-only, Outer
// Shareable, NC + Inner Shareable and PENDBASER-only downgrades have tests of
// their own below). Every property byte they read has to be at
// PoC by the time EnableLPIs or an INVALL makes them read it (the model checks
// that on each, as a violation), and the pending tables cleaned before
// EnableLPIs. Then allocate, move, free, and allocate again.
static void
test_downgraded_propbaser_cleaned()
{
	reset_world(8);
	for (uint32 rd = 4; rd < 8; rd++) {
		sRds[rd].propBypassesCaches = true;
		sRds[rd].pendBypassesCaches = true;
	}
	add_its(2);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}
	check(logged("reads the LPI property table around the caches"),
		"the downgrade was not acted on");
	check(!sCleans.empty(), "nothing was cleaned to PoC");

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 8, start, address, data) == B_OK,
		"AllocateVectors");
	check_caches("after AllocateVectors (events on all 8 CPUs)");
	check(its->SetVectorAffinity(start + 1, 6) == 6, "SetVectorAffinity");
	its->FreeVectors(8, start);
	check_caches("after FreeVectors");
	uint32 again;
	check(its->AllocateVectors(2, 0x10, 8, again, address, data) == B_OK,
		"AllocateVectors again");
	check_caches("after re-allocating");
	check_no_violations();
	delete its;
}


// #1216, review of #1252: the AllocateVectors rollback rewrites the byte of
// the vector whose MAPTI stalled, and that byte has to be cleaned too. The
// healthy ITS is added first, so FreeVectors()' fallback INVALL goes to it
// (the stalled ITS drops commands) and makes the downgraded redistributors
// re-read the table. FreeVectors() releases nothing here, so no clean of its
// own covers the rolled-back bytes; re-allocating instead would reuse index 2
// and clean it, hiding a raw store in the rollback.
static void
test_rollback_downgraded_cleaned()
{
	reset_world(8);
	for (uint32 rd = 4; rd < 8; rd++) {
		sRds[rd].propBypassesCaches = true;
		sRds[rd].pendBypassesCaches = true;
	}
	add_its(3);
	add_its(2).failMaptiAt = 3;
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}
	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 4, start, address, data) != B_OK,
		"AllocateVectors succeeded although its third MAPTI stalled");
	its->FreeVectors(1, 4000);
	check_caches("after the rollback and an INVALL");
	check_no_violations();
	delete its;
}


// Runs a Init/allocate/free cycle on 8 CPUs where redistributors 4-7 report
// `attrs` for the downgraded registers, then checks it was acted on.
static void
run_downgrade(bool prop, bool pend, uint64 attrs)
{
	reset_world(8);
	for (uint32 rd = 4; rd < 8; rd++) {
		sRds[rd].propBypassesCaches = prop;
		sRds[rd].pendBypassesCaches = pend;
		sRds[rd].bypassAttrs = attrs;
	}
	add_its(2);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}
	check(logged("reads the LPI property table around the caches") == prop,
		prop ? "the PROPBASER downgrade was not acted on"
			: "the property table was treated as downgraded, but only "
				"PENDBASER was");
	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 8, start, address, data) == B_OK,
		"AllocateVectors");
	check_caches("after AllocateVectors (events on all 8 CPUs)");
	its->FreeVectors(8, start);
	check_caches("after FreeVectors");
	if (!prop) {
		// Only the pending tables: no property-table byte is ever cleaned.
		const uint64 table = property_table();
		const size_t size = (1ul << 16) - GIC_LPI_BASE;
		for (const auto& clean : sCleans) {
			if (clean.first < table + size
				&& clean.first + clean.second > table) {
				check(false, "the property table was cleaned, but only "
					"PENDBASER was downgraded");
				break;
			}
		}
	}
	check_no_violations();
	delete its;
}


// #1216, review of #1252: a shareability-only downgrade (InnerCache stays
// Write-back, Shareability Non-shareable) on both registers.
static void
test_downgraded_share_only()
{
	run_downgrade(true, true, GICR_BASER_INNER_CACHE);
}


// #1216, review of #1252: Outer Shareable, which Linux also flushes for.
static void
test_downgraded_outer_shareable()
{
	run_downgrade(true, true, GICR_BASER_INNER_CACHE | (2ull << 10));
}


// #1216, delta review of #1252: Normal Non-cacheable but still Inner
// Shareable, so only the cacheability clause of the predicate catches it.
// This is where we are stricter than Linux, which does not flush for a
// cacheability-only downgrade.
static void
test_downgraded_nc_inner_shareable()
{
	run_downgrade(true, true, GICR_BASER_CACHE_NC | GICR_BASER_SHAREABILITY);
}


// #1216, review of #1252: only PENDBASER is downgraded. The pending table is
// cleaned before EnableLPIs; the property table is left alone.
static void
test_downgraded_pendbaser_only()
{
	run_downgrade(false, true, GICR_BASER_CACHE_NC);
}


// #1216, the default: no redistributor downgrades, so nothing is cleaned --
// the clean costs a DC CIVAC per byte changed, only paid where it is needed.
static void
test_no_downgrade_no_clean()
{
	reset_world(8);
	add_its(2);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}
	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 4, start, address, data) == B_OK,
		"AllocateVectors");
	its->FreeVectors(4, start);
	check(sCleans.empty(), std::to_string(sCleans.size())
		+ " clean(s) to PoC with no downgraded redistributor");
	check_no_violations();
	delete its;
}


// #1220: the INVALLs that end AllocateVectors() never complete. The LPIs were
// enabled in the table, but no redistributor was told to re-read it, so the
// allocation has to fail, not report vectors that may never interrupt.
static void
test_final_invall_hang_fails_allocation()
{
	reset_world(8);
	ModelIts& model = add_its(2);
	add_its(3);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}

	model.hangInvallAt = model.invallCount + 1;
	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 2, start, address, data) != B_OK,
		"AllocateVectors succeeded although its INVALL never completed");
	check(its_by_id(2)->hung, "the INVALL was never reached");
	for (uint32 i = 0; i < 2; i++) {
		check((property_byte(GIC_LPI_BASE + i) & GIC_LPI_CONFIG_ENABLE) == 0,
			"LPI " + std::to_string(GIC_LPI_BASE + i) + " left enabled");
	}
	check(logged("invalidating the LPI configuration for DeviceID 0x10 "
		"failed"), "failure not reported");

	// Both events are still mapped in the dead ITS's ITT (no DISCARD could
	// reach it), so their vectors must not be handed to another device.
	uint32 other;
	check(its->AllocateVectors(3, 0x20, 1, other, address, data) == B_OK
		&& address == doorbell(3), "AllocateVectors on the healthy ITS");
	check(other - start >= 2, "a vector still mapped on the dead ITS was "
		"handed to another device");
	check(timed_out_submissions(*its_by_id(2)) == 1, std::to_string(
		timed_out_submissions(*its_by_id(2))) + " timed-out submissions, want 1");
	check_no_violations();
	delete its;
}


// #1215: what an Init() that fails after the ITSes came up must leave behind:
// every ITS disabled, no valid GITS_BASER or CBASER, and its tables and command
// queue handed back (Teardown() frees them only once the ITS is quiet and its
// registers are invalidated, which check_no_violations() also asserts).
static void
check_every_its_torn_down(const char* what)
{
	check(sInterface == NULL, std::string(what) + ": MSI interface published");
	for (const ModelIts& model : sIts) {
		const std::string id = "ITS id " + std::to_string(model.id);
		check((model.ctlr & GITS_CTLR_ENABLED) == 0, id + " left enabled");
		for (int i = 0; i < GITS_BASER_COUNT; i++) {
			check((model.baser[i] & GITS_BASER_VALID) == 0, id
				+ ": GITS_BASER" + std::to_string(i) + " left valid");
		}
		check((model.cbaser & GITS_CBASER_VALID) == 0,
			id + ": GITS_CBASER left valid");
	}
	int leaked = 0;
	for (const auto& entry : sAreas) {
		const ModelArea& area = entry.second;
		if ((area.name == "gicv3-its-table" || area.name == "gicv3-its-cmdq"
				|| area.name == "intc-gicv3-its") && !area.freed) {
			leaked++;
		}
	}
	check(leaked == 0, std::string(what) + ": " + std::to_string(leaked)
		+ " ITS area(s) leaked");
	check_no_violations();
}


// #1215: _InitLpis() fails because no redistributor matches the boot CPU.
static void
test_initlpis_failure_tears_down_its()
{
	reset_world(4);
	add_its(2);
	add_its(3);
	sBootMpidr = 0xff00ff;		// an affinity no redistributor reports
	GICv3ITS* its = boot();
	check(its == NULL, "Init succeeded with no redistributor for the boot CPU");
	check(logged("no redistributor for the boot cpu"), "failure not reported");
	check_every_its_torn_down("after _InitLpis() failed");
	delete its;
}


// #1220: the SYNC after the last MAPTI never completes. The MAPTI itself was
// consumed, so the event is mapped: the allocation fails and that vector is
// treated like the earlier ones (LPI disabled, kept, since DISCARD cannot run).
static void
test_last_sync_hang_fails_allocation()
{
	reset_world(8);
	ModelIts& model = add_its(2);
	add_its(3);
	GICv3ITS* its = boot();
	if (its == NULL) {
		check(false, "Init failed");
		return;
	}

	// Each MAPTI is followed by its SYNC: the third SYNC is the last MAPTI's.
	model.hangSyncAt = model.syncCount + 3;
	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x10, 3, start, address, data) != B_OK,
		"AllocateVectors succeeded although its last SYNC never completed");
	check(its_by_id(2)->hung, "the SYNC was never reached");
	check(its_by_id(2)->itt.size() == 3, "expected all three events mapped, "
		"found " + std::to_string(its_by_id(2)->itt.size()));
	for (uint32 i = 0; i < 3; i++) {
		check((property_byte(GIC_LPI_BASE + i) & GIC_LPI_CONFIG_ENABLE) == 0,
			"LPI " + std::to_string(GIC_LPI_BASE + i) + " left enabled");
	}

	uint32 other;
	check(its->AllocateVectors(3, 0x20, 1, other, address, data) == B_OK,
		"AllocateVectors on the healthy ITS");
	check(other - start >= 3, "a vector still mapped on the dead ITS (index "
		+ std::to_string(other - 100) + ") was handed to another device");
	check(timed_out_submissions(*its_by_id(2)) == 1, std::to_string(
		timed_out_submissions(*its_by_id(2))) + " timed-out submissions, want 1");
	check_no_violations();
	delete its;
}


// #1215: the same once LPIs are up, when the kernel has no vectors to give.
static void
test_vector_failure_tears_down_its()
{
	reset_world(4);
	add_its(2);
	add_its(3);
	sFailVectorAllocation = true;
	GICv3ITS* its = boot();
	check(its == NULL, "Init succeeded with no interrupt vectors");
	check(logged("unable to allocate interrupt vectors"), "failure not reported");
	check_every_its_torn_down("after allocate_io_interrupt_vectors() failed");
	delete its;
}


// #1180: an ITS with more DeviceID bits than a 1 MiB flat table covers
// (c8g.metal-24xl: Devbits 20). devbits replaces GITS_TYPER.Devbits.
static ModelIts&
add_wide_its(uint32 id, uint32 devbits)
{
	ModelIts& its = add_its(id);
	its.typer = (its.typer & ~(0x1full << 13)) | ((uint64)(devbits - 1) << 13);
	return its;
}


static int
count_areas(const char* name, bool freed)
{
	int n = 0;
	for (const auto& area : sAreas) {
		if (area.second.name == name && area.second.freed == freed)
			n++;
	}
	return n;
}


// #1180 item 5, c8g.metal-24xl with Indirect accepted: a 16 KiB level-1 array
// at the 4K granule (as on hardware, graviton/evidence/1172), and the level-2
// page for a DeviceID allocated, and named valid by its level-1 entry, before
// that DeviceID's MAPD.
static void
test_two_level_device_table()
{
	reset_world(4);
	add_wide_its(2, 20);
	GICv3ITS* its = boot();
	check(its != NULL, "Init failed");
	if (its == NULL)
		return;

	const ModelIts& model = *its_by_id(2);
	check((model.baser[0] & GITS_BASER_VALID) != 0
		&& (model.baser[0] & GITS_BASER_INDIRECT) != 0
		&& (model.baser[0] & GITS_BASER_PAGE_SIZE_MASK)
			== GITS_BASER_PAGE_SIZE_4K
		&& (model.baser[0] & 0xff) == 3, "device BASER is not two-level, "
		"4K, 4 pages");
	check(logged("device table: two-level, 16384 bytes, 20 DeviceID bits "
		"(ITS has 20), entry 8 bytes, granule 4096"), "geometry not reported");

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x32c00, 1, start, address, data) == B_OK
		&& model.devices.count(0x32c00) == 1, "DeviceID 0x32c00 not mapped");
	check(count_areas("gicv3-its-device-l2", false) == 1,
		"no level-2 page for DeviceID 0x32c00");
	const uint64* level1 = (const uint64*)physical_to_host(
		baser_address(model.baser[0]));
	const uint64 entry = level1[0x32c00 / 512];
	bool inPage = false;
	for (const auto& area : sAreas) {
		if (area.second.name == "gicv3-its-device-l2"
			&& area_contains(area.second, entry & 0x000ffffffffff000ull))
			inPage = true;
	}
	check((entry & (1ull << 63)) != 0 && inPage,
		"level-1 entry 0x196 does not name the level-2 page");
	check(its->AllocateVectors(2, 0x32dff, 1, start, address, data) == B_OK
		&& count_areas("gicv3-its-device-l2", false) == 1,
		"a DeviceID in the same 512 got a second level-2 page");
	check(its->AllocateVectors(2, 0x32e00, 1, start, address, data) == B_OK
		&& count_areas("gicv3-its-device-l2", false) == 2,
		"DeviceID 0x32e00 (next 512) got no level-2 page of its own");
	check_no_violations();
	delete its;
}


// #1180 item 5: the ITS refuses two-level tables (GITS_BASER.Indirect is
// RES0). _InitTables() must drop the two-level attempt -- invalidating the
// BASER before freeing the table -- and fall back to a flat table, which at
// the 4K granule is clamped to 256 pages, 1 MiB, 17 DeviceID bits. DeviceIDs
// past 17 bits are then refused rather than indexed past the table.
static void
test_two_level_refused_falls_back_flat()
{
	reset_world(4);
	add_wide_its(2, 20).noIndirect = true;
	GICv3ITS* its = boot();
	check(its != NULL, "Init failed when the ITS refused two-level tables");
	if (its == NULL)
		return;

	const ModelIts& model = *its_by_id(2);
	check((model.baser[0] & GITS_BASER_VALID) != 0
		&& (model.baser[0] & GITS_BASER_INDIRECT) == 0
		&& (model.baser[0] & 0xff) == 255, "device BASER is not flat, 256 "
		"pages");
	check(logged("device table: flat, 1048576 bytes, 17 DeviceID bits (ITS "
		"has 20), entry 8 bytes, granule 4096"), "flat fallback not reported");
	// The refused two-level table is freed (after BASER0 was cleared: the
	// model flags a free under a valid BASER); device + collection stay.
	check(count_areas("gicv3-its-table", true) == 1
		&& count_areas("gicv3-its-table", false) == 2,
		"refused two-level table leaked, or a live table freed");

	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x1ffff, 1, start, address, data) == B_OK
		&& model.devices.count(0x1ffff) == 1, "DeviceID 0x1ffff not mapped");
	check(its->AllocateVectors(2, 0x32c00, 1, start, address, data) != B_OK
		&& model.devices.count(0x32c00) == 0,
		"DeviceID 0x32c00 mapped past a 17-bit table");
	check(count_areas("gicv3-its-device-l2", false) == 0,
		"level-2 page allocated for a flat table");
	check_no_violations();
	delete its;
}


// #1180 item 5: both retries in one table. The ITS takes only 64K pages and
// refuses two-level: 4K two-level is answered with 64K, 64K two-level with
// no Indirect, and the device table ends up flat at 64K: 8 MiB, 128 pages,
// all 20 bits.
static void
test_granule_and_two_level_refused()
{
	reset_world(4);
	ModelIts& wide = add_wide_its(2, 20);
	wide.noIndirect = true;
	wide.forcePageSize = true;
	wide.forcedPageSize = GITS_BASER_PAGE_SIZE_64K;
	GICv3ITS* its = boot();
	check(its != NULL, "Init failed");
	if (its == NULL)
		return;

	const ModelIts& model = *its_by_id(2);
	check((model.baser[0] & GITS_BASER_VALID) != 0
		&& (model.baser[0] & GITS_BASER_INDIRECT) == 0
		&& (model.baser[0] & GITS_BASER_PAGE_SIZE_MASK)
			== GITS_BASER_PAGE_SIZE_64K
		&& (model.baser[0] & 0xff) == 127, "device BASER is not flat, 64K, "
		"128 pages");
	check(logged("device table: flat, 8388608 bytes, 20 DeviceID bits (ITS "
		"has 20), entry 8 bytes, granule 65536"), "geometry not reported");
	// Device table: the 4K and the 64K two-level attempts; collection table:
	// the 4K attempt.
	check(count_areas("gicv3-its-table", true) == 3
		&& count_areas("gicv3-its-table", false) == 2,
		"refused tables leaked, or a live table freed");
	uint32 start, data;
	uint64 address;
	check(its->AllocateVectors(2, 0x32c00, 1, start, address, data) == B_OK
		&& model.devices.count(0x32c00) == 1, "DeviceID 0x32c00 not mapped");
	check_no_violations();
	delete its;
}


struct Test {
	const char*	name;
	void		(*run)();
};


static const Test kTests[] = {
	{ "multi-its-routing", test_multi_its_routing },
	{ "1207-invall-every-collection-at-init",
		test_invall_every_collection_at_init },
	{ "1207-invall-allocate", test_invall_allocate },
	{ "1207-invall-free-after-move-and-realloc",
		test_invall_free_after_move_and_realloc },
	{ "rollback-real-stall", test_rollback_real_stall },
	{ "hung-queue-allocate-bounded", test_hung_queue_allocate_bounded },
	{ "hung-queue-free-bounded", test_hung_queue_free_bounded },
	{ "1207-invall-c9g-scale", test_invall_c9g_scale },
	{ "1210-busy-its-left-alone", test_busy_its_left_alone },
	{ "1210-all-busy", test_all_busy },
	{ "1210-mapc-failure-drops-one-its", test_mapc_failure_drops_one_its },
	{ "1210-mapc-failure-its-stays-busy", test_mapc_failure_its_stays_busy },
	{ "single-its-mismatched-id", test_single_its_mismatched_id },
	{ "1216-downgraded-propbaser-cleaned", test_downgraded_propbaser_cleaned },
	{ "1216-no-downgrade-no-clean", test_no_downgrade_no_clean },
	{ "1216-rollback-downgraded-cleaned", test_rollback_downgraded_cleaned },
	{ "1216-downgraded-share-only", test_downgraded_share_only },
	{ "1216-downgraded-outer-shareable", test_downgraded_outer_shareable },
	{ "1216-downgraded-nc-inner-shareable",
		test_downgraded_nc_inner_shareable },
	{ "1216-downgraded-pendbaser-only", test_downgraded_pendbaser_only },
	{ "1220-final-invall-hang-fails-allocation",
		test_final_invall_hang_fails_allocation },
	{ "1220-last-sync-hang-fails-allocation",
		test_last_sync_hang_fails_allocation },
	{ "1215-initlpis-failure-tears-down-its",
		test_initlpis_failure_tears_down_its },
	{ "1215-vector-failure-tears-down-its", test_vector_failure_tears_down_its },
	{ "1180-two-level-device-table", test_two_level_device_table },
	{ "1180-two-level-refused-falls-back-flat",
		test_two_level_refused_falls_back_flat },
	{ "1180-granule-and-two-level-refused",
		test_granule_and_two_level_refused },
};


int
main(int argc, char** argv)
{
	const char* only = NULL;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-v") == 0)
			sVerbose = true;
		else
			only = argv[i];
	}

	int failedTests = 0;
	int ran = 0;
	for (const Test& test : kTests) {
		if (only != NULL && strcmp(only, test.name) != 0)
			continue;
		sTest = test.name;
		const int before = sFailures;
		test.run();
		ran++;
		if (sFailures == before) {
			printf("PASS %s\n", test.name);
		} else
			failedTests++;
	}

	printf("%d of %d tests passed, %d checks\n", ran - failedTests, ran,
		sChecks);
	return failedTests == 0 && ran > 0 ? 0 : 1;
}
