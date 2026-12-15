/*
 * Copyright 2022, Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_GENERIC_MSI_H
#define _KERNEL_ARCH_GENERIC_MSI_H

#include <SupportDefs.h>


// "Whichever MSI controller the platform would pick": no firmware description
// of which controller a requester is wired to.
#define MSI_ANY_CONTROLLER	0xffffffffu


#ifdef __cplusplus

class MSIInterface {
public:
	virtual status_t AllocateVectors(
		uint32 count, uint32& startVector, uint64& address, uint32& data) = 0;
	virtual void FreeVectors(uint32 count, uint32 startVector) = 0;

	// Message-translating interrupt controllers -- the GICv3 ITS in
	// particular -- have to know which device will emit the message, since
	// the translation is keyed on the requester ID. Controllers that simply
	// hand out an address/data pair can ignore it.
	virtual status_t AllocateVectors(uint32 requesterID, uint32 count,
		uint32& startVector, uint64& address, uint32& data)
	{
		return AllocateVectors(count, startVector, address, data);
	}

	// And on a machine with several of them, which one: the firmware wires
	// each requester to one (ACPI IORT -> MADT GIC ITS ID), and only that one
	// translates its writes. controllerID is that ID, or MSI_ANY_CONTROLLER.
	virtual status_t AllocateVectors(uint32 controllerID, uint32 requesterID,
		uint32 count, uint32& startVector, uint64& address, uint32& data)
	{
		return AllocateVectors(requesterID, count, startVector, address, data);
	}
};


extern "C" {
void msi_set_interface(MSIInterface* interface);
#endif

bool		msi_supported();
status_t	msi_allocate_vectors(uint32 count, uint32 *startVector,
				uint64 *address, uint32 *data);
status_t	msi_allocate_vectors_for_device(uint32 requesterID, uint32 count,
				uint32 *startVector, uint64 *address, uint32 *data);
status_t	msi_allocate_vectors_for_device_on(uint32 controllerID,
				uint32 requesterID, uint32 count, uint32 *startVector,
				uint64 *address, uint32 *data);
void		msi_free_vectors(uint32 count, uint32 startVector);

#ifdef __cplusplus
}
#endif


#endif	// _KERNEL_ARCH_GENERIC_MSI_H
