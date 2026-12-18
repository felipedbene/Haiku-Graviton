/*
 * Copyright 2009, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Michael Lotz <mmlr@mlotz.ch>
 */
#ifndef REMOTE_HW_INTERFACE_H
#define REMOTE_HW_INTERFACE_H

#include "HWInterface.h"
#include "NetReceiver.h"
#include "RemoteAckEstimator.h"
#include "RemoteWireWriter.h"

#include <AutoDeleter.h>
#include <Locker.h>
#include <ObjectList.h>
#include <Path.h>

class BNetEndpoint;
class StreamingRingBuffer;
class NetSender;
class RemoteDrawingEngine;
class RemoteEventStream;
class RemoteMessage;

struct callback_info;


class RemoteHWInterface : public HWInterface {
public:
									RemoteHWInterface(const char* target);
virtual								~RemoteHWInterface();

virtual	status_t					Initialize();
virtual	status_t					Shutdown();

virtual	DrawingEngine*				CreateDrawingEngine();
virtual	EventStream*				CreateEventStream();

virtual	status_t					SetMode(const display_mode& mode);
virtual	void						GetMode(display_mode* mode);
virtual	status_t					GetPreferredMode(display_mode* mode);

virtual status_t					GetDeviceInfo(accelerant_device_info* info);

virtual status_t					GetModeList(display_mode** _modeList,
										uint32* _count);
virtual status_t					GetPixelClockLimits(display_mode* mode,
										uint32* _low, uint32* _high);
virtual status_t					GetTimingConstraints(
										display_timing_constraints* constraints);
virtual status_t					ProposeMode(display_mode* candidate,
										const display_mode* low,
										const display_mode* high);

virtual sem_id						RetraceSemaphore();
virtual status_t					WaitForRetrace(
										bigtime_t timeout = B_INFINITE_TIMEOUT);

virtual status_t					SetDPMSMode(uint32 state);
virtual uint32						DPMSMode();
virtual uint32						DPMSCapabilities();

virtual status_t			SetBrightness(float);
virtual status_t			GetBrightness(float*);

		// cursor handling
virtual	void						SetCursor(ServerCursor* cursor);
virtual	void						SetCursorVisible(bool visible);
virtual	void						MoveCursorTo(float x, float y);
virtual	void						SetDragBitmap(const ServerBitmap* bitmap,
										const BPoint& offsetFormCursor);

		// frame buffer access
virtual	RenderingBuffer*			FrontBuffer() const;
virtual	RenderingBuffer*			BackBuffer() const;
virtual	bool						IsDoubleBuffered() const;

virtual	status_t					InvalidateRegion(const BRegion& region);
virtual	status_t					Invalidate(const BRect& frame);
virtual	status_t					CopyBackToFront(const BRect& frame);

		// drawing engine interface
		StreamingRingBuffer*		ReceiveBuffer()
										{ return fReceiveBuffer.Get(); }
			// Outbound messages go through the wire writer, not straight into
			// the ring buffer: it owns the negotiated compression state and the
			// guarantee that messages reach the socket in the order they were
			// compressed.
		RemoteWireWriter*			SendBuffer() { return fWireWriter.Get(); }

			// True once a client has attached and announced its display mode.
			// A synchronous drawing call (DrawString, StringWidth, ReadBitmap)
			// must not wait on a client reply when this is false: with no client
			// draining the send buffer there is nothing to answer, and the wait
			// would just burn its whole timeout on every call -- the headless
			// stall (1 s per string, 10 s per screenshot).
			bool						IsConnected() const
											{ return fIsConnected; }

			// The URP/1 capability bits the connected client advertised in
			// RP_HELLO, masked to what this server understands. Zero for a
			// pre-handshake client. The server may only use a feature set here.
			uint32						ClientCapabilities() const
											{ return fClientCapabilities; }

				// Monotonic identity of the current client connection. It is
				// bumped at both ends of every connection, so a thread that
				// framed something against one connection can tell that its
				// work belongs to a connection that is gone -- which is how the
				// event thread knows to drop a half-read message rather than
				// finish reading it out of the next client's stream.
				//
				// It is also what lets a client distinguish "same session, new
				// connection" (SessionId() unchanged, generation higher) from
				// "new session" (SessionId() differs), announced in
				// RP_HELLO_ACK when RP_CAP_RESYNC is negotiated.
				uint32						ConnectionGeneration()
												{ return (uint32)atomic_get(
													&fConnectionGeneration); }

				// Identifies this listener for the life of the app_server
				// process. Nonzero, and unrelated to the session cookie -- this
				// is published to the client and is not a secret.
				uint32						SessionId() const
												{ return fSessionId; }

typedef bool (*CallbackFunction)(void* cookie, RemoteMessage& message);

		status_t					AddCallback(uint32 token,
										CallbackFunction callback,
										void* cookie);
		bool						RemoveCallback(uint32 token);

		// A remote drawing engine outlives individual client connections,
		// so it must register here to be told when a fresh client attaches
		// and its cached, client-side drawing state has to be re-established.
		void						RegisterDrawingEngine(
										RemoteDrawingEngine* engine);
		void						UnregisterDrawingEngine(
										RemoteDrawingEngine* engine);

private:
		callback_info*				_AcquireCallback(uint32 token);
		void						_ReleaseCallback();
static	int							_CallbackCompare(const uint32* key,
										const callback_info* info);

static	int32						_EventThreadEntry(void* data);
		status_t					_EventThread();

static	status_t					_NewConnectionCallback(void *cookie,
										BNetEndpoint &endpoint);
		status_t					_NewConnection(BNetEndpoint &endpoint);

static	void						_ConnectionClosedCallback(void *cookie);
		void						_ConnectionClosed();

		void						_Disconnect();

		void						_ReplayState();
		void						_ReplayFonts();
		void						_ReplaySubpixelPrecise();
		void						_SendGlyphRasterizer();
		void						_SendResyncBarrier();
		bool						_RepairIfOwed();

		void						_EndFrame(RemoteMessage& message);
		void						_CheckResyncOwed();

		status_t					_MintSessionCookie();
		void						_RemoveSessionCookie();

		void						_FillDisplayModeTiming(display_mode &mode);

		const char*					fTarget;
		status_t					fInitStatus;
		bool						fIsConnected;
		uint32						fProtocolVersion;
		uint32						fClientProtocolVersion;
		uint32						fClientCapabilities;

		// Written by the receiver thread at every connection boundary and read
		// by the event and drawing threads, hence int32 and the atomic
		// accessors rather than a plain counter.
		int32						fConnectionGeneration;
		uint32						fSessionId;

		// Frame sequence carried in RP_TIER_END_FRAME. Monotonic for the life of
		// the interface, not per connection: it is an identity a client can quote
		// back (Tier P's RP_FRAME_ACK), and reusing numbers across a reconnect
		// would make two different frames answer to the same name.
		int32						fFrameSequence;

		// What the client's RP_FRAME_ACKs say about the link. Frames are noted
		// as sent from whichever drawing thread composed them and acks arrive on
		// the event thread, so unlike the flow-control queue there is no
		// existing lock that already serialises both sides and this one has its
		// own. Uncontended once per composed frame; the estimator itself does no
		// allocation and no I/O under it.
		//
		// Nothing consumes the estimate yet: the pacer that would act on it
		// belongs to Tier P's encoder. It is measured now because the
		// measurement is what the pacer will be wrong without.
		RemoteAckEstimator			fFrameAck;
		BLocker						fFrameAckLocker;

		// Set when the flow-control queue had to discard content it could not
		// prove would be redrawn. The drawing thread that notices only sets
		// this; the event thread does the repair, because replaying every
		// engine's state from a drawing thread deadlocks them against each
		// other (see _CheckResyncOwed()).
		int32						fRepaintOwed;
		bigtime_t					fLastRepair;

		// #1311: coalesce the collapse-repair while incremental damage is still
		// flowing. fRepaintOwedSince is stamped when a debt is first latched
		// (0->1); fLastFrameActivity is stamped once per composed frame in
		// _CheckResyncOwed(). Both are written by a drawing thread and read by
		// the event thread; a torn bigtime_t read only mis-times one repair by
		// one frame and self-corrects, so they are volatile rather than locked.
		volatile bigtime_t			fRepaintOwedSince;
		volatile bigtime_t			fLastFrameActivity;

		uint32						fConnectionSpeed;
		display_mode				fFallbackMode;
		display_mode				fCurrentMode;
		display_mode				fClientMode;
		uint16						fListenPort;

		// The per-listener secret a connection has to present before it may
		// become the session, and the owner-only file it is published in for
		// the broker and the test instruments to read. Minted before the
		// listening socket exists, so there is never a listener without one,
		// and removed when the listener goes away.
		char						fSessionCookie[kMaxSessionCookieLength];
		size_t						fSessionCookieLength;
		BPath						fSessionCookiePath;

		ObjectDeleter<BNetEndpoint>	fListenEndpoint;
		ObjectDeleter<StreamingRingBuffer>
									fSendBuffer;
		ObjectDeleter<RemoteWireWriter>
									fWireWriter;
		ObjectDeleter<StreamingRingBuffer>
									fReceiveBuffer;

		ObjectDeleter<NetSender>	fSender;
		ObjectDeleter<NetReceiver>	fReceiver;

		thread_id					fEventThread;
		ObjectDeleter<RemoteEventStream>
									fEventStream;

		BLocker						fCallbackLocker;
		BObjectList<callback_info>	fCallbacks;

		// The callback the event thread is running right now, or NULL. Set by
		// the same locked lookup that finds it and cleared under the same lock,
		// so RemoveCallback() can tell when the record -- and the cookie, which
		// is the drawing engine being destroyed -- is still in use, and waits on
		// fCallbackDone for it instead of deleting it underneath the callback.
		callback_info*				fCallbackInFlight;
		int32						fCallbackWaiters;
		sem_id						fCallbackDone;

		BLocker						fEngineListLocker;
		BObjectList<RemoteDrawingEngine>
									fDrawingEngines;
};

#endif // REMOTE_HW_INTERFACE_H
