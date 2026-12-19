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

---

## A/B COMPLETED — stock vs fixed app_server (2026-12-19, box i-0b67712c5e37862de)

The A/B was completed on a fresh builder box (`c9g.8xlarge`, builder AMI
`ami-08d98825dd913c94c`, us-east-2). `app_server` rebuilt from this branch
(`jam -q -j32 app_server`, EXIT=0) is byte-identical to the earlier build
(sha256 `7826c391…5864e5`); stock packaged `app_server` is `627723…24ed`. The fixed
binary was installed via the launch override
(`/boot/system/non-packaged/servers/app_server` + a user `launch` service pointing at it)
and the box was **rebooted from the AWS control plane** (`aws ec2 reboot-instances`),
which the prior in-guest `shutdown`/`reboot` could not achieve. After reboot
`listimage` confirmed the running image was `/boot/system/non-packaged/servers/app_server`
(sha `7826c391…`), and the remote listener was up on `:10900`.

### Method (identical to `622-gate.md`, so numbers are gate-comparable)

ladybird `2026.51.1-2` from the live repo (carries the #622/622b paint-side fix, refine
ON — the published default), the **danluu gate page**, window `1200×760`, `rdcapture --zstd`,
metric = `global_op_bytes["RP_DRAW_BITMAP"]` (plain) idle-subtracted, `÷30` notches / `÷88`
keys. The idle keyframe reproduced the gate's deterministic value **exactly**
(`2,343,332 B`), confirming page+geometry+method match. Typing uses a focused-textarea page
(`typing.html`).

### Result

| workload | metric | STOCK `627723…` | FIXED `7826c391…` | #1311 gate |
|---|---|---:|---:|---:|
| idle (danluu) | RP_DRAW_BITMAP B | 2,343,332 | 2,343,332 | — |
| scroll run 1 | RP_DRAW_BITMAP B | 14,214,102 | 14,217,196 | — |
| scroll run 2 | RP_DRAW_BITMAP B | 14,079,522 | 14,059,286 | — |
| **scroll** | **B / notch** (idle-sub, mean of 2) | **393,449** | **393,163** | ≤ 302,422 |
| scroll | RP_DRAW_BITMAP ops | 679 | 692 | — |
| scroll | RP_COPY_RECT_NO_CLIPPING ops | 220 | 220 | — |
| **typing** | **B / keystroke** (idle-sub) | **644** | **653** | ≤ ~958 |
| mid-scroll joiner | full frame delivered | — | 2,565,178 B / 23 bitmap ops | full frame |

### Verdict against the #1311 Done-when

- **scroll ≤ 302,422 B/notch → FAIL.** Both stock and fixed sit at ~393 k B/notch (1.30×
  over the gate). **The fix produces no reduction** (Δ = −0.07 %, inside run-to-run spread;
  op counts 679 vs 692 are likewise unchanged).
- **typing ≤ ~958 B/key → PASS**, and unchanged by the fix (644 → 653).
- **no artifacts → PASS.** Scroll, typing and the mid-scroll joiner frames are clean (danluu
  renders correctly, no ghosting/stale rows/corruption).
- **mid-scroll joiner full frame → PASS.** A second `rdcapture` client connecting ~3 s into an
  active scroll received a complete desktop repaint (2.57 MB, 23 `RP_DRAW_BITMAP`), i.e. the
  connect/resync path (untouched by this change) still delivers a correct full frame.

### What the numbers say about the fix

Under the gate's own method the per-notch traffic is **~680 small incremental scroll bitmaps
(~21 KB mean)** that ladybird's 2026.51.1 paint path emits and `app_server` forwards — not a
storm of full-desktop keyframes. The flow-control-collapse→`_RepairIfOwed` path this change
coalesces is **not the cost in this configuration**: a fast loopback `rdcapture` client drains
the stream without driving the flow queue to its bound, so there are few/no collapse-repairs to
defer, and stock≡fixed. The change is therefore **correctness-neutral but ineffective for the
#1311 scroll gate as measured**. The diagnosis above (collapse-repairs add ~183 k B/notch) is
**not confirmed by this A/B** — with the gate's fast client the extra-over-idle bytes are
ladybird's incremental damage, which app_server cannot coalesce without a damage-aware
compositor change. If the collapse path only engages under a congested/slow client, the gate
method does not reproduce that congestion; either way the published gate method shows no
improvement and scroll still fails.

**Recommendation:** do not treat #1311 as fixed by this change. The remaining ~183 k B/notch
gap is attributable to ladybird's coarse per-notch damage on the 2026.51.1 engine (the
paint-side `ladybird-622.patch` floor noted in `622-gate.md`), not to app_server repair
coalescing. Reducing it needs a damage-side change (coarse-band → row-level shrink on scroll)
rather than the event-thread repair defer implemented here.

Evidence (PNG + JSON) staged at
`s3://haiku-graviton-668984504585-us-east-2/staging/haiku-1311/evidence/`
(`stock-scroll.*`, `fixed-scroll.*`, `fixed-text.*`, `joiner-B-join.*`, idle baselines).
Build box `i-0b67712c5e37862de` terminated.
