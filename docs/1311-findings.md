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

## Build and on-box verification status

**Build: PASS.** `app_server` was built natively for arm64 on a Graviton Haiku
builder (`c9g.8xlarge`, from the builder AMI `ami-08d98825dd913c94c`, us-east-2) with
this change: `./configure` (native) then `jam -q -j32 app_server` → `EXIT=0`, binary
`generated/objects/haiku/arm64/release/servers/app/app_server` (1,986,012 bytes,
sha256 `7826c391…5864e5`, differs from the stock packaged `627723…24ed`). The native
build needed the zlib/zstd build-feature packages staged into `generated/download`
from `s3://haiku-graviton-668984504585-us-east-2/{download-pool,hpkg-pool}/`, and the
`zstd_source` requirement (kernel/boot only) dropped locally from `build/jam/BuildFeatures`
— build-environment fixes only, not part of this change.

**Baseline measurement (stock app_server, same box): captured.** ladybird
`2026.51.1-2` installed from the live repo; a remote-desktop session brought up on
`TARGET_SCREEN=10900`; `rdcapture.py` (zstd) connected and confirmed ladybird drawing.
Per the #622 census method (plain `RP_DRAW_BITMAP` bytes, idle-subtracted over a local
tall test page — absolute numbers are not comparable to the gate because the test page
and window chrome differ from `622-gate.md`):

| workload | wire (zstd) | plain | RP_DRAW_BITMAP plain | bitmap ops | elapsed |
|---|---:|---:|---:|---:|---:|
| idle   |  53,249 |  2,471,713 |  2,350,838 |    9 | 12.0 s |
| scroll | 190,749 | 16,961,177 | 16,685,544 |  598 | 12.1 s |
| text   | 397,943 | 41,079,730 | 40,620,066 | 1109 | 15.1 s |

Stock scroll ≈ (16,685,544 − 2,350,838)/30 ≈ **477,800 plain B/notch** of
`RP_DRAW_BITMAP` on this box/page — dominated by full-frame refreshes, consistent with
the #1311 diagnosis.

**Patched measurement: NOT COMPLETED within the box/time budget.** The packaged
`app_server` lives on read-only packagefs; the supported swap is a launch override
(`/boot/system/non-packaged/data/launch/` → `/boot/system/non-packaged/servers/app_server`,
staged and verified present). launch_daemon only reads that override at boot, and the
box would not reboot via `shutdown -r` / `reboot` over the EICE SSH session before the
150-minute box limit. The build box was terminated.

Remaining to finish the A/B (one reboot away): boot with the override active, confirm
`listimage` shows the running `app_server` at the non-packaged path, re-run the idle +
scroll captures above (same page/window), and additionally run the text workload against
`typing.html` (not `danluu.html`, so keys land in a focused textarea) to confirm typing
is not regressed, plus a mid-scroll `rdcapture` connect to confirm it still receives a
correct full frame. Expected: scroll `RP_DRAW_BITMAP` plain B/notch drops materially
(the coalesced repairs removed), text and connect-correctness unchanged.
