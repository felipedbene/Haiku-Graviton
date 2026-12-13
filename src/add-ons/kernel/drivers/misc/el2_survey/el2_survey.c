/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 *
 * el2_survey: read-only diagnostic driver for the KVM-port survey. Publishes
 * /dev/misc/el2_survey; reading it returns a text dump of the CPU's EL2 and
 * virtualization-relevant system registers (raw values), per-CPU HCR_EL2,
 * GIC distributor / redistributor / ITS ID registers, SMMUv3 ID registers and
 * hex dumps of the MADT, GTDT and IORT. Writes nothing. Survey-branch only.
 */


#include <Drivers.h>
#include <KernelExport.h>
#include <OS.h>
#include <ACPI.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>


#define BUF_SIZE (256 * 1024)

#define MRS(name) ({ uint64 _v; \
	__asm__ __volatile__("mrs %0, " #name : "=r"(_v)); _v; })

static const char* sNames[] = { "misc/el2_survey", NULL };
int32 api_version = B_CUR_DRIVER_API_VERSION;

typedef struct {
	char* buf;
	size_t len;
} dump_t;


static void
out(dump_t* d, const char* fmt, ...)
{
	va_list ap;
	if (d->len >= BUF_SIZE - 1)
		return;
	va_start(ap, fmt);
	int n = vsnprintf(d->buf + d->len, BUF_SIZE - d->len, fmt, ap);
	va_end(ap);
	if (n > 0)
		d->len += n;
	if (d->len > BUF_SIZE - 1)
		d->len = BUF_SIZE - 1;
}

#define REG(d, enc, label) \
	out(d, "%-22s 0x%016" B_PRIx64 "\n", label, MRS(enc))


typedef struct {
	uint64 hcr, midr, mpidr, currentel, vtcr, tpidr1, tpidr2, cnthctl;
} percpu_t;

static percpu_t sPerCpu[256];


static void
per_cpu(void* cookie, int cpu)
{
	if (cpu >= 256)
		return;
	percpu_t* p = &sPerCpu[cpu];
	p->currentel = MRS(CurrentEL);
	p->midr = MRS(S3_0_C0_C0_0);
	p->mpidr = MRS(S3_0_C0_C0_5);
	if ((p->currentel >> 2) >= 2) {
		p->hcr = MRS(S3_4_C1_C1_0);
		p->vtcr = MRS(S3_4_C2_C1_2);
		p->tpidr2 = MRS(S3_4_C13_C0_2);
		p->cnthctl = MRS(S3_4_C14_C1_0);
	}
	p->tpidr1 = MRS(S3_0_C13_C0_4);
}


static void
hexdump(dump_t* d, const char* tag, const uint8* p, uint32 len)
{
	out(d, "BEGIN-TABLE %s %u\n", tag, len);
	for (uint32 i = 0; i < len; i += 32) {
		out(d, "%s %06x:", tag, i);
		for (uint32 j = i; j < i + 32 && j < len; j++)
			out(d, "%02x", p[j]);
		out(d, "\n");
	}
	out(d, "END-TABLE %s\n", tag);
}


static uint32
mmio32(uint64 phys, uint32 offset)
{
	void* virt;
	uint64 page = phys & ~(uint64)(B_PAGE_SIZE - 1);
	uint64 within = (phys - page) + offset;
	size_t size = (within + 4 + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
	area_id area = map_physical_memory("el2_survey mmio", page, size,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &virt);
	if (area < 0)
		return 0xdeadbeef;
	uint32 v = *(volatile uint32*)((uint8*)virt + within);
	delete_area(area);
	return v;
}


static void
dump_gic_smmu(dump_t* d, acpi_module_info* acpi)
{
	void* t = NULL;
	if (acpi->get_table("APIC", 0, &t) == B_OK && t != NULL) {
		const uint8* m = (const uint8*)t;
		uint32 len = *(const uint32*)(m + 4);
		hexdump(d, "MADT", m, len);
		uint32 nGicr = 0, nIts = 0;
		for (uint32 o = 44; o + 2 <= len; ) {
			uint8 type = m[o], l = m[o + 1];
			if (l == 0)
				break;
			uint64 base;
			memcpy(&base, m + o + (type == 0xe ? 4 : 8), 8);
			if (type == 0xc) {
				out(d, "GICD base 0x%" B_PRIx64 " madt_version %u\n", base,
					m[o + 20]);
				out(d, "GICD_CTLR    0x%08x\n", mmio32(base, 0x0));
				out(d, "GICD_TYPER   0x%08x\n", mmio32(base, 0x4));
				out(d, "GICD_IIDR    0x%08x\n", mmio32(base, 0x8));
				out(d, "GICD_TYPER2  0x%08x\n", mmio32(base, 0xc));
				out(d, "GICD_PIDR2   0x%08x\n", mmio32(base, 0xffe8));
			} else if (type == 0xe && nGicr++ == 0) {
				out(d, "GICR region base 0x%" B_PRIx64 "\n", base);
				out(d, "GICR_CTLR    0x%08x\n", mmio32(base, 0x0));
				out(d, "GICR_IIDR    0x%08x\n", mmio32(base, 0x4));
				out(d, "GICR_TYPER   0x%08x%08x\n", mmio32(base, 0xc),
					mmio32(base, 0x8));
				out(d, "GICR_PIDR2   0x%08x\n", mmio32(base, 0xffe8));
			} else if (type == 0xf) {
				if (nIts++ < 4) {
					out(d, "ITS[%u] base 0x%" B_PRIx64 "\n", nIts - 1, base);
					out(d, "GITS_TYPER   0x%08x%08x\n", mmio32(base, 0xc),
						mmio32(base, 0x8));
					out(d, "GITS_PIDR2   0x%08x\n", mmio32(base, 0xffe8));
				}
			}
			o += l;
		}
		out(d, "MADT GICR regions %u, ITS entries %u\n", nGicr, nIts);
	} else
		out(d, "MADT: not available\n");

	if (acpi->get_table("GTDT", 0, &t) == B_OK && t != NULL)
		hexdump(d, "GTDT", (const uint8*)t, *(const uint32*)((uint8*)t + 4));
	else
		out(d, "GTDT: not available\n");

	if (acpi->get_table("IORT", 0, &t) == B_OK && t != NULL) {
		const uint8* r = (const uint8*)t;
		uint32 len = *(const uint32*)(r + 4);
		hexdump(d, "IORT", r, len);
		uint32 count = *(const uint32*)(r + 36);
		uint32 off = *(const uint32*)(r + 40);
		uint32 nSmmu = 0;
		for (uint32 i = 0; i < count && off + 4 <= len; i++) {
			uint8 type = r[off];
			uint16 l;
			memcpy(&l, r + off + 1, 2);
			if (type == 4 && nSmmu++ < 2) {
				uint64 base;
				memcpy(&base, r + off + 16, 8);
				out(d, "SMMUv3[%u] base 0x%" B_PRIx64 "\n", nSmmu - 1, base);
				out(d, "SMMU_IDR0    0x%08x\n", mmio32(base, 0x0));
				out(d, "SMMU_IDR1    0x%08x\n", mmio32(base, 0x4));
				out(d, "SMMU_IDR3    0x%08x\n", mmio32(base, 0xc));
				out(d, "SMMU_IDR5    0x%08x\n", mmio32(base, 0x14));
				out(d, "SMMU_IIDR    0x%08x\n", mmio32(base, 0x18));
				out(d, "SMMU_AIDR    0x%08x\n", mmio32(base, 0x1c));
				out(d, "SMMU_CR0     0x%08x\n", mmio32(base, 0x20));
			}
			if (l == 0)
				break;
			off += l;
		}
	} else
		out(d, "IORT: not available\n");
}


static void
build_dump(dump_t* d)
{
	uint64 el = MRS(CurrentEL) >> 2;
	out(d, "el2_survey v1\nCurrentEL %" B_PRIu64 "\n", el);

	REG(d, S3_0_C0_C0_0, "MIDR_EL1");
	REG(d, S3_0_C0_C0_6, "REVIDR_EL1");
	REG(d, S3_0_C0_C4_0, "ID_AA64PFR0_EL1");
	REG(d, S3_0_C0_C4_1, "ID_AA64PFR1_EL1");
	REG(d, S3_0_C0_C4_2, "ID_AA64PFR2_EL1");
	REG(d, S3_0_C0_C4_4, "ID_AA64ZFR0_EL1");
	REG(d, S3_0_C0_C4_5, "ID_AA64SMFR0_EL1");
	REG(d, S3_0_C0_C5_0, "ID_AA64DFR0_EL1");
	REG(d, S3_0_C0_C5_1, "ID_AA64DFR1_EL1");
	REG(d, S3_0_C0_C6_0, "ID_AA64ISAR0_EL1");
	REG(d, S3_0_C0_C6_1, "ID_AA64ISAR1_EL1");
	REG(d, S3_0_C0_C6_2, "ID_AA64ISAR2_EL1");
	REG(d, S3_0_C0_C6_3, "ID_AA64ISAR3_EL1");
	REG(d, S3_0_C0_C7_0, "ID_AA64MMFR0_EL1");
	uint64 mmfr0 = MRS(S3_0_C0_C7_0);
	REG(d, S3_0_C0_C7_1, "ID_AA64MMFR1_EL1");
	uint64 mmfr1 = MRS(S3_0_C0_C7_1);
	REG(d, S3_0_C0_C7_2, "ID_AA64MMFR2_EL1");
	REG(d, S3_0_C0_C7_3, "ID_AA64MMFR3_EL1");
	REG(d, S3_0_C0_C7_4, "ID_AA64MMFR4_EL1");
	REG(d, S3_3_C14_C0_0, "CNTFRQ_EL0");

	if (el >= 2) {
		REG(d, S3_4_C1_C1_0, "HCR_EL2");
		REG(d, S3_4_C1_C0_0, "SCTLR_EL2");
		REG(d, S3_4_C1_C1_1, "MDCR_EL2");
		REG(d, S3_4_C1_C1_2, "CPTR_EL2");
		REG(d, S3_4_C1_C1_3, "HSTR_EL2");
		REG(d, S3_4_C2_C0_2, "TCR_EL2");
		REG(d, S3_4_C2_C1_2, "VTCR_EL2");
		REG(d, S3_4_C2_C1_0, "VTTBR_EL2");
		REG(d, S3_4_C0_C0_0, "VPIDR_EL2");
		REG(d, S3_4_C0_C0_5, "VMPIDR_EL2");
		REG(d, S3_4_C12_C0_0, "VBAR_EL2");
		REG(d, S3_5_C12_C0_0, "VBAR_EL12");
		REG(d, S3_4_C13_C0_2, "TPIDR_EL2");
		REG(d, S3_0_C13_C0_4, "TPIDR_EL1");
		REG(d, S3_4_C14_C1_0, "CNTHCTL_EL2");
		REG(d, S3_4_C14_C0_3, "CNTVOFF_EL2");
		REG(d, S3_4_C14_C2_1, "CNTHP_CTL_EL2");
		REG(d, S3_4_C14_C3_1, "CNTHV_CTL_EL2");
		REG(d, S3_5_C14_C2_1, "CNTP_CTL_EL02");
		REG(d, S3_5_C14_C3_1, "CNTV_CTL_EL02");
		REG(d, S3_3_C14_C3_1, "CNTV_CTL_EL0");
		REG(d, S3_4_C12_C9_5, "ICC_SRE_EL2");
		REG(d, S3_0_C12_C12_5, "ICC_SRE_EL1");
		REG(d, S3_0_C12_C12_4, "ICC_CTLR_EL1");
		REG(d, S3_4_C12_C11_1, "ICH_VTR_EL2");
		REG(d, S3_4_C12_C11_0, "ICH_HCR_EL2");
		REG(d, S3_4_C12_C11_7, "ICH_VMCR_EL2");
		// FEAT_FGT (MMFR0[59:56]) and FEAT_HCX (MMFR1[43:40]) gate these.
		if (((mmfr0 >> 56) & 0xf) != 0) {
			REG(d, S3_4_C1_C1_4, "HFGRTR_EL2");
			REG(d, S3_4_C1_C1_5, "HFGWTR_EL2");
			REG(d, S3_4_C1_C1_6, "HFGITR_EL2");
		}
		if (((mmfr1 >> 40) & 0xf) != 0)
			REG(d, S3_4_C1_C2_2, "HCRX_EL2");
	}

	memset(sPerCpu, 0, sizeof(sPerCpu));
	call_all_cpus_sync(per_cpu, NULL);
	system_info si;
	get_system_info(&si);
	int32 cpus = si.cpu_count;
	out(d, "CPUs %d\n", cpus);
	for (int32 i = 0; i < cpus && i < 256; i++) {
		percpu_t* p = &sPerCpu[i];
		out(d, "cpu%03d EL%" B_PRIu64 " MIDR %08" B_PRIx64 " MPIDR %010"
			B_PRIx64 " HCR %016" B_PRIx64 " VTCR %016" B_PRIx64
			" TPIDR_EL1 %016" B_PRIx64 " TPIDR_EL2 %016" B_PRIx64
			" CNTHCTL %08" B_PRIx64 "\n", i, p->currentel >> 2, p->midr,
			p->mpidr, p->hcr, p->vtcr, p->tpidr1, p->tpidr2, p->cnthctl);
	}

	acpi_module_info* acpi = NULL;
	if (get_module(B_ACPI_MODULE_NAME, (module_info**)&acpi) == B_OK) {
		dump_gic_smmu(d, acpi);
		put_module(B_ACPI_MODULE_NAME);
	} else
		out(d, "ACPI module: not available\n");
	out(d, "END\n");
}


static status_t
s_open(const char* name, uint32 flags, void** cookie)
{
	dump_t* d = (dump_t*)malloc(sizeof(dump_t));
	if (d == NULL)
		return B_NO_MEMORY;
	d->buf = (char*)malloc(BUF_SIZE);
	if (d->buf == NULL) {
		free(d);
		return B_NO_MEMORY;
	}
	d->len = 0;
	build_dump(d);
	*cookie = d;
	return B_OK;
}


static status_t
s_close(void* cookie)
{
	return B_OK;
}


static status_t
s_free(void* cookie)
{
	dump_t* d = (dump_t*)cookie;
	free(d->buf);
	free(d);
	return B_OK;
}


static status_t
s_read(void* cookie, off_t pos, void* buffer, size_t* length)
{
	dump_t* d = (dump_t*)cookie;
	if (pos < 0 || (size_t)pos >= d->len) {
		*length = 0;
		return B_OK;
	}
	size_t n = d->len - pos;
	if (n > *length)
		n = *length;
	if (user_memcpy(buffer, d->buf + pos, n) != B_OK)
		return B_BAD_ADDRESS;
	*length = n;
	return B_OK;
}


static status_t
s_write(void* cookie, off_t pos, const void* buffer, size_t* length)
{
	*length = 0;
	return B_NOT_ALLOWED;
}


static device_hooks sHooks = {
	s_open, s_close, s_free, NULL, s_read, s_write
};


status_t init_hardware(void) { return B_OK; }
status_t init_driver(void) { return B_OK; }
void uninit_driver(void) {}
const char** publish_devices(void) { return sNames; }
device_hooks* find_device(const char* name) { return &sHooks; }
