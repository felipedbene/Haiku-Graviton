# #1311 — app_server remote: full-frame refreshes during scroll

## Symptom (from the #622 gate)

On ladybird 2026.51.1-2 over `RemoteHWInterface` (`TARGET_SCREEN=10900`), a 30-notch
scroll sends ~397,000 wire bytes/notch vs the 302,422 gate (rev 9). The browser-side
#622 damage refinement accounts for ~214,000 B/notch (under the gate). The remaining
~183,000 B/notch are extra full-frame `RP_DRAW_BITMAP` refreshes the app_server side
emits while scroll damage is flowing — "content-dense keyframes not present in the idle
baseline, so not cancelled by the subtraction" (ladybird-haiku
`docs/evidence/catchup/release/622-fix.md`). The idle baseline already subtracts the
protocol's steady periodic keyframe (5 ops / 10 s, identical on both boxes); #1311 is
only the *extra* keyframes that appear during active scrolling.

## Where the extra keyframes come from

They are **flow-control-collapse repairs**, not a periodic timer. There is no periodic
full-frame timer in `src/servers/app/drawing/interface/remote/` (confirmed: the only
timers are the send/stall timeouts, the stats interval, the flush/quiescence window and
`kMinRepairInterval`). The mechanism is the collapse→repair path added for #621/#698:

1. Each composed frame leaves the remote drawing engine as draw ops and ends with an
   invalidate + frame boundary. `RemoteHWInterface::InvalidateRegion()` /
   `Invalidate()` call `_CheckResyncOwed()` at
   `RemoteHWInterface.cpp:1673` and `:1688`.
2. The flow-control queue bounds how much undrained stream it will hold (the smaller of
   `kMaxBytes` = 4 MiB and `kMaxQueuedStreamTime` = 2 s of stream at the measured drain
   rate — `RemoteFlowQueue.h:160`, `RemoteWireWriter.cpp` `_Enqueue` / `StreamBoundFor`).
   The new 2026.51.1 engine presents ~7–10 times per notch with coarser, denser damage,
   so during a scroll burst it feeds the queue faster than the link drains it. At the
   bound the queue runs the ladder coalesce → supersede → **collapse to an owed
   RP_RESYNC**, discarding content it cannot prove will be redrawn
   (`RemoteWireWriter.cpp:604`, `_WriteLocked`).
3. The discard latches a debt: `RemoteWireWriter::TakeResyncOwed()`
   (`RemoteWireWriter.cpp:475`) → `RemoteHWInterface::_CheckResyncOwed()`
   (`RemoteHWInterface.cpp:1789`) sets `fRepaintOwed` and wakes the event thread.
4. The event thread pays the debt in `_RepairIfOwed()`
   (`RemoteHWInterface.cpp:1749`): `_SendResyncBarrier()` + `_ReplayState()` +
   **`_NotifyScreenChanged()`** — a **full-desktop repaint**
   (`HWInterface::_NotifyScreenChanged()` → every listener `ScreenChanged`,
   `HWInterface.cpp:1084`). It is rate-limited to one per `kMinRepairInterval` = 100 ms
   (`RemoteHWInterface.cpp:686`), i.e. up to ~10 full repaints/second of sustained
   scroll.

Each such repair re-sends the whole desktop as fresh (content-dense) bitmaps. During a
scroll the discarded content is *stale scroll frames the ongoing scroll is already
superseding*, so the full-desktop repaint is almost entirely redundant with the
incremental stream that follows it — but it still crosses the wire. That redundant
repaint stream is the ~183,000 B/notch. rev 9 ran on the old engine, which
re-rasterised less per notch, stayed under the queue bound more often, and so collapsed
(and repaired) far less — which is why the gap is an engine trait the paint-side
refinement cannot touch, and why it must be fixed on the app_server side.

## Why connect/resync is a different path (must stay a full frame)

A client that connects or resyncs mid-scroll does **not** go through `_RepairIfOwed()`:

- `RP_INIT_CONNECTION` replies with cursor state (`RemoteHWInterface.cpp:860`).
- `RP_HELLO` / `RP_UPDATE_DISPLAY_MODE` call `_NotifyScreenChanged()` directly
  (`:975`-region handler and `:1073`).
- `RP_RESYNC` sends the barrier, replays state, and calls `_NotifyScreenChanged()`
  directly (`:961`-`:975`).

So the full frame a late/ resyncing client needs is emitted immediately by those
handlers and is unaffected by any change to the collapse-repair.

## Fix (smallest correct change)

Coalesce the collapse-repair while incremental damage is actively flowing, bounded by a
hard cap, in `_RepairIfOwed()` and the event-thread wait:

- Stamp the time of the last composed frame (`fLastFrameActivity`) in
  `_CheckResyncOwed()` (called once per frame).
- Stamp when a debt is first latched (`fRepaintOwedSince`) on the 0→1 transition.
- In `_RepairIfOwed()`, after the existing rate-limit floor, **defer** the repair while
  `now - fLastFrameActivity < kRepairQuiescence` **and** `now - fRepaintOwedSince <
  kMaxRepairDefer`; keep the debt latched and let the event thread retry. The
  event-thread wait is extended to the hold deadline so it does not busy-spin.
- When the burst quiesces (no new frame for `kRepairQuiescence`) or the cap fires, the
  repair runs exactly as today — one full-desktop frame at the tail of the scroll
  instead of ~10/second during it.

This leaves correctness intact: during the burst the actively-scrolled viewport is
continuously repainted by the incremental stream; only out-of-viewport discarded
content waits, bounded by `kMaxRepairDefer`. Connect/resync full frames are untouched.
