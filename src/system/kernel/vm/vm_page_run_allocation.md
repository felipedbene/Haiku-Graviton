<!-- Copyright (c) 2026 Amazon.com and Affiliates. -->
<!-- SPDX-License-Identifier: CC-BY-4.0 -->

# Contiguous page-run allocation under fragmentation

Reference analysis for `vm_page_allocate_page_run()` in `vm_page.cpp`, written
for issue #1226 (ENA reset fails allocating a 480-page contiguous run after
sustained network load, on a box with plenty of nominal free memory).

## What the two iterations actually do

`vm_page_allocate_page_run()` reserves `length` pages in aggregate
(`vm_page_reserve_pages`), takes the free/clear queue write lock, then runs a
linear scan over the page-index window `[requestedStart, end)` looking for
`length` consecutive pages that all satisfy a candidate predicate.

| Iteration | `useCached` | Candidate page states | Relocates pages? |
|-----------|-------------|-----------------------|------------------|
| 1 | `false` | `FREE`, `CLEAR` | no |
| 2 | `true`  | `FREE`, `CLEAR`, `CACHED` | no |

Iteration 1 is skipped when `sUnreservedFreePages > length * 2`, because the
cached-inclusive scan of iteration 2 is a strict superset: if the permissive
scan fails, the restrictive one cannot succeed.

The reservation up front guarantees only that `length` pages exist *somewhere*.
It says nothing about contiguity, which is what the scan must find.

## The "second iteration" is not a compaction pass

The retry widens the candidate predicate from `{FREE, CLEAR}` to
`{FREE, CLEAR, CACHED}`. `CACHED` pages are clean, cache-associated pages that
`allocate_page_run()` can evict in place via `free_cached_page()`. That is the
only extra power the second pass has.

No page is ever moved. There is no physical page migration in this allocator,
and none in Haiku generally. Pages in `ACTIVE`, `INACTIVE`, `MODIFIED`,
`WIRED`, or `UNUSED` state that sit inside the window are immovable obstacles to
both passes. The second pass therefore succeeds over the first **only** when the
runs were broken specifically by `CACHED` pages.

## When the second pass fails where the first did for the #1226 workload

The serial log for the failing box shows the page writer backed up
(`queue 49480 pages`, over quota) and heavy wired networking buffers. The
window is fragmented by:

- `MODIFIED` pages queued in the page writer (dirty, not yet flushed), and
- `WIRED` pages (ENA buffers and kernel structures).

Neither state is a candidate in either iteration, and neither can be relocated.
The daemon would flush `MODIFIED` pages during a *full* scan, but
`page_daemon()` only runs a full scan when `do_active_paging()` reports free
memory genuinely low. With plenty of nominal free memory the daemon only
idle-scans and does not flush the modified queue. So:

- The allocator is behaving correctly. It has no compaction capability and
  cannot be given one within the scope of this function.
- The second iteration is effectively a no-op for this failure: the blockers
  are `MODIFIED`/`WIRED`, not `CACHED`.
- The durable fix belongs in the caller. The ENA driver must stop requiring a
  physically contiguous buffer run (or fall back to non-contiguous), and its
  reset path must retry with backoff instead of latching the device inert.
  That is tracked as the sibling work on
  `src/add-ons/kernel/drivers/network/ether/ena/**`.

## What this change adds

Because reclamation cannot form the run here, the allocator change is limited to
diagnostics. On failure it now samples the window once (under the lock, so page
states are stable), releases the lock, then reports:

- aggregate free state: unreserved free pages, and free/clear/cached queue
  counts;
- the per-state makeup of the requested window;
- the longest contiguous run each predicate could form — free+clear (iter 1),
  +cached (iter 2), and +inactive+modified (what a reclaim-capable allocator
  could form) — against the requested length;
- how many pages in the window are non-candidates, and which state dominates
  them (the state fragmenting memory);
- a one-line diagnosis distinguishing an unformable run (immovable blockers)
  from a run lost to a race from one that exists only across reclaimable pages.

The snapshot is copied before printing so the slow serial `dprintf` runs without
holding the free/clear queue lock, which the previous single-line message did
not do.

## Reading a failure report

- `dominant blocker wired` with `if reclaimed ... < need`: the run cannot be
  formed at all without relocation; the caller must drop the contiguous
  requirement.
- `iter2 +cached >= need`: a usable run existed at sample time and was lost to a
  concurrent state change; a caller retry is likely to succeed.
- `if reclaimed ... >= need` but `iter2 +cached < need`: a run exists only once
  cached/inactive/modified pages are freed; external reclamation (genuine
  low-memory pressure driving the page daemon's full scan) is required.
