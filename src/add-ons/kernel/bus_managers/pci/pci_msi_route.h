/*
 * Copyright 2026, DeBeOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef PCI_MSI_ROUTE_H
#define PCI_MSI_ROUTE_H


#include <stdint.h>


// What an MSI from bus:device.function is programmed with: the DeviceID the
// fabric presents to the translator, and which translator (on arm64 the MADT
// GIC ITS ID of the ITS the IORT path ends at). The controller module's
// get_msi_device_id hook answers both; without a hook, or when it fails, the
// answer is the bare BDF on any controller. Dropping the controller ID here
// reintroduces #1181 (every device on the first of several ITSes), so this is
// kept pure and graviton/scripts/haiku-iort-selftest runs it against the real
// IORT walk.

static const uint32_t kPciMsiAnyController = 0xffffffffu;


template<typename Hook>
static inline uint32_t
pci_msi_route(Hook hook, void* cookie, uint8_t bus, uint8_t device,
	uint8_t function, uint32_t* controllerID)
{
	*controllerID = kPciMsiAnyController;
	const uint32_t bdf = ((uint32_t)bus << 8) | ((uint32_t)device << 3)
		| (uint32_t)function;
	if (hook == NULL)
		return bdf;

	uint32_t deviceID = 0;
	uint32_t controller = kPciMsiAnyController;
	if (hook(cookie, bus, device, function, &deviceID, &controller) != 0)
		return bdf;

	*controllerID = controller;
	return deviceID;
}


#endif	// PCI_MSI_ROUTE_H
