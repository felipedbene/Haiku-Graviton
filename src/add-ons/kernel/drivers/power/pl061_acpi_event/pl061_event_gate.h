/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PL061_EVENT_GATE_H
#define PL061_EVENT_GATE_H


/*!	The per-controller state machine that decides when a PL061 event pin may
	interrupt again, kept free of kernel headers so the host selftest
	(graviton/scripts/haiku-pl061-selftest) compiles exactly this code.

	Why it exists (#1209). On c9g.metal an EC2 reboot or stop request is not
	one edge on the power-button pin but a burst of them: Amazon Linux on the
	same box counts about 1.6 million pin-0 interrupts a second for between two
	and twenty-two seconds (graviton/evidence/1209/). The driver used to
	acknowledge each edge and queue one DPC per interrupt, so the 64-slot DPC
	queue filled within microseconds and every further edge printed "could not
	queue the event dispatch" from interrupt context, one line per edge, while
	the method kept running back to back. The guest never got as far as
	shutting down.

	What the gate does instead, which is what Linux's ACPI GPIO events get
	from IRQF_ONESHOT plus its threaded handler, made explicit:

	  - an interrupt masks the pins that fired (GPIOIE) until they are
	    re-armed, so a burst costs one interrupt, not millions;
	  - at most one dispatch is ever queued, however many pins fire;
	  - after the methods ran, one re-arm timer per controller is set for the
	    hold-off, and when it fires it re-enables every masked pin whose method
	    is done. A burst that outlasts the hold-off therefore produces one more
	    dispatch per hold-off period instead of a storm. The timer is shared,
	    so a pin that fired during another pin's hold-off can be re-armed
	    sooner than one hold-off after its own method ran; repeats stay bounded
	    at about two dispatches per hold-off;
	  - if the dispatch cannot be queued, the re-arm timer is set anyway and
	    retries the queueing when it fires, so a failed queue_dpc() never
	    leaves the pins masked for the rest of the boot.

	Nothing is lost: the PL061 latches an edge in GPIORIS whether or not the
	pin is enabled (only GPIOMIS is gated by GPIOIE, ARM DDI 0190B 3.3.8), so
	an edge that arrives while a pin is masked fires as soon as it is re-armed.

	Every function here must be called with the controller's lock held; the
	caller performs the register writes and the queueing the result asks for,
	under the same lock for the registers.
*/


#ifdef PL061_GATE_HOST_TEST
#	include <stdint.h>
typedef uint8_t uint8;
#endif


struct pl061_gate {
	uint8	pending;		// fired, not yet handed to a dispatch
	uint8	held;			// masked by an interrupt, waiting to be re-armed
	uint8	running;		// taken by the dispatch that is running now
	bool	dispatchQueued;	// a dispatch is queued and has not started yet
	bool	rearmScheduled;	// the re-arm timer is set
	bool	closing;		// uninit has begun: queue and schedule nothing
};


/*!	Interrupt with masked status \a fired. Returns in \a _mask the pins the
	caller must disable in GPIOIE (and then clear in GPIOIC), and whether it
	must queue a dispatch.
*/
static inline bool
pl061_gate_interrupt(pl061_gate* gate, uint8 fired, uint8* _mask)
{
	gate->held |= fired;
	gate->pending |= fired;
	*_mask = fired;

	if (gate->closing || gate->dispatchQueued || gate->pending == 0)
		return false;
	gate->dispatchQueued = true;
	return true;
}


/*!	queue_dpc() failed for the dispatch pl061_gate_interrupt() asked for.
	Returns whether the caller must set the re-arm timer, which queues the
	dispatch again when it fires (pl061_gate_rearm()).
*/
static inline bool
pl061_gate_queue_failed(pl061_gate* gate)
{
	gate->dispatchQueued = false;
	if (gate->closing || gate->rearmScheduled)
		return false;
	gate->rearmScheduled = true;
	return true;
}


/*!	A dispatch starts: returns the pins whose methods it has to run. Once
	uninit has begun that is none: delete_dpc_queue() still runs a dispatch
	that was queued but had not started, and it must not evaluate AML then.
*/
static inline uint8
pl061_gate_take(pl061_gate* gate)
{
	gate->dispatchQueued = false;
	if (gate->closing)
		return 0;
	const uint8 pending = gate->pending;
	gate->pending = 0;
	gate->running |= pending;
	return pending;
}


/*!	A dispatch finished running methods. Returns whether the caller must set
	the re-arm timer.
*/
static inline bool
pl061_gate_dispatched(pl061_gate* gate)
{
	gate->running = 0;
	if (gate->closing || gate->rearmScheduled || gate->held == 0)
		return false;
	gate->rearmScheduled = true;
	return true;
}


/*!	The re-arm timer fired. Returns the pins the caller must enable again in
	GPIOIE, and in \a _queue whether it must queue a dispatch that an earlier
	queue_dpc() failure left undone. A pin whose method has not finished yet
	stays masked; the dispatch that runs it sets the timer again when done.
*/
static inline uint8
pl061_gate_rearm(pl061_gate* gate, bool* _queue)
{
	gate->rearmScheduled = false;
	*_queue = false;
	if (gate->closing)
		return 0;

	if (gate->pending != 0 && !gate->dispatchQueued) {
		gate->dispatchQueued = true;
		*_queue = true;
	}

	const uint8 rearm = gate->held & ~(gate->pending | gate->running);
	gate->held &= ~rearm;
	return rearm;
}


#endif	// PL061_EVENT_GATE_H
