/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 *
 * Just enough of the kernel environment for gicv3_its.cpp to build and run on
 * the build host against the model in ../model.cpp. Every name here is the
 * kernel's; the behaviour is the model's. Used by haiku-its-selftest only.
 */
#ifndef ITS_HOST_SHIM_H
#define ITS_HOST_SHIM_H

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int8_t int8;
typedef uint8_t uint8;
typedef int16_t int16;
typedef uint16_t uint16;
typedef int32_t int32;
typedef uint32_t uint32;
typedef int64_t int64;
typedef uint64_t uint64;
typedef uintptr_t addr_t;
typedef uint64_t phys_addr_t;
typedef int32 status_t;
typedef int64 bigtime_t;
typedef int32 area_id;
typedef int32 team_id;
typedef unsigned int u_int;

#define _PACKED __attribute__((packed))

// Haiku's error codes are negative; only their distinctness matters here.
#define B_OK				((status_t)0)
#define B_ERROR				((status_t)-1)
#define B_NO_MEMORY			((status_t)-0x80000000)
#define B_BAD_VALUE			((status_t)-0x7ffffffb)
#define B_TIMED_OUT			((status_t)-0x7ffffff7)
#define B_BUSY				((status_t)-0x7ffffff2)
#define B_NOT_SUPPORTED		((status_t)-0x7fffd000)
#define B_NAME_NOT_FOUND	((status_t)-0x7ffffff3)

#define B_PRId32 PRId32
#define B_PRIu32 PRIu32
#define B_PRIx32 PRIx32
#define B_PRIu64 PRIu64
#define B_PRIx64 PRIx64
#define B_PRId64 PRId64
#define B_PRIxPHYSADDR PRIx64
#define B_PRIuSIZE "zu"
#define B_PRIxSIZE "zx"

#define min_c(a, b) ((a) > (b) ? (b) : (a))
#define max_c(a, b) ((a) > (b) ? (a) : (b))
#define ROUNDUP(a, b) (((a) + ((b) - 1)) / (b) * (b))
#define B_PAGE_SIZE 4096
#define STATIC_ASSERT(x) static_assert(x, #x)

#define SMP_MAX_CPUS 256

// cpu.h
#define	CPU_AFF0(mpidr)	(u_int)(((mpidr) >> 0) & 0xff)
#define	CPU_AFF1(mpidr)	(u_int)(((mpidr) >> 8) & 0xff)
#define	CPU_AFF2(mpidr)	(u_int)(((mpidr) >> 16) & 0xff)
#define	CPU_AFF3(mpidr)	(u_int)(((mpidr) >> 32) & 0xff)

struct arch_cpu_info { uint64 mpidr; };
struct cpu_ent { arch_cpu_info arch; };
extern cpu_ent gCPU[SMP_MAX_CPUS];
int32 smp_get_num_cpus();
void arch_cpu_pause();
uint64 model_read_mpidr();
#define READ_SPECIALREG(reg) model_read_mpidr()

// KernelExport.h / vm.h
#define B_ANY_KERNEL_ADDRESS	4
#define B_CONTIGUOUS			3
#define B_KERNEL_READ_AREA		16
#define B_KERNEL_WRITE_AREA		32
#define B_SYSTEM_TEAM			1

struct physical_entry {
	phys_addr_t	address;
	size_t		size;
};

area_id create_area(const char* name, void** address, uint32 spec,
	size_t size, uint32 lock, uint32 protection);
status_t delete_area(area_id area);
status_t get_memory_map(const void* address, size_t size,
	physical_entry* table, int32 numEntries);
area_id vm_map_physical_memory(team_id team, const char* name, void** address,
	uint32 addressSpec, addr_t size, uint32 protection,
	phys_addr_t physicalAddress, bool alreadyWired);
bigtime_t system_time();
// The C library has its own dprintf(int fd, ...); keep the kernel's apart.
#define dprintf kernel_dprintf
extern "C" void kernel_dprintf(const char* format, ...)
	__attribute__((format(printf, 1, 2)));

// interrupts.h
enum interrupt_type { INTERRUPT_TYPE_EXCEPTION, INTERRUPT_TYPE_IRQ };
status_t allocate_io_interrupt_vectors(int32 count, int32* startVector,
	enum interrupt_type type, bool independentVectors = false);
void free_io_interrupt_vectors(int32 count, int32 startVector);

// lock.h: single-threaded here, so locks only have to exist.
struct mutex { const char* name; };
static inline void mutex_init(mutex* lock, const char* name)
	{ lock->name = name; }
typedef struct { int32 value; } spinlock;
#define B_INITIALIZE_SPINLOCK(lock) ((lock)->value = 0)

// util/AutoLock.h
struct MutexLocker { MutexLocker(mutex&) {} };
struct InterruptsSpinLocker { InterruptsSpinLocker(spinlock&) {} };

#endif	// ITS_HOST_SHIM_H
