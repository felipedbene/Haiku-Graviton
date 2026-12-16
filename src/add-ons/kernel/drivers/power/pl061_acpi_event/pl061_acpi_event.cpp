/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * ARM PrimeCell PL061 GPIO controller (ACPI _HID "ARMH0061"), driven as a
 * source of GPIO-signalled ACPI events.
 */


/*!	Why this driver exists at all.

	On a PC the power button is an ACPI fixed feature: pressing it sets a bit in
	the PM1 event block, the SCI fires, and ACPICA dispatches a fixed event.
	Hardware-reduced platforms -- which is every ARM server, and which is what
	HW_REDUCED_ACPI in the FADT announces -- have no PM1 event block at all.
	There, the button is a *control-method* device (PNP0C0C) whose _Exx method
	is run when a particular GPIO pin toggles, and the method's AML issues a
	Notify() that the driver of the button device receives. The chain is:

	  pin toggles -> GPIO controller raises its interrupt
	    -> this driver runs the pin's _Exx method
	      -> the AML in that method does Notify(PWRB, 0x80)
	        -> acpi_button's notify handler marks /dev/power/button/power
	          -> power_daemon reads it and asks the registrar to shut down

	Haiku implemented none of the first two steps, so the middle of that chain
	was missing and the last three could never happen. That is a real problem on
	a virtual machine, because the hypervisor's "please shut down" request is
	exactly this event: an AWS Nitro instance being stopped is sent the
	equivalent of one power-button press and then hard powered off a few minutes
	later, so a guest that cannot receive the event never shuts down cleanly and
	loses every unflushed write, every time.

	Nothing here is specific to one machine, and nothing may be hardcoded: the
	register base, the interrupt number, the pin numbers and the method names
	all differ between instance types of the same family, never mind between
	vendors. Everything is read from the namespace -- _CRS for the registers and
	the interrupt, _AEI for the pins -- which is also what makes this the
	generic PL061 event driver rather than a workaround.

	Deliberately not implemented: GPIO as a general resource. Haiku has no GPIO
	framework to plug into, and inventing one is not needed to receive an ACPI
	event. This driver only ever touches pins that firmware listed in _AEI, and
	only ever reports them to firmware's own methods.
*/


#include <ACPI.h>
#include <KernelExport.h>
#include <dpc.h>

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "acpi.h"

#include "pl061_event_gate.h"


#define PL061_MODULE_NAME	"drivers/power/pl061_acpi_event/driver_v1"

//#define TRACE_PL061
#ifdef TRACE_PL061
#	define TRACE(x...)	dprintf("pl061: " x)
#else
#	define TRACE(x...)
#endif
#define INFO(x...)	dprintf("pl061: " x)
#define ERROR(x...)	dprintf("pl061: " x)


/*	PL061 register offsets (ARM DDI 0190B). Every register is eight bits wide,
	one bit per pin, and the TRM permits byte access -- which is what Linux's
	driver does on this same hardware, so it is the access size known to work.
*/
#define PL061_GPIODIR	0x400	// direction, 0 = input
#define PL061_GPIOIS	0x404	// interrupt sense, 0 = edge, 1 = level
#define PL061_GPIOIBE	0x408	// both edges, 1 = both
#define PL061_GPIOIEV	0x40c	// event, 1 = rising/high, 0 = falling/low
#define PL061_GPIOIE	0x410	// interrupt enable, 1 = enabled
#define PL061_GPIOMIS	0x418	// masked interrupt status
#define PL061_GPIOIC	0x41c	// interrupt clear, write 1 to clear

#define PL061_PIN_COUNT	8

// The re-arm timer's delay after a dispatch: the hold-off before masked pins
// may interrupt again. One power-button press is one event; on c9g.metal a
// single EC2 reboot or stop request is a burst of millions of edges lasting
// seconds (#1209, see pl061_event_gate.h), and without a hold-off every one of
// them would run the method again. The timer is shared by the controller's
// pins, so a pin that fired during another's hold-off may be re-armed sooner
// (pl061_event_gate.h). An edge that arrives while a pin is masked is not
// lost: it stays latched and fires when the pin is re-armed.
#define PL061_REARM_DELAY	1000000	// microseconds


static device_manager_info* sDeviceManager;
static acpi_module_info* sAcpi;
static dpc_module_info* sDPC;


struct pl061_event {
	uint8	pin;
	char	method[8];	// "_E03", "_L04", ...
};


struct pl061_info {
	timer			rearmTimer;		// user_data is this controller

	acpi_handle		handle;
	area_id			registersArea;
	uint8* volatile	registers;
	int32			irq;
	bool			irqInstalled;
	void*			dpcQueue;

	// Guards gate and GPIOIE, which the interrupt handler, the dispatch and the
	// re-arm timer all change.
	spinlock		lock;
	pl061_gate		gate;

	// Calls the gate asked for from the interrupt handler or the re-arm hook
	// -- queue_dpc(), and add_timer() when that fails -- that have been
	// decided under the lock but not made yet. Each path takes one in the
	// same critical section as the gate's answer and drops it as its last
	// touch of the controller; both run with interrupts disabled. Uninit
	// waits for zero after closing the gate, because nothing stops such a
	// queue_dpc() from reaching a queue that delete_dpc_queue() has freed
	// (#1221). The dispatch takes none: delete_dpc_queue() itself waits for
	// it.
	int32			inFlight;

	pl061_event		events[PL061_PIN_COUNT];
	uint32			eventCount;
};


static inline uint8
pl061_read(pl061_info* bus, uint32 offset)
{
	return *(volatile uint8*)(bus->registers + offset);
}


static inline void
pl061_write(pl061_info* bus, uint32 offset, uint8 value)
{
	*(volatile uint8*)(bus->registers + offset) = value;
}


static inline void
pl061_set_bit(pl061_info* bus, uint32 offset, uint8 mask, bool set)
{
	uint8 value = pl061_read(bus, offset);
	if (set)
		value |= mask;
	else
		value &= ~mask;
	pl061_write(bus, offset, value);
}


//	#pragma mark - resource parsing


struct pl061_crs {
	uint64	base;
	uint64	length;
	int32	irq;
};


static acpi_status
pl061_parse_crs(ACPI_RESOURCE* res, void* context)
{
	pl061_crs* crs = (pl061_crs*)context;

	switch (res->Type) {
		case ACPI_RESOURCE_TYPE_FIXED_MEMORY32:
			crs->base = res->Data.FixedMemory32.Address;
			crs->length = res->Data.FixedMemory32.AddressLength;
			break;
		case ACPI_RESOURCE_TYPE_MEMORY32:
			crs->base = res->Data.Memory32.Minimum;
			crs->length = res->Data.Memory32.AddressLength;
			break;
		case ACPI_RESOURCE_TYPE_ADDRESS64:
			crs->base = res->Data.Address64.Address.Minimum;
			crs->length = res->Data.Address64.Address.AddressLength;
			break;
		case ACPI_RESOURCE_TYPE_EXTENDED_IRQ:
			if (res->Data.ExtendedIrq.InterruptCount > 0)
				crs->irq = res->Data.ExtendedIrq.Interrupts[0];
			break;
		case ACPI_RESOURCE_TYPE_IRQ:
			if (res->Data.Irq.InterruptCount > 0)
				crs->irq = res->Data.Irq.Interrupts[0];
			break;
		default:
			break;
	}

	return B_OK;
}


static acpi_status
pl061_parse_aei(ACPI_RESOURCE* res, void* context)
{
	pl061_info* bus = (pl061_info*)context;

	if (res->Type != ACPI_RESOURCE_TYPE_GPIO
		|| res->Data.Gpio.ConnectionType != ACPI_RESOURCE_GPIO_TYPE_INT) {
		return B_OK;
	}

	// PinTableLength counts entries, not bytes (see AcpiRsCalculate*, which
	// multiplies it by two to get the AML byte count).
	for (uint16 i = 0; i < res->Data.Gpio.PinTableLength; i++) {
		uint16 pin = res->Data.Gpio.PinTable[i];
		if (pin >= PL061_PIN_COUNT) {
			ERROR("_AEI lists pin %u, which this controller does not have\n",
				pin);
			continue;
		}
		if (bus->eventCount >= PL061_PIN_COUNT)
			return AE_CTRL_TERMINATE;

		const bool edge = res->Data.Gpio.Triggering == ACPI_EDGE_SENSITIVE;

		// ACPI 6.x 5.6.5: a GPIO-signalled event is named _Exx for an
		// edge-triggered pin and _Lxx for a level-triggered one, xx being the
		// pin number in hex. Firmware is not always consistent about which
		// spelling it uses, so accept whichever one is actually present rather
		// than trusting the descriptor. This has to be settled now, by looking
		// the name up: probing it by evaluation would *press the button*.
		pl061_event& event = bus->events[bus->eventCount];
		acpi_handle methodHandle;
		snprintf(event.method, sizeof(event.method), "_%c%02X",
			edge ? 'E' : 'L', pin);
		if (sAcpi->get_handle(bus->handle, event.method, &methodHandle)
				!= B_OK) {
			snprintf(event.method, sizeof(event.method), "_%c%02X",
				edge ? 'L' : 'E', pin);
			if (sAcpi->get_handle(bus->handle, event.method, &methodHandle)
					!= B_OK) {
				ERROR("_AEI lists pin %u but there is no _E%02X or _L%02X "
					"method to run for it; ignoring the pin\n", pin, pin, pin);
				continue;
			}
		}

		// Configure the pin before it is armed. Note the order below in
		// pl061_configure(): the latched state is cleared last but one and the
		// enable comes last, because a pin left latched by firmware would
		// otherwise fire the moment it is enabled -- which, for the power
		// button, means shutting the machine down as it finishes booting.
		event.pin = (uint8)pin;
		bus->eventCount++;

		INFO("pin %u -> %s (%s triggered, active %s)\n", pin, event.method,
			edge ? "edge" : "level",
			res->Data.Gpio.Polarity == ACPI_ACTIVE_LOW ? "low"
				: (res->Data.Gpio.Polarity == ACPI_ACTIVE_BOTH ? "both"
					: "high"));
	}

	return B_OK;
}


static void
pl061_configure(pl061_info* bus, ACPI_RESOURCE_GPIO* gpio, uint8 pin)
{
	const uint8 mask = 1 << pin;

	// An event pin is an input.
	pl061_set_bit(bus, PL061_GPIODIR, mask, false);

	pl061_set_bit(bus, PL061_GPIOIS, mask,
		gpio->Triggering != ACPI_EDGE_SENSITIVE);
	pl061_set_bit(bus, PL061_GPIOIBE, mask,
		gpio->Polarity == ACPI_ACTIVE_BOTH);
	pl061_set_bit(bus, PL061_GPIOIEV, mask,
		gpio->Polarity != ACPI_ACTIVE_LOW);
}


//	#pragma mark - interrupt and event dispatch


static void pl061_dispatch_events(void* data);
static int32 pl061_rearm(timer* rearmTimer);


/*!	Queues the dispatch the gate asked for. Called without bus->lock, from
	interrupt context or the timer hook, holding the bus->inFlight count the
	caller took with the gate's answer; drops it. On failure the gate sets the
	re-arm timer, whose hook tries again, so the pins cannot stay masked for
	good.
*/
static void
pl061_queue_dispatch(pl061_info* bus)
{
	// queue_dpc() is documented to be callable from an interrupt handler.
	// The gate never has more than one dispatch queued, so the queue cannot
	// fill, and uninit waits for this call (bus->inFlight) before
	// delete_dpc_queue(), so it cannot see B_CANCELED either. A failure is
	// therefore not expected; the retry is there so that one cannot leave the
	// pins masked for good.
	if (sDPC->queue_dpc(bus->dpcQueue, pl061_dispatch_events, bus) != B_OK) {
		acquire_spinlock(&bus->lock);
		const bool schedule = pl061_gate_queue_failed(&bus->gate);
		release_spinlock(&bus->lock);

		if (schedule) {
			ERROR("could not queue the event dispatch; retrying in %d ms\n",
				PL061_REARM_DELAY / 1000);
			add_timer(&bus->rearmTimer, pl061_rearm, PL061_REARM_DELAY,
				B_ONE_SHOT_RELATIVE_TIMER);
		}
	}

	// The last touch of bus on this path: uninit may free it from here on.
	atomic_add(&bus->inFlight, -1);
}


static int32
pl061_rearm(timer* rearmTimer)
{
	pl061_info* bus = (pl061_info*)rearmTimer->user_data;

	// Timer hooks run with interrupts disabled.
	bool queue;
	acquire_spinlock(&bus->lock);
	const uint8 rearm = pl061_gate_rearm(&bus->gate, &queue);
	if (rearm != 0)
		pl061_set_bit(bus, PL061_GPIOIE, rearm, true);
	if (queue)
		atomic_add(&bus->inFlight, 1);
	release_spinlock(&bus->lock);

	if (queue)
		pl061_queue_dispatch(bus);

	return B_HANDLED_INTERRUPT;
}


static void
pl061_dispatch_events(void* data)
{
	pl061_info* bus = (pl061_info*)data;

	cpu_status state = disable_interrupts();
	acquire_spinlock(&bus->lock);
	const uint8 pending = pl061_gate_take(&bus->gate);
	release_spinlock(&bus->lock);
	restore_interrupts(state);

	for (uint32 i = 0; i < bus->eventCount; i++) {
		pl061_event& event = bus->events[i];
		if ((pending & (1 << event.pin)) == 0)
			continue;

		// Log this at INFO, not TRACE. A GPIO event here is rare -- on a Nitro
		// guest it is the hypervisor's stop/reboot request arriving as the
		// platform power button -- so it costs nothing to record, and it is the
		// only externally visible sign that the inbound reset path fired at all.
		// Without it the whole chain is silent, which is exactly what made this
		// path impossible to tell apart from a no-op when verifying it.
		INFO("pin %u signalled; running %s\n", event.pin, event.method);
		status_t status = sAcpi->evaluate_method(bus->handle, event.method,
			NULL, NULL);
		if (status != B_OK) {
			ERROR("%s failed: %s\n", event.method, strerror(status));
		}
	}

	// The pins stay masked until the hold-off has passed (pl061_rearm()).
	// This add_timer() needs no bus->inFlight count: it runs on the DPC
	// thread, and uninit's delete_dpc_queue() waits for that thread to exit
	// (dpc.c: wait_for_thread()) before it cancels the timer.
	state = disable_interrupts();
	acquire_spinlock(&bus->lock);
	const bool schedule = pl061_gate_dispatched(&bus->gate);
	release_spinlock(&bus->lock);
	restore_interrupts(state);

	if (schedule) {
		add_timer(&bus->rearmTimer, pl061_rearm, PL061_REARM_DELAY,
			B_ONE_SHOT_RELATIVE_TIMER);
	}
}


static int32
pl061_interrupt_handler(void* data)
{
	pl061_info* bus = (pl061_info*)data;

	acquire_spinlock(&bus->lock);

	const uint8 status = pl061_read(bus, PL061_GPIOMIS);
	if (status == 0) {
		release_spinlock(&bus->lock);
		return B_UNHANDLED_INTERRUPT;
	}

	// Mask the pins that fired, then acknowledge them. The GIC sees the PL061
	// as a level interrupt, so leaving a pin both enabled and latched would
	// re-enter this handler forever; and with only the acknowledge, a pin that
	// keeps toggling -- as the power-button pin does for seconds on c9g.metal
	// (#1209) -- interrupts once per edge. Masked, an edge still latches in
	// GPIORIS and fires when pl061_rearm() enables the pin again.
	uint8 mask;
	const bool queue = pl061_gate_interrupt(&bus->gate, status, &mask);
	pl061_set_bit(bus, PL061_GPIOIE, mask, false);
	pl061_write(bus, PL061_GPIOIC, mask);
	if (queue)
		atomic_add(&bus->inFlight, 1);

	release_spinlock(&bus->lock);

	// AML cannot be evaluated from interrupt context, so the work is deferred.
	if (queue)
		pl061_queue_dispatch(bus);

	return B_HANDLED_INTERRUPT;
}


/*!	Zeroes a controller and sets up what the interrupt, dispatch and timer
	paths share. Separate from pl061_init_driver() so the host selftest can
	set a controller up without the ACPI namespace.
*/
static void
pl061_init_state(pl061_info* bus)
{
	memset(bus, 0, sizeof(*bus));
	B_INITIALIZE_SPINLOCK(&bus->lock);
	bus->rearmTimer.user_data = bus;
	bus->registersArea = -1;
	bus->irq = -1;
}


/*!	Enables the event pins, with bus->lock held like every other GPIOIE
	update: the handler is already installed, and a pin firmware left
	enabled outside _AEI could interrupt and read-modify-write GPIOIE too.
*/
static void
pl061_arm(pl061_info* bus, uint8 eventMask)
{
	cpu_status state = disable_interrupts();
	acquire_spinlock(&bus->lock);
	pl061_set_bit(bus, PL061_GPIOIE, eventMask, true);
	release_spinlock(&bus->lock);
	restore_interrupts(state);
}


//	#pragma mark - driver module API


static float
pl061_support(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK) {
		return -1;
	}
	if (strcmp(bus, "acpi") != 0)
		return 0.0;

	uint32 deviceType;
	if (sDeviceManager->get_attr_uint32(parent, ACPI_DEVICE_TYPE_ITEM,
			&deviceType, false) != B_OK || deviceType != ACPI_TYPE_DEVICE) {
		return 0.0;
	}

	const char* hid;
	if (sDeviceManager->get_attr_string(parent, ACPI_DEVICE_HID_ITEM, &hid,
			false) != B_OK || strcmp(hid, "ARMH0061") != 0) {
		return 0.0;
	}

	return 0.6;
}


static status_t
pl061_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "PL061 GPIO ACPI events" }},

		// This driver publishes no device of its own -- it exists to run
		// firmware's event methods -- so without this the device manager would
		// uninitialize it again as unused the moment registration finished.
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED }},
		{ NULL }
	};

	return sDeviceManager->register_node(parent, PL061_MODULE_NAME, attrs,
		NULL, NULL);
}


/*!	Second _AEI pass: configure the pins this driver accepted.

	Splitting configuration out of pl061_parse_aei() keeps the registers
	untouched until the mapping has succeeded, so a controller whose _CRS we
	could not map is never half-programmed.
*/
static acpi_status
pl061_configure_aei(ACPI_RESOURCE* res, void* context)
{
	pl061_info* bus = (pl061_info*)context;

	if (res->Type != ACPI_RESOURCE_TYPE_GPIO
		|| res->Data.Gpio.ConnectionType != ACPI_RESOURCE_GPIO_TYPE_INT) {
		return B_OK;
	}

	for (uint16 i = 0; i < res->Data.Gpio.PinTableLength; i++) {
		const uint16 pin = res->Data.Gpio.PinTable[i];
		for (uint32 j = 0; j < bus->eventCount; j++) {
			if (bus->events[j].pin == pin)
				pl061_configure(bus, &res->Data.Gpio, (uint8)pin);
		}
	}

	return B_OK;
}


static status_t
pl061_init_driver(device_node* node, void** _cookie)
{
	device_node* parent = sDeviceManager->get_parent_node(node);
	if (parent == NULL)
		return B_ERROR;

	const char* path;
	status_t status = sDeviceManager->get_attr_string(parent,
		ACPI_DEVICE_PATH_ITEM, &path, false);
	sDeviceManager->put_node(parent);
	if (status != B_OK) {
		ERROR("no ACPI path attribute\n");
		return status;
	}

	pl061_info* bus = new(std::nothrow) pl061_info;
	if (bus == NULL)
		return B_NO_MEMORY;
	pl061_init_state(bus);

	status = sAcpi->get_handle(NULL, path, &bus->handle);
	if (status != B_OK) {
		ERROR("cannot resolve %s\n", path);
		delete bus;
		return status;
	}

	// _CRS: where the registers are and which interrupt the controller drives.
	pl061_crs crs = { 0, 0, -1 };
	status = sAcpi->walk_resources(bus->handle, (char*)"_CRS",
		pl061_parse_crs, &crs);
	if (status != B_OK || crs.base == 0 || crs.length == 0 || crs.irq < 0) {
		ERROR("%s has no usable _CRS (base %#" B_PRIx64 ", length %#" B_PRIx64
			", irq %" B_PRId32 ")\n", path, crs.base, crs.length, crs.irq);
		delete bus;
		return B_ERROR;
	}
	bus->irq = crs.irq;

	// _AEI: which pins firmware wants events for. A PL061 with no _AEI is a
	// plain GPIO controller with nothing here to offer it, so leave it alone
	// rather than claiming it.
	status = sAcpi->walk_resources(bus->handle, (char*)"_AEI",
		pl061_parse_aei, bus);
	if (status != B_OK || bus->eventCount == 0) {
		TRACE("%s declares no ACPI event pins\n", path);
		delete bus;
		return B_ERROR;
	}

	bus->registersArea = map_physical_memory("PL061 GPIO registers",
		(phys_addr_t)crs.base, (size_t)crs.length, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, (void**)&bus->registers);
	if (bus->registersArea < 0) {
		ERROR("cannot map registers at %#" B_PRIx64 "\n", crs.base);
		status = bus->registersArea;
		delete bus;
		return status;
	}

	status = sDPC->new_dpc_queue(&bus->dpcQueue, "pl061 events",
		B_NORMAL_PRIORITY);
	if (status != B_OK) {
		ERROR("cannot create a DPC queue: %s\n", strerror(status));
		delete_area(bus->registersArea);
		delete bus;
		return status;
	}

	uint8 eventMask = 0;
	for (uint32 i = 0; i < bus->eventCount; i++)
		eventMask |= 1 << bus->events[i].pin;

	// Mask first: whatever state firmware left the controller in, no pin of
	// ours may deliver an interrupt until it is fully configured.
	pl061_set_bit(bus, PL061_GPIOIE, eventMask, false);

	sAcpi->walk_resources(bus->handle, (char*)"_AEI", pl061_configure_aei, bus);

	// Discard anything latched during boot, then arm. In this order: an edge
	// that firmware left pending is not an event this Haiku ever saw, and
	// acting on it would shut the machine down moments after it came up.
	pl061_write(bus, PL061_GPIOIC, eventMask);

	status = install_io_interrupt_handler(bus->irq, pl061_interrupt_handler,
		bus, 0);
	if (status != B_OK) {
		ERROR("cannot install a handler for irq %" B_PRId32 ": %s\n", bus->irq,
			strerror(status));
		sDPC->delete_dpc_queue(bus->dpcQueue);
		delete_area(bus->registersArea);
		delete bus;
		return status;
	}
	bus->irqInstalled = true;

	pl061_arm(bus, eventMask);

	INFO("%s: %" B_PRIu32 " event pin(s) armed on irq %" B_PRId32 "\n", path,
		bus->eventCount, bus->irq);

	*_cookie = bus;
	return B_OK;
}


static void
pl061_uninit_driver(void* cookie)
{
	pl061_info* bus = (pl061_info*)cookie;
	if (bus == NULL)
		return;

	uint8 eventMask = 0;
	for (uint32 i = 0; i < bus->eventCount; i++)
		eventMask |= 1 << bus->events[i].pin;

	// Close the gate first: from here on nothing queues a dispatch or sets the
	// re-arm timer, and the re-arm timer enables nothing.
	cpu_status state = disable_interrupts();
	acquire_spinlock(&bus->lock);
	bus->gate.closing = true;
	if (bus->registers != NULL)
		pl061_set_bit(bus, PL061_GPIOIE, eventMask, false);
	release_spinlock(&bus->lock);
	restore_interrupts(state);

	// A queue_dpc() (or the add_timer() after a failed one) decided before the
	// gate closed may still be on its way, on another CPU, from the handler or
	// the re-arm hook. Let each land before tearing down what it touches: once
	// the count is zero, neither path can queue a dispatch or set the timer
	// again (#1221). Both run with interrupts disabled, are a few
	// instructions long and never block.
	while (atomic_get(&bus->inFlight) != 0)
		spin(1);

	if (bus->irqInstalled) {
		remove_io_interrupt_handler(bus->irq, pl061_interrupt_handler, bus);
	}

	// After the interrupt source is gone, so nothing can queue onto it. This
	// waits for a dispatch that is running, and runs one that was queued but
	// had not started; with the gate closed that one evaluates nothing
	// (pl061_gate_take()).
	if (bus->dpcQueue != NULL)
		sDPC->delete_dpc_queue(bus->dpcQueue);

	// Last, after everything that sets it, and twice. The re-arm hook drops
	// its in-flight count inside pl061_queue_dispatch(), after it may have
	// re-added the timer but before it has returned to timer_interrupt(),
	// which only clears current_event once the hook is back
	// (src/system/kernel/timer.cpp:265-292). A cancel_timer() in that window
	// finds the hook "running": it waits for it and returns without unlinking
	// the re-added timer (timer.cpp:415-428). When the first call returns, no
	// hook is running any more, and with the gate closed and nothing in
	// flight nothing can add the timer again; so the second call either
	// unlinks the re-added timer or waits for a hook that does nothing.
	// The return values are not used: neither call's return value says
	// whether the timer can still fire.
	cancel_timer(&bus->rearmTimer);
	cancel_timer(&bus->rearmTimer);

	if (bus->registersArea >= 0)
		delete_area(bus->registersArea);

	delete bus;
}


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{ B_ACPI_MODULE_NAME, (module_info**)&sAcpi },
	{ B_DPC_MODULE_NAME, (module_info**)&sDPC },
	{}
};


static driver_module_info sPL061DriverModule = {
	{
		PL061_MODULE_NAME,
		0,
		NULL
	},

	pl061_support,
	pl061_register_device,
	pl061_init_driver,
	pl061_uninit_driver,
	NULL,	// register_child_devices
	NULL,	// rescan
	NULL,	// removed
};


module_info* modules[] = {
	(module_info*)&sPL061DriverModule,
	NULL
};
