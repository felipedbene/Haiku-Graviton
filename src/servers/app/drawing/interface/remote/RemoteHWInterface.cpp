/*
 * Copyright 2009, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Michael Lotz <mmlr@mlotz.ch>
 */

#include "RemoteHWInterface.h"
#include "RemoteDrawingEngine.h"
#include "RemoteEventStream.h"
#include "RemoteMessage.h"

#include "NetReceiver.h"
#include "NetSender.h"
#include "StreamingRingBuffer.h"

#include "SystemPalette.h"

#include "FontEngine.h"

#include <Autolock.h>
#include <FindDirectory.h>
#include <InputServerTypes.h>
#include <Messenger.h>
#include <NetEndpoint.h>
#include <Path.h>

#include <netinet/in.h>
#include <netinet/tcp.h>

#include <errno.h>
#include <fcntl.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>


#define TRACE(x...)				/*debug_printf("RemoteHWInterface: " x)*/
#define TRACE_ALWAYS(x...)		debug_printf("RemoteHWInterface: " x)
#define TRACE_ERROR(x...)		debug_printf("RemoteHWInterface: " x)


// The URP/1 capabilities this server implements. A client's advertised feature
// bitmap is masked to this in RP_HELLO, so an unknown or not-yet-implemented bit
// the client offers is simply not negotiated. Not a constant, because wire
// compression is only on offer when this build actually has a compressor:
// RemoteWireWriter::SupportedCapabilities() is empty without the zstd build
// feature, and offering a capability the server cannot honour would leave the
// client waiting for segments that never come.
static uint32
supported_capabilities()
{
	// RP_CAP_RESYNC is unconditional: the resync conversation (session id +
	// generation in RP_HELLO_ACK, the RP_RESYNC barrier) costs nothing to
	// support and needs no build feature, unlike wire compression below. It
	// MUST be advertised here or the mask on the next line strips the bit a
	// resync-capable client offered, and the server then treats every client as
	// legacy: no session identity in the acknowledgement and no barrier ahead
	// of a replay.
	//
	// RP_CAP_FRAME_BOUNDARY is unconditional for the same reason: emitting
	// RP_TIER_END_FRAME is a handful of bytes per composed frame and needs no
	// build feature. Flow control itself is NOT gated on it -- the queue infers
	// the boundary from RP_INVALIDATE_* for a client that did not ask -- so the
	// bit only decides whether the boundary is also stated on the wire.
	//
	// Bit 0 (the retired string-width reply) is deliberately absent: this server
	// never asks a client for text metrics, so advertising the bit would promise
	// a query that is never sent. A client that still offers it simply sees it
	// masked out of the acknowledged intersection.
	//
	// RP_CAP_FONT_IDENTITY is unconditional too: the identity block is read
	// off the ServerFont the record already comes from (FontStyle names, the
	// FreeType face's 'head' table), so there is nothing that could be missing
	// from a build.
	//
	// RP_CAP_SECURE_ATTENTION is unconditional too: honouring it needs only a
	// message to input_server (see the RP_SECURE_ATTENTION case below).
	//
	// RP_CAP_SUBPIXEL_PRECISE is unconditional too: the flag is read off the
	// DrawState every engine is already given, and the message is 11 bytes.
	//
	// RP_CAP_GLYPH_RASTERIZER is unconditional too: the four numbers come from
	// the FreeType this app_server is linked against, which is always there.
	return RP_CAP_RESYNC | RP_CAP_FRAME_BOUNDARY | RP_CAP_SECURE_ATTENTION
		| RP_CAP_FONT_IDENTITY | RP_CAP_SUBPIXEL_PRECISE
		| RP_CAP_GLYPH_RASTERIZER
		| RemoteWireWriter::SupportedCapabilities();
}


// Defined with the other cursor handling, below; used by the event thread.
static bool send_cursor(RemoteMessage& message,
	const ServerCursorReference& cursor);


struct callback_info {
	uint32				token;
	RemoteHWInterface::CallbackFunction	callback;
	void*				cookie;
};


// Where the session cookie is published, shared by convention with
// remote_broker (which reads the same path for the port it proxies to) and with
// the test instruments, which are pointed at it explicitly. The name carries
// the port because a host can serve more than one remote Desktop -- a Desktop
// is keyed on (uid, TARGET_SCREEN) -- and each listener has its own secret; one
// shared file would have the second listener silently invalidate the first's.
static const char* kCookieDirectoryName = "remote_desktop";
static const char* kCookieFilePrefix = "session_cookie.";

// 32 bytes of randomness, published as 64 hex characters, mirroring the shape
// of the broker's token file.
static const size_t kCookieRandomBytes = 32;


/*!	Whether the IPv4 address \a networkOrderAddress (network byte order) is a
	loopback, RFC 1918 private, or link-local address -- the only addresses
	the unauthenticated remote protocol may be bound to. Notably false for
	INADDR_ANY and for every publicly routable address.
*/
static bool
is_loopback_or_private_address(uint32 networkOrderAddress)
{
	uint32 address = ntohl(networkOrderAddress);
	uint8 first = address >> 24;
	uint8 second = (address >> 16) & 0xff;

	if (first == 127)
		return true;
	if (first == 10)
		return true;
	if (first == 172 && second >= 16 && second <= 31)
		return true;
	if (first == 192 && second == 168)
		return true;
	if (first == 169 && second == 254)
		return true;

	return false;
}


RemoteHWInterface::RemoteHWInterface(const char* target)
	:
	HWInterface(),
	fTarget(target),
	fIsConnected(false),
	fProtocolVersion(100),
	fClientProtocolVersion(0),
	fClientCapabilities(0),
	fConnectionGeneration(0),
	fFrameSequence(0),
	fFrameAckLocker("frame ack locker"),
	fRepaintOwed(0),
	fLastRepair(0),
	fRepaintOwedSince(0),
	fLastFrameActivity(0),
	fConnectionSpeed(0),
	fListenPort(10901),
	fSessionCookieLength(0),
	fListenEndpoint(NULL),
	fSendBuffer(NULL),
	fWireWriter(NULL),
	fReceiveBuffer(NULL),
	fSender(NULL),
	fReceiver(NULL),
	fEventThread(-1),
	fEventStream(NULL),
	fCallbackLocker("callback locker"),
	fCallbackInFlight(NULL),
	fCallbackWaiters(0),
	fCallbackDone(-1),
	fEngineListLocker("engine list locker")
{
	memset(fSessionCookie, 0, sizeof(fSessionCookie));

	// Identifies this listener to its clients for the life of the process. Not
	// a secret and not a cookie: it only has to change when the *session*
	// changes, so that a reconnecting client can tell a session that survived
	// from one that was replaced. Derived from the clock and the pid, and forced
	// nonzero so zero stays available on the wire as "unknown".
	fSessionId = (uint32)(system_time() ^ ((bigtime_t)getpid() << 20));
	if (fSessionId == 0)
		fSessionId = 1;

	memset(&fFallbackMode, 0, sizeof(fFallbackMode));
	fFallbackMode.virtual_width = 640;
	fFallbackMode.virtual_height = 480;
	fFallbackMode.space = B_RGB32;
	_FillDisplayModeTiming(fFallbackMode);

	fCurrentMode = fClientMode = fFallbackMode;

	// The target is "<port>", which binds loopback -- the only form anything
	// in the tree uses -- or the deliberately awkward opt-in
	// "unsafe-bind:<IPv4-address>:<port>" for serving a trusted private
	// segment directly.
	//
	// The opt-in is spelled that way on purpose. The remote protocol has no
	// authentication and no encryption of any kind: anything that can reach
	// the port gets full control of the session, including every keystroke.
	// And "private address" is NOT a routability property on a cloud
	// instance -- an EC2 instance's only NIC address is RFC 1918 with a
	// 1:1-NAT public address in front of it, so binding "the private
	// address" there binds the internet-facing interface. There is no
	// address this protocol is safe to bind but loopback; non-loopback
	// access belongs to the TLS-terminating, authenticating remote_broker
	// daemon. The escape hatch exists only for a genuinely isolated segment
	// and must be typed out.
	uint32 bindAddress = htonl(INADDR_LOOPBACK);
	static const char* kUnsafePrefix = "unsafe-bind:";
	const size_t kUnsafePrefixLength = strlen(kUnsafePrefix);

	if (strncmp(fTarget, kUnsafePrefix, kUnsafePrefixLength) == 0) {
		unsigned int a, b, c, d;
		unsigned int scannedPort;
		char extra;
		if (sscanf(fTarget + kUnsafePrefixLength, "%u.%u.%u.%u:%u%c", &a, &b,
				&c, &d, &scannedPort, &extra) != 5
			|| a > 255 || b > 255 || c > 255 || d > 255 || scannedPort == 0
			|| scannedPort > 65535) {
			TRACE_ERROR("malformed target '%s'; expected "
				"unsafe-bind:<a.b.c.d>:<port>\n", fTarget);
			fInitStatus = B_BAD_VALUE;
			return;
		}

		bindAddress = htonl((a << 24) | (b << 16) | (c << 8) | d);
		fListenPort = (uint16)scannedPort;

		// Still never INADDR_ANY or a publicly routable address: those are
		// not "a trusted segment" under any reading.
		if (!is_loopback_or_private_address(bindAddress)) {
			TRACE_ERROR("refusing to bind the unauthenticated remote protocol "
				"to a public or wildcard address\n");
			fInitStatus = B_BAD_VALUE;
			return;
		}

		if (ntohl(bindAddress) >> 24 != 127) {
			TRACE_ALWAYS("WARNING: binding the UNAUTHENTICATED, UNENCRYPTED "
				"remote protocol to %s -- every peer that can reach it owns "
				"this session, including its keystrokes. On a cloud instance "
				"a private NIC address may be reachable from the internet "
				"through 1:1 NAT.\n", fTarget + kUnsafePrefixLength);
		}
	} else {
		char extra;
		if (sscanf(fTarget, "%" B_SCNu16 "%c", &fListenPort, &extra) != 1
			|| fListenPort == 0) {
			TRACE_ERROR("malformed target '%s'; expected a port number or "
				"unsafe-bind:<a.b.c.d>:<port>\n", fTarget);
			fInitStatus = B_BAD_VALUE;
			return;
		}
	}

	fListenEndpoint.SetTo(new(std::nothrow) BNetEndpoint());
	if (!fListenEndpoint.IsSet()) {
		fInitStatus = B_NO_MEMORY;
		return;
	}

	// BNetAddress stores the address as it will appear in sockaddr_in, i.e.
	// in network byte order.
	BNetAddress listenAddress(bindAddress, fListenPort);
	fInitStatus = fListenEndpoint->Bind(listenAddress);
	if (fInitStatus != B_OK)
		return;

	// discardWithoutReader: the only drain of this buffer is the NetSender of
	// the currently connected client, and there may be no client for an
	// unbounded time -- before the first one arrives, and after one dies. A
	// full buffer with no drain used to block whichever thread was drawing,
	// forever; see the comment in _NewConnection().
	//
	// 1 MiB, not 16 KiB: bitmaps cross the wire as raw pixels (RP_DRAW_BITMAP),
	// so a single 256x256 RGBA32 icon is ~256 KiB. With a 16 KiB buffer any
	// draw larger than that stalled the producing app_server thread in
	// StreamingRingBuffer::Write() while the sender drained it 4 KiB at a time
	// -- a per-bitmap hitch proportional to size and link speed. A megabyte
	// covers a burst of icons plus a wallpaper tile against the drain. It is
	// allocated up front (the ring is a fixed malloc, not growable), but 1 MiB
	// per session is negligible next to the stalls it removes.
	fSendBuffer.SetTo(new(std::nothrow) StreamingRingBuffer(1 * 1024 * 1024, true));
	if (!fSendBuffer.IsSet()) {
		fInitStatus = B_NO_MEMORY;
		return;
	}

	fInitStatus = fSendBuffer->InitCheck();
	if (fInitStatus != B_OK)
		return;

	// Every outbound message goes through the wire writer on its way into the
	// send buffer. Until a client negotiates compression it is a passthrough.
	fWireWriter.SetTo(new(std::nothrow) RemoteWireWriter(fSendBuffer.Get()));
	if (!fWireWriter.IsSet()) {
		fInitStatus = B_NO_MEMORY;
		return;
	}

	fReceiveBuffer.SetTo(new(std::nothrow) StreamingRingBuffer(16 * 1024));
	if (!fReceiveBuffer.IsSet()) {
		fInitStatus = B_NO_MEMORY;
		return;
	}

	fInitStatus = fReceiveBuffer->InitCheck();
	if (fInitStatus != B_OK)
		return;

	// Mint the session cookie after Bind() and before the receiver, whose thread
	// is what calls listen(). Both halves of that are deliberate.
	//
	// Before listening, because that is the only arrangement with no window:
	// nothing can be accepted until listen(), so there is never a moment where
	// the port is reachable and the secret it requires does not exist. app_server
	// both creates the listener and checks the cookie, which is what makes
	// "before" a statement about two adjacent lines rather than about two
	// processes starting in the right order.
	//
	// After binding, because minting publishes the cookie under a name derived
	// from the port -- so a second interface that loses the race for that port
	// would otherwise overwrite, and on its way out delete, the cookie file of
	// the listener that holds it. Binding first means we only ever write the
	// file for a port we own.
	//
	// And it fails closed: a cookie that cannot be minted or published leaves
	// this interface uninitialized, so ScreenManager discards it and the port is
	// never opened. Listening while unable to require anything is the
	// local-takeover gap this closes, restored silently.
	fInitStatus = _MintSessionCookie();
	if (fInitStatus != B_OK) {
		TRACE_ERROR("failed to mint the session cookie (%s); the remote "
			"session port will not be opened\n", strerror(fInitStatus));
		return;
	}

	fReceiver.SetTo(new(std::nothrow) NetReceiver(fListenEndpoint.Get(), fReceiveBuffer.Get(),
		_NewConnectionCallback, this, _ConnectionClosedCallback, NULL,
		fSessionCookie, fSessionCookieLength));
	if (!fReceiver.IsSet()) {
		fInitStatus = B_NO_MEMORY;
		return;
	}

	fEventStream.SetTo(new(std::nothrow) RemoteEventStream());
	if (!fEventStream.IsSet()) {
		fInitStatus = B_NO_MEMORY;
		return;
	}

	// Before the event thread, which is the only thing that runs callbacks and
	// so the only thing RemoveCallback() can be waiting for.
	fCallbackDone = create_sem(0, "remote callback done");
	if (fCallbackDone < 0) {
		fInitStatus = fCallbackDone;
		return;
	}

	fEventThread = spawn_thread(_EventThreadEntry, "remote event thread",
		B_NORMAL_PRIORITY, this);
	if (fEventThread < 0) {
		fInitStatus = fEventThread;
		return;
	}

	resume_thread(fEventThread);
}


RemoteHWInterface::~RemoteHWInterface()
{
	//TODO: check order
	fReceiver.Unset();
	fReceiveBuffer.Unset();

	// Before the buffer it writes into.
	fWireWriter.Unset();

	fSendBuffer.Unset();
	fSender.Unset();

	fListenEndpoint.Unset();

	fEventStream.Unset();

	if (fCallbackDone >= 0)
		delete_sem(fCallbackDone);

	// The cookie is only a secret while there is a listener to present it to.
	// Removing the file with the listener keeps a dead secret from lying around
	// suggesting otherwise; it is replaced anyway the next time a listener is
	// created, which is what makes it per-boot rather than persistent.
	_RemoveSessionCookie();
	memset(fSessionCookie, 0, sizeof(fSessionCookie));
	fSessionCookieLength = 0;
}


/*!	Generates this listener's session cookie and publishes it in an owner-only
	file for the broker (and the test instruments) to read.

	Called before the listening socket is created, so the cookie always exists
	before anything can connect. Returns an error -- which leaves the interface
	uninitialized, and therefore the port unopened -- when the cookie cannot be
	generated or published: on a host where the settings directory cannot be
	written, the remote desktop is unavailable rather than unauthenticated.
*/
status_t
RemoteHWInterface::_MintSessionCookie()
{
	BPath directory;
	status_t result = find_directory(B_SYSTEM_SETTINGS_DIRECTORY, &directory);
	if (result != B_OK)
		return result;

	result = directory.Append(kCookieDirectoryName);
	if (result != B_OK)
		return result;

	if (mkdir(directory.Path(), 0755) != 0 && errno != EEXIST)
		return errno;

	char name[64];
	snprintf(name, sizeof(name), "%s%" B_PRIu16, kCookieFilePrefix,
		fListenPort);

	BPath path;
	result = path.SetTo(directory.Path(), name);
	if (result != B_OK)
		return result;

	// Randomness from the kernel, not from a seeded PRNG: this is a secret, and
	// app_server deliberately carries no crypto library of its own.
	uint8 random[kCookieRandomBytes];
	int randomFD = open("/dev/urandom", O_RDONLY);
	if (randomFD < 0)
		return errno;

	size_t randomRead = 0;
	while (randomRead < sizeof(random)) {
		ssize_t bytes = read(randomFD, random + randomRead,
			sizeof(random) - randomRead);
		if (bytes <= 0) {
			if (bytes < 0 && errno == EINTR)
				continue;
			close(randomFD);
			return bytes < 0 ? errno : B_IO_ERROR;
		}

		randomRead += bytes;
	}

	close(randomFD);

	// Hex, so the cookie survives every transport a human or a script might
	// carry it over (a settings file, an SSM command's output, a JSON field).
	for (size_t i = 0; i < sizeof(random); i++) {
		static const char kHex[] = "0123456789abcdef";
		fSessionCookie[2 * i] = kHex[random[i] >> 4];
		fSessionCookie[2 * i + 1] = kHex[random[i] & 0xf];
	}

	fSessionCookieLength = 2 * sizeof(random);
	memset(random, 0, sizeof(random));

	// Written to a temporary file and renamed into place, with the restrictive
	// mode applied at creation. Two reasons, both about a reader that is not
	// this process: a rename is atomic, so the broker either reads the whole
	// previous cookie or the whole new one and never a torn half; and an
	// O_EXCL create at 0600 neither follows a symlink somebody left in the
	// settings directory nor inherits a loose mode from a file that was
	// already there (O_CREAT's mode is ignored when the file exists).
	BPath temporaryPath;
	char temporaryName[64];
	snprintf(temporaryName, sizeof(temporaryName), "%s%" B_PRIu16 ".new",
		kCookieFilePrefix, fListenPort);
	result = temporaryPath.SetTo(directory.Path(), temporaryName);
	if (result != B_OK)
		return result;

	unlink(temporaryPath.Path());
	int fd = open(temporaryPath.Path(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (fd < 0)
		return errno;

	char line[kMaxSessionCookieLength + 2];
	int lineLength = snprintf(line, sizeof(line), "%.*s\n",
		(int)fSessionCookieLength, fSessionCookie);
	bool written = lineLength > 0
		&& write(fd, line, lineLength) == (ssize_t)lineLength;
	memset(line, 0, sizeof(line));
	if (written)
		fsync(fd);
	close(fd);

	if (!written) {
		unlink(temporaryPath.Path());
		return B_IO_ERROR;
	}

	if (rename(temporaryPath.Path(), path.Path()) != 0) {
		result = errno;
		unlink(temporaryPath.Path());
		return result;
	}

	fSessionCookiePath = path;
	TRACE_ALWAYS("session cookie for port %" B_PRIu16 " published in %s\n",
		fListenPort, path.Path());
	return B_OK;
}


void
RemoteHWInterface::_RemoveSessionCookie()
{
	if (fSessionCookiePath.InitCheck() != B_OK)
		return;

	unlink(fSessionCookiePath.Path());
	fSessionCookiePath.Unset();
}


status_t
RemoteHWInterface::Initialize()
{
	return fInitStatus;
}


status_t
RemoteHWInterface::Shutdown()
{
	_Disconnect();
	return B_OK;
}


DrawingEngine*
RemoteHWInterface::CreateDrawingEngine()
{
	return new(std::nothrow) RemoteDrawingEngine(this);
}


EventStream*
RemoteHWInterface::CreateEventStream()
{
	return fEventStream.Get();
}


status_t
RemoteHWInterface::AddCallback(uint32 token, CallbackFunction callback,
	void* cookie)
{
	BAutolock lock(fCallbackLocker);
	int32 index = fCallbacks.BinarySearchIndexByKey(token, &_CallbackCompare);
	if (index >= 0)
		return B_NAME_IN_USE;

	callback_info* info = new(std::nothrow) callback_info;
	if (info == NULL)
		return B_NO_MEMORY;

	info->token = token;
	info->callback = callback;
	info->cookie = cookie;

	fCallbacks.AddItem(info, -index - 1);
	return B_OK;
}


bool
RemoteHWInterface::RemoveCallback(uint32 token)
{
	BAutolock lock(fCallbackLocker);
	int32 index = fCallbacks.BinarySearchIndexByKey(token, &_CallbackCompare);
	if (index < 0)
		return false;

	callback_info* info = fCallbacks.RemoveItemAt(index);

	// Unlisted now, so no later lookup can find it -- but the event thread may
	// already have, and be inside info->callback(info->cookie, ...) without
	// fCallbackLocker. The caller is ~RemoteDrawingEngine, which deletes the
	// semaphore the callback releases and then the engine the cookie points to
	// as soon as this returns, so deleting the record now let a late reply run
	// on freed memory. Since DrawString became fire-and-forget (#548) a reply
	// still in flight when its engine dies is routine (it is the orphan
	// RP_DRAW_STRING_RESULT), so wait for the callback to finish. The wait is
	// as long as one callback: the event thread holds nothing this thread can
	// hold, and a callback blocked reading a body is released by more input or
	// by the connection closing (MakeEmpty() cancels the read). Never on the
	// event thread itself, which would be waiting for itself.
	while (fCallbackInFlight == info && find_thread(NULL) != fEventThread) {
		fCallbackWaiters++;
		lock.Unlock();

		status_t result;
		do {
			result = acquire_sem(fCallbackDone);
		} while (result == B_INTERRUPTED);

		lock.Lock();
		if (result != B_OK) {
			// The semaphore is gone: the interface itself is being torn down
			// under a running callback. Leaking the record is the only safe
			// thing left to do with it.
			return true;
		}
	}

	delete info;
	return true;
}


void
RemoteHWInterface::RegisterDrawingEngine(RemoteDrawingEngine* engine)
{
	BAutolock lock(fEngineListLocker);
	fDrawingEngines.AddItem(engine);
}


void
RemoteHWInterface::UnregisterDrawingEngine(RemoteDrawingEngine* engine)
{
	BAutolock lock(fEngineListLocker);
	fDrawingEngines.RemoveItem(engine);
}


/*!	Finds the callback for \a token and marks it in flight, under the lock
	RemoveCallback() takes. Every non-NULL return must be paired with
	_ReleaseCallback() once the callback has returned; until then the record and
	its cookie stay alive.
*/
callback_info*
RemoteHWInterface::_AcquireCallback(uint32 token)
{
	BAutolock lock(fCallbackLocker);
	callback_info* info = fCallbacks.BinarySearchByKey(token, &_CallbackCompare);
	fCallbackInFlight = info;
	return info;
}


void
RemoteHWInterface::_ReleaseCallback()
{
	BAutolock lock(fCallbackLocker);
	fCallbackInFlight = NULL;

	if (fCallbackWaiters > 0) {
		release_sem_etc(fCallbackDone, fCallbackWaiters, 0);
		fCallbackWaiters = 0;
	}
}


int
RemoteHWInterface::_CallbackCompare(const uint32* key,
	const callback_info* info)
{
	if (info->token == *key)
		return 0;

	if (info->token < *key)
		return -1;

	return 1;
}


// Floor between two repairs of flow-control collapses; see _RepairIfOwed().
static const bigtime_t kMinRepairInterval = 100000;

// #1311: how long the collapse-repair is held off while composed frames keep
// arriving. A repair owed during an active scroll/animation burst is redundant
// -- the ongoing incremental stream is already repainting the moving region --
// so it is deferred until the stream has been quiet for this long, coalescing a
// burst into one full-desktop frame at its tail instead of one every
// kMinRepairInterval. Chosen just above kMinRepairInterval and wider than the
// inter-notch gap of a wheel scroll, so a multi-notch scroll holds a single
// debt to its end.
static const bigtime_t kRepairQuiescence = 120000;

// #1311: hard cap on that hold. If frames never stop (a continuous animation),
// the repair runs anyway once the debt is this old, so out-of-viewport content
// the collapse discarded cannot stay stale indefinitely. The actively-drawn
// region does not depend on this -- the incremental stream keeps repainting it.
static const bigtime_t kMaxRepairDefer = 1000000;


int32
RemoteHWInterface::_EventThreadEntry(void* data)
{
	return ((RemoteHWInterface*)data)->_EventThread();
}


status_t
RemoteHWInterface::_EventThread()
{
	// Read-only: no target. Cast to disambiguate against the wire-writer
	// constructor overload.
	RemoteMessage message(fReceiveBuffer.Get(), (RemoteWireWriter*)NULL);
	while (true) {
		// D3. If the connection changed under us, forget how far into a message
		// we had read. A body read that failed because the client went away left
		// fDataLeft pointing at bytes that will never arrive, and NextMessage()
		// opens by discarding that many -- which, with the ring already emptied
		// at the boundary, means discarding the *next* client's first bytes.
		// Ten of them is the whole of its one and only RP_INIT_CONNECTION.
		//
		// Checked here, at the top of the loop, because this is the one point
		// where no message is half-parsed by the code below: the generation may
		// change at any instant and a reset in the middle of reading a body
		// would lose fields the handler is about to use.
		message.ResetIfGenerationChanged(ConnectionGeneration());

		// #621: a repair owed by a flow-control collapse must not wait for
		// the client's next inbound message. A viewer that is only watching
		// (a page animating, a video, a long scroll settling) sends nothing,
		// so the collapse's discarded content stayed missing -- a frozen
		// screen -- until the user next touched the mouse. Wait for input
		// here first: _CheckResyncOwed() wakes this wait, and a repair held
		// back by the rate limit below is retried when its interval ends.
		// Nothing about the inbound stream changes: no byte is consumed, and
		// a cancel armed by _ConnectionClosed() is left for NextMessage().
		bigtime_t wait = B_INFINITE_TIMEOUT;
		if (atomic_get(&fRepaintOwed) != 0 && fIsConnected) {
			bigtime_t now = system_time();
			wait = fLastRepair + kMinRepairInterval - now;
			// #1311: while composed frames are still arriving, hold the repair
			// until the stream quiesces (bounded by kMaxRepairDefer), and wake
			// no sooner than that hold deadline so this loop does not spin
			// re-deferring at the rate-limit floor. _RepairIfOwed() applies the
			// same test, so an input-driven wake before then defers too.
			bigtime_t deferDeadline = fRepaintOwedSince + kMaxRepairDefer;
			if (now < deferDeadline) {
				bigtime_t holdUntil = min_c(
					fLastFrameActivity + kRepairQuiescence, deferDeadline);
				if (holdUntil - now > wait)
					wait = holdUntil - now;
			}
			if (wait < 0)
				wait = 0;
		}
		status_t waitResult = fReceiveBuffer->WaitForData(wait);
		if (waitResult == B_INTERRUPTED || waitResult == B_TIMED_OUT) {
			_RepairIfOwed();
			continue;
		}

		uint16 code;
		status_t result = message.NextMessage(code);
		if (result != B_OK) {
			// This thread is the only consumer of fReceiveBuffer. If it exits,
			// nothing drains the buffer; the NetReceiver then blocks forever in
			// StreamingRingBuffer::Write() once the 16 KiB fills, which wedges
			// the accept loop -- accepted sockets pile up in CLOSE_WAIT and new
			// clients never get their RP_INIT_CONNECTION acknowledged (see
			// issue #294). So never return here: resynchronise and keep going.
			//
			// B_CANCELED is not a framing error. It is StreamingRingBuffer::
			// MakeEmpty() waking this parked reader when the receive buffer is
			// flushed at a connection boundary (_ConnectionClosed()). The buffer
			// is already empty and our framing must restart -- but we must NOT
			// flush it again here: the receiver may already be writing the next
			// client's one and only RP_INIT_CONNECTION into the ring, and a
			// second MakeEmpty() races that write and discards it, leaving the
			// remote desktop black for every client. Just drop our partial
			// framing and re-block on the next read, which then returns that
			// RP_INIT_CONNECTION.
			//
			// Any other error is a genuine framing desync (a truncated or
			// malformed message); the stream is already unusable, so empty the
			// buffer to realign to the next message boundary before continuing.
			if (result != B_CANCELED) {
				TRACE_ERROR("failed to read message from receiver, resyncing: "
					"%s\n", strerror(result));
				fReceiveBuffer->MakeEmpty();
			}
			message.Reset();
			continue;
		}

		TRACE("got message code %" B_PRIu16 " with %" B_PRIu32 " bytes\n", code,
			message.DataLeft());

		// Also here, after every inbound message, as before: with a client
		// sending input this is the earliest point.
		_RepairIfOwed();

		if (code >= RP_MOUSE_MOVED && code <= RP_MODIFIERS_CHANGED) {
			// an input event, dispatch to the event stream
			if (fEventStream->EventReceived(message))
				continue;
		}

		switch (code) {
			case RP_INIT_CONNECTION:
			{
				RemoteMessage reply(NULL, fWireWriter.Get());
				reply.Start(RP_INIT_CONNECTION);
				status_t result = reply.Flush();
				(void)result;
				TRACE("init connection result: %s\n", strerror(result));
				reply.Start(RP_SET_CURSOR);
				reply.AddCursor(CursorAndDragBitmap().Get());
				result = reply.Flush();
				TRACE("init connection set cursor result: %s\n", strerror(result));
				reply.Start(RP_SET_CURSOR_VISIBLE);
				reply.Add(fCursorVisible);
				result = reply.Flush();
				TRACE("init connection set cursor visible result: %s\n", strerror(result));
				BPoint position = CursorPosition();
				reply.Start(RP_MOVE_CURSOR_TO);
				reply.Add(position.x);
				reply.Add(position.y);
				result = reply.Flush();
				TRACE("init connection set cursor position result: %s\n", strerror(result));
				break;
			}

			case RP_HELLO:
			{
				// URP/1 session handshake. A capability- and version-aware
				// client sends this immediately after connecting, before it
				// draws anything; a legacy client never does and keeps working
				// on the pre-handshake path. The reply advertises only the
				// features this server understands and the client also offered,
				// so neither side ever uses a capability the other lacks.
				uint32 clientVersion = 0;
				uint32 clientCapabilities = 0;
				uint32 maxDecodeWidth = 0, maxDecodeHeight = 0;
				uint32 requestedWidth = 0, requestedHeight = 0;
				message.Read(clientVersion);
				message.Read(clientCapabilities);
				message.Read(maxDecodeWidth);
				message.Read(maxDecodeHeight);
				message.Read(requestedWidth);
				result = message.Read(requestedHeight);
				if (result != B_OK) {
					TRACE_ERROR("failed to read hello\n");
					break;
				}

				// M0 negotiates version and capabilities only; the decode
				// dimensions and requested size are read for forward
				// compatibility but not acted on yet (Tier P / resize land
				// later).
				(void)maxDecodeWidth;
				(void)maxDecodeHeight;
				(void)requestedWidth;
				(void)requestedHeight;

				fClientProtocolVersion = min_c(clientVersion,
					(uint32)RP_PROTOCOL_VERSION);
				fClientCapabilities
					= clientCapabilities & supported_capabilities();

				// Build the compressor before the acknowledgement claims it.
				// SupportedCapabilities() answers "was this compiled in", which
				// is not the same question as "can it be set up right now" --
				// the context and its output buffer are allocations and can
				// fail. Since the client switches its decoder on the strength of
				// this acknowledgement, a bit we cannot honour would desynchronise
				// the stream for the rest of the session with no way back. So
				// decide first and announce second, and drop the bit if the codec
				// did not come up: the session then runs uncompressed, which is
				// exactly what a client that never asked would have got.
				if ((fClientCapabilities & RP_CAP_COMPRESS_ZSTD) != 0
					&& !fWireWriter->PrepareCompression(
						RP_CAP_COMPRESS_ZSTD)) {
					TRACE_ERROR("cannot honour zstd compression, serving the "
						"session uncompressed\n");
					fClientCapabilities &= ~(uint32)RP_CAP_COMPRESS_ZSTD;
				}

				// The flow-control queue keys its frame model on whichever
				// boundary this client will actually see. Set before the
				// acknowledgement, so there is no window in which the server is
				// emitting RP_TIER_END_FRAME while the queue is still treating
				// an invalidate as the close (which would make every frame look
				// unclosed and pin the whole queue).
				fWireWriter->SetFrameBoundariesExplicit(
					(fClientCapabilities & RP_CAP_FRAME_BOUNDARY) != 0);

				RemoteMessage reply(NULL, fWireWriter.Get());
				reply.Start(RP_HELLO_ACK);
				reply.Add(fClientProtocolVersion);
				reply.Add(fClientCapabilities);

				// If wire compression was negotiated it starts at the byte after
				// this acknowledgement, which is why the flush and the switch are
				// one operation: the acknowledgement must reach a client that is
				// still reading plain bytes, and a concurrent drawing op must not be
				// able to land between the two and be read as a segment header.
				// Only reachable if the connection was reset out from under us
				// between the prepare above and here, in which case the
				// acknowledgement was deliberately not written and the session
				// being torn down is the right outcome -- but it must not pass
				// unnoticed.
				// Session identity, appended only for a client that negotiated
				// RP_CAP_RESYNC. Gated rather than always appended because
				// "appending is harmless" is an assumption about every client
				// that exists, and the negotiated bit is a promise from the one
				// in front of us. A client that did not ask gets an
				// acknowledgement byte for byte identical to before.
				if ((fClientCapabilities & RP_CAP_RESYNC) != 0) {
					reply.Add(fSessionId);
					reply.Add(ConnectionGeneration());
				}

				result = reply.FlushAndEnableCompression(
					fClientCapabilities & RP_CAP_COMPRESS_ZSTD);
				if (result != B_OK) {
					TRACE_ERROR("failed to acknowledge hello: %s\n",
						strerror(result));
					break;
				}

				// Say what rasterises the glyphs before any font is re-stated
				// below, so the client knows it before it draws a string.
				if ((fClientCapabilities & RP_CAP_GLYPH_RASTERIZER) != 0)
					_SendGlyphRasterizer();

				// The state replay at accept (_NewConnection) ran before this
				// RP_HELLO was read, so every RP_SET_FONT in it went out with
				// no capabilities and therefore no identity block -- and
				// SetFont() dedups, so a repaint would never send them again.
				// Re-state the fonts now that the bit is agreed.
				if ((fClientCapabilities & RP_CAP_FONT_IDENTITY) != 0)
					_ReplayFonts();

				// The same replay went out with no capabilities for the
				// B_SUBPIXEL_PRECISE flags too, and therefore without
				// RP_SET_SUBPIXEL_PRECISE -- and the setter
				// dedups, so an unchanged flag would never be sent at all. A
				// precise view would then draw as a plain one until it next
				// toggled. State the flags now that the bit is agreed.
				if ((fClientCapabilities & RP_CAP_SUBPIXEL_PRECISE) != 0)
					_ReplaySubpixelPrecise();
				break;
			}

			case RP_RESYNC:
			{
				// The client says it cannot draw correctly and wants the server
				// to say everything again. The server cannot see every way a
				// client loses its place, so this is the recovery that does not
				// depend on the server noticing.
				uint32 clientGeneration = 0;
				if (message.Read(clientGeneration) != B_OK) {
					TRACE_ERROR("failed to read resync request\n");
					break;
				}

				if ((fClientCapabilities & RP_CAP_RESYNC) == 0) {
					// It cannot have negotiated the reply, so answering would
					// put an opcode on the wire it has no handler for. Replay
					// anyway -- that is all existing opcodes and can only help
					// -- but say nothing new.
					TRACE_ERROR("resync from a client that did not negotiate "
						"RP_CAP_RESYNC; replaying without the barrier\n");
					_ReplayState();
					break;
				}

				TRACE_ALWAYS("resync requested (client at generation %" B_PRIu32
					", server at %" B_PRIu32 ")\n", clientGeneration,
					ConnectionGeneration());

				// Barrier first, replay second. The barrier is what makes the
				// replay interpretable: it tells the client which generation
				// the bytes behind it belong to, so a client that has been
				// caching content across connections knows what to throw away.
				_SendResyncBarrier();
				_ReplayState();

				// And make a full repaint follow. Replaying state re-establishes
				// how to draw, not what was drawn; without this the client holds
				// a correct state and an empty screen until something happens to
				// invalidate it.
				RemoteMessage reply(NULL, fWireWriter.Get());
				if (send_cursor(reply, CursorAndDragBitmap()))
					reply.Flush();
				reply.Start(RP_SET_CURSOR_VISIBLE);
				reply.Add(fCursorVisible);
				reply.Flush();

				_NotifyScreenChanged();
				break;
			}

			case RP_FRAME_ACK:
			{
				// The client's answer to one RP_TIER_END_FRAME. Read in full or
				// not at all: a short read leaves the fields that did arrive
				// paired with uninitialised ones, and a bogus held_ms is worse
				// than a missing ack.
				uint32 frameId = 0;
				uint16 decodeMillis = 0;
				uint8 queueDepth = 0;
				uint16 heldMillis = 0;
				message.Read(frameId);
				message.Read(decodeMillis);
				message.Read(queueDepth);
				result = message.Read(heldMillis);
				if (result != B_OK) {
					TRACE_ERROR("failed to read frame ack\n");
					break;
				}

				// Only a client that negotiated frame boundaries was ever told
				// a frame_seq, so an ack from one that did not is answering a
				// question nobody asked it. Dropped rather than fed in: the
				// estimator would reject the unknown id anyway, and counting
				// it as the client's fault reads better in the statistics than
				// as the link's.
				if ((fClientCapabilities & RP_CAP_FRAME_BOUNDARY) == 0) {
					TRACE_ERROR("frame ack from a client that did not "
						"negotiate RP_CAP_FRAME_BOUNDARY\n");
					break;
				}

				BAutolock lock(fFrameAckLocker);
				fFrameAck.NoteAck(frameId, decodeMillis, queueDepth,
					heldMillis, system_time());

				// Off by default like every TRACE here, and the only way to see
				// the estimate at all until Tier P's pacer consumes it: the
				// correction this whole path exists for is invisible in the
				// bytes on the wire.
				TRACE("frame ack %" B_PRIu32 ": link %" B_PRIdBIGTIME " us "
					"(held %" B_PRIu16 " ms, decode %" B_PRIu16 " ms, depth %"
					B_PRIu8 "), %" B_PRIu32 " outstanding\n", frameId,
					fFrameAck.RoundTripTime(), heldMillis, decodeMillis,
					queueDepth, fFrameAck.OutstandingFrames());
				break;
			}

			case RP_SECURE_ATTENTION:
			{
				// Remote Ctrl+Alt+Del. Team Monitor belongs to input_server's
				// keyboard add-on, which raises it from its own driver thread
				// and nowhere else, so ask input_server to have that add-on do
				// it (AddOnManager::_HandleSecureAttention()). Not delivered as
				// key events: see RP_SECURE_ATTENTION in RemoteProtocol.h.
				if ((fClientCapabilities & RP_CAP_SECURE_ATTENTION) == 0) {
					// A client that sends what it did not negotiate is
					// confused about what this server is; say so rather than
					// act on a guess.
					TRACE_ERROR("secure attention from a client that did not "
						"negotiate RP_CAP_SECURE_ATTENTION; ignored\n");
					break;
				}

				// A notification with no reply handler, and bounded: this is
				// the thread that reads the client, so it must not wait on an
				// input_server that is busy or gone. The messenger is resolved
				// per request rather than cached, so an input_server that was
				// restarted since the last request is still found.
				BMessenger inputServer("application/x-vnd.Be-input_server");
				BMessage request(IS_SECURE_ATTENTION);
				status_t sent = inputServer.SendMessage(&request,
					(BHandler*)NULL, 500000);
				if (sent != B_OK) {
					TRACE_ERROR("secure attention: cannot reach input_server: "
						"%s\n", strerror(sent));
				} else
					TRACE_ALWAYS("secure attention: Team Monitor requested\n");
				break;
			}

			case RP_UPDATE_DISPLAY_MODE:
			{
				int32 width, height;
				message.Read(width);
				result = message.Read(height);
				if (result != B_OK) {
					TRACE_ERROR("failed to read display mode\n");
					break;
				}

				fIsConnected = true;
				fClientMode.virtual_width = width;
				fClientMode.virtual_height = height;
				_FillDisplayModeTiming(fClientMode);
				_NotifyScreenChanged();
				break;
			}

			case RP_GET_SYSTEM_PALETTE:
			{
				RemoteMessage reply(NULL, fWireWriter.Get());
				reply.Start(RP_GET_SYSTEM_PALETTE_RESULT);

				const color_map *map = SystemColorMap();
				uint32 count = (uint32)B_COUNT_OF(map->color_list);

				reply.Add(count);
				for (size_t i = 0; i < count; i++) {
					const rgb_color &color = map->color_list[i];
					reply.Add(color.red);
					reply.Add(color.green);
					reply.Add(color.blue);
					reply.Add(color.alpha);
				}

				break;
			}

			default:
			{
				uint32 token;
				if (message.Read(token) == B_OK) {
					// Held in flight across the call: see RemoveCallback().
					callback_info* info = _AcquireCallback(token);
					if (info != NULL) {
						bool handled = info->callback(info->cookie, message);
						_ReleaseCallback();
						if (handled)
							break;
					}
				}

				// Solicited, not unhandled. RP_DRAW_STRING and
				// RP_DRAW_STRING_WITH_OFFSETS still ask for this reply
				// (RemoteDrawingEngine::DrawString), but since they became
				// fire-and-forget (#548) nothing waits for it, so the engine can
				// be deleted -- removing its callback in ~RemoteDrawingEngine --
				// while the reply is still in flight. An orphan carries nothing
				// the server uses and NextMessage() skips its unread body, so
				// drop it quietly and keep the log for events that really have
				// no handler. Not gated on any capability: the reply is answered
				// by every client, and bit 0 (the retired string-width reply)
				// never governed it.
				if (code == RP_DRAW_STRING_RESULT)
					break;

				TRACE_ERROR("unhandled remote event code %u\n", code);
				break;
			}
		}
	}
}


status_t
RemoteHWInterface::_NewConnectionCallback(void *cookie, BNetEndpoint &endpoint)
{
	return ((RemoteHWInterface *)cookie)->_NewConnection(endpoint);
}


status_t
RemoteHWInterface::_NewConnection(BNetEndpoint &endpoint)
{
	// Order matters. Destroying the old sender un-registers it as the reader of
	// fSendBuffer, so between here and the new NetSender below the buffer
	// discards rather than blocks. That window is what used to be permanent
	// whenever no client had connected yet: the send buffer is 16 KiB, nothing
	// drained it, and the first application to draw more than that -- Deskbar,
	// whose tray icons cross the wire as raw bitmaps -- blocked in
	// StreamingRingBuffer::Write() inside its app_server ServerWindow thread.
	// Its client-side window thread then blocked on the reply while holding the
	// window lock, its own looper port filled to capacity, and the application
	// stayed alive in `ps` having drawn nothing at all for the rest of the boot.
	fSender.Unset();

	// Empties the send buffer and puts the stream back to plain for this client
	// to renegotiate. Both happen under the wire writer's lock, so a drawing
	// thread cannot be left half way through a message when the stream restarts.
	// Safe to take that lock here because the sender is already gone: with no
	// reader registered the send buffer discards instead of blocking, so nobody
	// can be holding the lock across an unbounded wait.
	fWireWriter->Reset();

	// A fresh client has not yet sent its RP_HELLO, so it has no negotiated
	// capabilities until it does. Clear any left from a previous connection so
	// the server does not act on a feature this client never advertised.
	fClientProtocolVersion = 0;
	fClientCapabilities = 0;

	// Nor the frames the previous client never acknowledged, or its link's
	// round-trip time: this client has acked nothing, and the departed link is
	// no evidence about this one. _ConnectionClosed() already did this at the
	// other end of the disconnect, and does it early enough to matter; repeating
	// it here is for the same reason the capabilities above are cleared twice,
	// so that a connection accepted without that callback having run cannot
	// start out owing the previous client's debt.
	{
		BAutolock lock(fFrameAckLocker);
		fFrameAck.Reset();
	}

	// A new connection is a new generation. Published before the sender exists,
	// so nothing can be written for this client until the event thread can
	// already see that its predecessor is gone.
	//
	// Deliberately do NOT flush fReceiveBuffer here. A departed client's partial
	// message is already dropped at disconnect by _ConnectionClosed(), which runs
	// before the next client is accepted, so the receive stream is clean by the
	// time we get here. Flushing again at this point would race the receiver
	// thread writing this new client's RP_INIT_CONNECTION into the ring: the
	// flush cancels the parked event-thread read (B_CANCELED) and empties the
	// buffer out from under that write, discarding the one message every client
	// sends to bring up its display -- a black screen for every connection.
	// Keep the receive-side flush confined to the disconnect path.
	//
	// What D3 actually needed was never the second flush: the bytes were already
	// gone, it was the event thread's *count* of the bytes still owing that
	// carried across. The generation bumped here is what retires that count --
	// see RemoteMessage::ResetIfGenerationChanged().
	atomic_add(&fConnectionGeneration, 1);

	BNetEndpoint *sendEndpoint = new(std::nothrow) BNetEndpoint(endpoint);
	if (sendEndpoint == NULL)
		return B_NO_MEMORY;

	// Disable Nagle on the connection. The protocol is a stream of small
	// commands, several of which (DrawString, StringWidth, ReadBitmap) block the
	// drawing thread waiting for a client reply. With Nagle enabled each small
	// write is held back to coalesce and then collides with the peer's delayed
	// ACK, adding tens to ~200 ms to every one of those round-trips and to the
	// flush of every bitmap. TCP_NODELAY is a per-socket option and this send
	// endpoint shares the accepted connection with the receiver, so setting it
	// here also covers the inbound input and result replies. Best effort: a
	// failure here only leaves the previous (laggier) behaviour.
	int noDelay = 1;
	sendEndpoint->SetOption(TCP_NODELAY, IPPROTO_TCP, &noDelay, sizeof(noDelay));

	fSender.SetTo(new(std::nothrow) NetSender(sendEndpoint, fSendBuffer.Get()));
	if (!fSender.IsSet()) {
		delete sendEndpoint;
		return B_NO_MEMORY;
	}

	// The drawing engines have persisted across the disconnect, but the new
	// client has none of the per-token drawing state they had already sent to
	// the previous one, and each engine still believes that state is current.
	// Re-establish it now that the new sender is draining the buffer, so these
	// messages reach the client rather than being discarded.
	//
	// Note this uses no capability and no new opcode: the replay is RP_CREATE_STATE
	// and the ordinary RP_SET_* ops, so the reconnect repair applies to every
	// client, including one that has never heard of URP/1.
	// Reset() above already dropped anything the flow-control queue was holding
	// and the resync it may have owed; the repaint that would have paid it is
	// unnecessary too, because this client is about to ask for the whole screen.
	atomic_and(&fRepaintOwed, 0);

	_ReplayState();

	return B_OK;
}


/*!	Re-states every live drawing engine's shadow drawing state to the client,
	unconditionally.

	D4, and the reason a symptom fix was not enough. Each setter on
	RemoteDrawingEngine compares against the shadow and returns early when they
	match, which is right within a connection and exactly wrong across one: the
	shadow records what the *previous* client was told, so after a reconnect the
	server is certain the client already has state that client has never seen.
	Nothing retries, because nothing believes anything is missing.

	The previous repair reset the shadow to the client's defaults and waited for
	a repaint to re-send it. That is lazy invalidation, and it is correct only if
	three things hold: a full repaint really does follow, the client's defaults
	really do match the ones assumed here, and every guarded field really is in
	the list of fields reset. Each is an assumption a future edit can break
	silently -- add a fourth guarded setter and forget the reset list and the
	black screen comes back, with nothing to fail until somebody reconnects.

	An eager, unconditional replay removes all three assumptions: after it, what
	the client has is what the server says it has, whether or not a repaint
	follows, whatever the client's idea of a default is, for exactly the fields
	the engine actually tracks.
*/
void
RemoteHWInterface::_ReplayState()
{
	BAutolock lock(fEngineListLocker);
	for (int32 i = 0; i < fDrawingEngines.CountItems(); i++)
		fDrawingEngines.ItemAt(i)->ReplayState();
}


/*!	Re-states every live drawing engine's font, and nothing else. See the
	RP_HELLO handler for why.
*/
void
RemoteHWInterface::_ReplayFonts()
{
	BAutolock lock(fEngineListLocker);
	for (int32 i = 0; i < fDrawingEngines.CountItems(); i++)
		fDrawingEngines.ItemAt(i)->ReplayFont();
}


/*!	Re-states every live drawing engine's B_SUBPIXEL_PRECISE flag, and nothing
	else. See the RP_HELLO handler for why.
*/
void
RemoteHWInterface::_ReplaySubpixelPrecise()
{
	BAutolock lock(fEngineListLocker);
	for (int32 i = 0; i < fDrawingEngines.CountItems(); i++)
		fDrawingEngines.ItemAt(i)->ReplaySubpixelPrecise();
}


/*!	Tells a client that negotiated RP_CAP_GLYPH_RASTERIZER which FreeType, built
	how, rasterises this server's glyphs. See RemoteProtocol.h.
*/
void
RemoteHWInterface::_SendGlyphRasterizer()
{
	uint32 version = 0;
	uint32 flags = 0;
	uint32 interpreter = 0;
	if (!FontEngine::GetRasterizerIdentity(&version, &flags, &interpreter)) {
		// Nothing true to say. Silence leaves the client on its assumption
		// about the canonical image, which a made-up answer would not.
		TRACE_ERROR("cannot read the FreeType identity; RP_GLYPH_RASTERIZER "
			"not sent\n");
		return;
	}

	RemoteMessage message(NULL, fWireWriter.Get());
	message.Start(RP_GLYPH_RASTERIZER);
	message.Add((uint32)1);
		// engine: FreeType
	message.Add(version);
	message.Add(flags);
	message.Add(interpreter);
	message.Flush();
}


/*!	Tells a resync-capable client which generation the bytes after this message
	belong to. A barrier, not a request: the replay follows it immediately.
*/
void
RemoteHWInterface::_SendResyncBarrier()
{
	RemoteMessage message(NULL, fWireWriter.Get());
	message.Start(RP_RESYNC);
	message.Add(ConnectionGeneration());
	message.Flush();
}


void
RemoteHWInterface::_ConnectionClosedCallback(void *cookie)
{
	((RemoteHWInterface *)cookie)->_ConnectionClosed();
}


void
RemoteHWInterface::_ConnectionClosed()
{
	// Called from the receiver thread the moment a client's connection ends.
	// The receiver has already closed its accepted socket; drop the sender that
	// holds a dup of the same connection so the socket can leave CLOSE_WAIT
	// instead of lingering until the next client happens to connect. Give up
	// both ring buffers too: with no client there is nothing to send, and any
	// half-received inbound message must not carry into the next connection.
	fIsConnected = false;

	// The next client re-negotiates from scratch; do not carry a departed
	// client's capabilities into a connection that never sent an RP_HELLO.
	fClientProtocolVersion = 0;
	fClientCapabilities = 0;

	// And nor the frames it never acknowledged, or its link's round-trip time.
	// This end of the connection is where it matters: it runs before the next
	// client is accepted, and with the capabilities cleared above no frame
	// boundary -- so no frame in flight -- can be recorded in between.
	// _NewConnection() repeats it anyway, for a path that reaches an accept
	// without this callback having run.
	{
		BAutolock lock(fFrameAckLocker);

		// One line at each disconnect, like the wire writer's summary and for
		// the same reason: until Tier P's pacer consumes the estimate, these
		// counters are the only evidence that the client and this end disagree
		// about what was sent, and a counter nothing ever prints is a counter
		// nobody can act on. The link figures are this connection's, because
		// the next line resets them; the five counts are for the life of the
		// interface by design, so read them as running totals.
		uint64 sent, accepted, unknown, implausible, forgotten;
		fFrameAck.GetStatistics(sent, accepted, unknown, implausible,
			forgotten);
		if (sent > 0 || accepted > 0 || unknown > 0) {
			TRACE_ALWAYS("frame acks at disconnect: link %" B_PRIdBIGTIME
				" us (min %" B_PRIdBIGTIME " us), %" B_PRIu32 " outstanding; "
				"totals sent %" B_PRIu64 " accepted %" B_PRIu64 " unknown %"
				B_PRIu64 " implausible %" B_PRIu64 " forgotten %" B_PRIu64
				"\n", fFrameAck.RoundTripTime(),
				fFrameAck.MinimumRoundTripTime(),
				fFrameAck.OutstandingFrames(), sent, accepted, unknown,
				implausible, forgotten);
		}

		fFrameAck.Reset();
	}

	fSender.Unset();

	fWireWriter->Reset();

	// Retire this connection's generation before emptying the ring, so that any
	// reader woken by the cancel MakeEmpty() arms already sees the new value and
	// drops its half-read message instead of finishing it out of whatever
	// arrives next. Bumped at both ends of a connection on purpose: it is an
	// opaque monotonic counter, and being early is free while being late is the
	// bug.
	atomic_add(&fConnectionGeneration, 1);

	fReceiveBuffer->MakeEmpty();
}


void
RemoteHWInterface::_Disconnect()
{
	if (fIsConnected) {
		RemoteMessage message(NULL, fWireWriter.Get());
		message.Start(RP_CLOSE_CONNECTION);
		message.Flush();
		fIsConnected = false;
	}

	if (fListenEndpoint.IsSet())
		fListenEndpoint->Close();
}


status_t
RemoteHWInterface::SetMode(const display_mode& mode)
{
	TRACE("set mode: %" B_PRIu16 " %" B_PRIu16 "\n", mode.virtual_width,
		mode.virtual_height);
	fCurrentMode = mode;
	return B_OK;
}


void
RemoteHWInterface::GetMode(display_mode* mode)
{
	if (mode == NULL || !ReadLock())
		return;

	*mode = fCurrentMode;
	ReadUnlock();

	TRACE("get mode: %" B_PRIu16 " %" B_PRIu16 "\n", mode->virtual_width,
		mode->virtual_height);
}


status_t
RemoteHWInterface::GetPreferredMode(display_mode* mode)
{
	*mode = fClientMode;
	return B_OK;
}


status_t
RemoteHWInterface::GetDeviceInfo(accelerant_device_info* info)
{
	if (!ReadLock())
		return B_ERROR;

	info->version = fProtocolVersion;
	info->dac_speed = fConnectionSpeed;
	info->memory = 33554432; // 32MB
	strlcpy(info->name, "Haiku, Inc. RemoteHWInterface", sizeof(info->name));
	strlcpy(info->chipset, "Haiku, Inc. Chipset", sizeof(info->chipset));
	strlcpy(info->serial_no, fTarget, sizeof(info->serial_no));

	ReadUnlock();
	return B_OK;
}


status_t
RemoteHWInterface::GetModeList(display_mode** _modes, uint32* _count)
{
	AutoReadLocker _(this);

	display_mode* modes = new(std::nothrow) display_mode[2];
	if (modes == NULL)
		return B_NO_MEMORY;

	modes[0] = fFallbackMode;
	modes[1] = fClientMode;
	*_modes = modes;
	*_count = 2;

	return B_OK;
}


status_t
RemoteHWInterface::GetPixelClockLimits(display_mode* mode, uint32* low,
	uint32* high)
{
	TRACE("get pixel clock limits unsupported\n");
	return B_UNSUPPORTED;
}


status_t
RemoteHWInterface::GetTimingConstraints(display_timing_constraints* constraints)
{
	TRACE("get timing constraints unsupported\n");
	return B_UNSUPPORTED;
}


status_t
RemoteHWInterface::ProposeMode(display_mode* candidate, const display_mode* low,
	const display_mode* high)
{
	TRACE("propose mode: %" B_PRIu16 " %" B_PRIu16 "\n",
		candidate->virtual_width, candidate->virtual_height);
	return B_OK;
}


status_t
RemoteHWInterface::SetDPMSMode(uint32 state)
{
	return B_UNSUPPORTED;
}


uint32
RemoteHWInterface::DPMSMode()
{
	return B_UNSUPPORTED;
}


uint32
RemoteHWInterface::DPMSCapabilities()
{
	return 0;
}


status_t
RemoteHWInterface::SetBrightness(float)
{
	return B_UNSUPPORTED;
}


status_t
RemoteHWInterface::GetBrightness(float*)
{
	return B_UNSUPPORTED;
}


sem_id
RemoteHWInterface::RetraceSemaphore()
{
	return -1;
}


status_t
RemoteHWInterface::WaitForRetrace(bigtime_t timeout)
{
	return B_UNSUPPORTED;
}


// AddCursor() takes a `const ServerCursor&`, so passing the reference's raw
// pointer dereferences it. CursorAndDragBitmap() is nullable by design and in
// three ways: fCursorAndDragBitmap starts NULL, the accessor returns
// ServerCursorReference(NULL) when it cannot take fFloatingOverlaysLock, and
// _UpdateCursorAndDragBitmap() leaves it NULL if its allocation fails. The rest
// of HWInterface treats it as nullable -- _CursorFrame() guards it explicitly --
// so these two call sites were the ones that did not.
//
// There is nothing useful to send without a cursor, so say nothing: emitting a
// half-built RP_SET_CURSOR would leave the client decoding a cursor that is not
// there, which is worse than the state being momentarily unreported. The next
// real cursor change sends a complete message.
static bool
send_cursor(RemoteMessage& message, const ServerCursorReference& cursor)
{
	if (cursor.Get() == NULL)
		return false;

	message.Start(RP_SET_CURSOR);
	message.AddCursor(*cursor.Get());
	return true;
}


void
RemoteHWInterface::SetCursor(ServerCursor* cursor)
{
	HWInterface::SetCursor(cursor);
	RemoteMessage message(NULL, fWireWriter.Get());
	send_cursor(message, CursorAndDragBitmap());
}


void
RemoteHWInterface::SetCursorVisible(bool visible)
{
	HWInterface::SetCursorVisible(visible);
	RemoteMessage message(NULL, fWireWriter.Get());
	message.Start(RP_SET_CURSOR_VISIBLE);
	message.Add(visible);
}


void
RemoteHWInterface::MoveCursorTo(float x, float y)
{
	HWInterface::MoveCursorTo(x, y);
	RemoteMessage message(NULL, fWireWriter.Get());
	message.Start(RP_MOVE_CURSOR_TO);
	message.Add(x);
	message.Add(y);
}


void
RemoteHWInterface::SetDragBitmap(const ServerBitmap* bitmap,
	const BPoint& offsetFromCursor)
{
	HWInterface::SetDragBitmap(bitmap, offsetFromCursor);
	RemoteMessage message(NULL, fWireWriter.Get());
	// Clearing a drag bitmap passes NULL here, which is the likeliest way to
	// reach the nullable accessor -- see send_cursor().
	send_cursor(message, CursorAndDragBitmap());
}


RenderingBuffer*
RemoteHWInterface::FrontBuffer() const
{
	return NULL;
}


RenderingBuffer*
RemoteHWInterface::BackBuffer() const
{
	return NULL;
}


bool
RemoteHWInterface::IsDoubleBuffered() const
{
	return false;
}


/*!	The end of a composed frame, and the only place the server has one.

	app_server has no "composition finished" event; what it has is this call,
	which every DrawTransaction makes on its way out (and Window::EndUpdate makes
	for a whole update session). It is the instant the client is told to copy
	back to front, so it is by construction the instant at which everything
	needed to make the display correct has been emitted -- which is exactly what
	a frame boundary has to mean. RP_TIER_END_FRAME is that instant, stated.

	The damage region is deliberately NOT repeated in RP_TIER_END_FRAME: it is in
	the message immediately in front of it, from the same thread, and duplicating
	it would put a second copy of the only expensive field on the wire for
	nothing.
*/
status_t
RemoteHWInterface::InvalidateRegion(const BRegion& region)
{
	{
		RemoteMessage message(NULL, fWireWriter.Get());
		message.Start(RP_INVALIDATE_REGION);
		message.AddRegion(region);
		_EndFrame(message);
	}

	_CheckResyncOwed();
	return B_OK;
}


status_t
RemoteHWInterface::Invalidate(const BRect& frame)
{
	{
		RemoteMessage message(NULL, fWireWriter.Get());
		message.Start(RP_INVALIDATE_RECT);
		message.Add(frame);
		_EndFrame(message);
	}

	_CheckResyncOwed();
	return B_OK;
}


/*!	Appends RP_TIER_END_FRAME to \a message, for a client that asked for it.

	Start() flushes whatever was being composed, so the invalidate leaves first
	and the boundary follows it in the same thread's stream -- which is what the
	flow-control queue's frame model depends on.

	This is also where a frame enters the ack estimator's count of frames in
	flight, and the only place it can be: the count has to be of frames the
	client was actually given the chance to acknowledge, so it is taken at the
	instant a boundary is written for a client that negotiated them, not from the
	frame sequence (which advances for every composed frame, including those
	composed with nobody attached).

	The timestamp is taken here, when the boundary is written, so the sample
	includes however long the bytes then sat in the flow queue and the send ring.
	That is deliberate: it is delay the client really waits through, and
	excluding it would mean timestamping bytes in the sender thread. The lock is
	taken after the message calls, never around them -- Start() flushes the
	message in front of this one and a flush can block on the ring, which is not
	something to hold a lock the event thread wants across.
*/
void
RemoteHWInterface::_EndFrame(RemoteMessage& message)
{
	if ((fClientCapabilities & RP_CAP_FRAME_BOUNDARY) == 0)
		return;

	uint32 frameId = (uint32)atomic_add(&fFrameSequence, 1);
	message.Start(RP_TIER_END_FRAME);
	message.Add(frameId);

	BAutolock lock(fFrameAckLocker);
	fFrameAck.NoteFrameSent(frameId, system_time());
}


/*!	Pays a repaint owed by a flow-control collapse. Event thread only: this is
	the thread that can safely ask for one, because re-dirtying the desktop goes
	through the screen-changed listeners, which want locks a drawing thread is
	already holding when it discovers the debt (see _CheckResyncOwed()).

	At most one per kMinRepairInterval. A repair is a full repaint, on the link
	that just overflowed; on a link slower than the screen's compressed rate
	that repaint can collapse the queue again, and without a floor the two would
	alternate at link speed with nothing else getting through. A repair held
	back keeps fRepaintOwed set and is retried by the event thread's timed wait.
	Returns whether it repaired.
*/
bool
RemoteHWInterface::_RepairIfOwed()
{
	if (atomic_get(&fRepaintOwed) == 0 || !fIsConnected)
		return false;
	bigtime_t now = system_time();
	if (now - fLastRepair < kMinRepairInterval)
		return false;

	// #1311: coalesce. While composed frames are still arriving, a full-desktop
	// repair is redundant with the incremental stream already repainting the
	// moving region, so hold the debt (it stays latched) until the stream has
	// been quiet for kRepairQuiescence -- unless it has been owed longer than
	// kMaxRepairDefer, which forces the repair so discarded out-of-viewport
	// content cannot stay stale. Connect/resync full frames do not come through
	// here (RP_HELLO / RP_RESYNC / RP_UPDATE_DISPLAY_MODE call
	// _NotifyScreenChanged() directly), so a client that joins mid-scroll still
	// gets its full frame at once.
	if (now - fLastFrameActivity < kRepairQuiescence
		&& now - fRepaintOwedSince < kMaxRepairDefer) {
		return false;
	}

	if (atomic_and(&fRepaintOwed, 0) == 0)
		return false;

	fLastRepair = now;
	TRACE_ERROR("repairing after a flow-control collapse\n");

	// The same three steps, in the same order, as the client-requested
	// RP_RESYNC: the barrier says which generation the bytes behind it belong
	// to, the replay restores how to draw, and the screen-changed notification
	// is what restores *what* was drawn. Only the last one needs this thread,
	// but splitting them across threads would put the replay ahead of its own
	// barrier.
	if ((fClientCapabilities & RP_CAP_RESYNC) != 0)
		_SendResyncBarrier();

	_ReplayState();
	_NotifyScreenChanged();
	return true;
}


/*!	Records that the flow-control policy had to discard content it could not
	prove would be redrawn, so that the event thread repairs it.

	Latching only, and that restriction is load-bearing -- it was found on
	hardware, not reasoned about. The first version of this did the repair here:
	RP_RESYNC barrier, then _ReplayState(). This runs on a drawing thread, inside
	a DrawTransaction destructor, with that engine's exclusive lock already held;
	_ReplayState() then walks *every* registered engine and takes each one's
	exclusive lock in turn. Two drawing threads doing that concurrently take the
	same two locks in opposite orders. The result on a real desktop was not a
	dropped frame, it was app_server's drawing threads deadlocked: the collapse
	was logged exactly once and the connected client then received zero messages
	for 180 s.

	So the repair belongs on the event thread, which is where the
	client-requested RP_RESYNC path already does the identical three steps and is
	the only thread that may safely re-dirty the desktop. The cost is that the
	repair waits for the event thread's next inbound message; see the flow-control
	document for what that does and does not guarantee.
*/
void
RemoteHWInterface::_CheckResyncOwed()
{
	// #1311: this runs once per composed frame (both Invalidate paths end with
	// it), so it is where "a frame just went out" is recorded. _RepairIfOwed()
	// reads it to hold a collapse-repair off until the stream quiesces.
	bigtime_t now = system_time();
	fLastFrameActivity = now;

	if (!fWireWriter->TakeResyncOwed())
		return;

	TRACE_ERROR("flow control had to discard; a resync is owed\n");
	// Stamp the start of the debt only on the 0->1 transition, so a burst that
	// collapses repeatedly keeps one deadline (kMaxRepairDefer) from its first
	// discard rather than resetting the cap on every collapse (#1311).
	if (atomic_or(&fRepaintOwed, 1) == 0)
		fRepaintOwedSince = now;

	// Wake the event thread so the repair does not wait for client input
	// (#621). WakeReader() takes only the receive ring's data lock, a leaf
	// lock, so it is safe here under the engine lock this thread holds.
	fReceiveBuffer->WakeReader();
}


status_t
RemoteHWInterface::CopyBackToFront(const BRect& frame)
{
	return B_OK;
}


void
RemoteHWInterface::_FillDisplayModeTiming(display_mode &mode)
{
	mode.timing.pixel_clock
		= (uint64_t)mode.virtual_width * mode.virtual_height * 60 / 1000;
	mode.timing.h_display = mode.timing.h_sync_start = mode.timing.h_sync_end
		= mode.timing.h_total = mode.virtual_width;
	mode.timing.v_display = mode.timing.v_sync_start = mode.timing.v_sync_end
		= mode.timing.v_total = mode.virtual_height;
}
