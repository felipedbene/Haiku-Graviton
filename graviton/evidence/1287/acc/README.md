# #1287 / PR #1290 acceptance (review round 2)

The same boxes, kernels and driver as the #1282 acceptance. The kernels, the
tools and the full per-run tables are in the #1289 branch under
`graviton/evidence/1282/acc/`, because the B, L and mutation kernels are
built from the merge of both PRs. This directory has the #1287 part:
- `patches/`: `M2.diff`, `M3r.diff`, `M2+M3.diff` and `L-instrument.diff`.
- `kdl-deadlocks.txt`: the deadlock stacks.
- `table-1287.md`: the `pwrite`/`faulttrunc1287` runs from both boxes.
- `serial-marks-*.txt`: the counter lines.

Boxes: `i-0fd5692cbb9c196bc` (c9g.large, `1282-acc-large`) and
`i-0b5c10dd436c02602` (c9g.metal-48xl, `1282-acc-metal`), us-east-2. Both
are terminated.

| Arm | Kernel |
|---|---|
| T | trunk `c611b6ea24` |
| A | PR #1289 alone (no #1287 fix) |
| B | PR #1289 + PR #1290 |
| L | B + counters (`patches/L-instrument.diff`) |
| M2 | B with the page-in page not `busy_io` (`patches/M2.diff`) |
| M3r | B with the `do_cache_io()` copy page not `busy_io` (`patches/M3r.diff`) |
| M3 (old) | B with **both** marks dropped (`patches/M2+M3.diff`) |

## Round 4: the page-in race is reached

See `r4/README.md`. `faulttrunc1287 cold` reaches the fault page-in branch on c9g.large:
- L counts 15300 page-in removals and passes.
- B passes, with `touch` and SSM working.
- A (#1289 alone) and M2 (page-in mark dropped) both **deadlock**.

The statements below about the page-in path not being reached are about the warm reproducers (`pwrite`, `faulttrunc1287` warm) of round 3.

## Results (round 3)

`pwrite` is `wiredtrunc1282 pwrite <dir> 300`. `3000` is the same run with 3000 rounds and 16 writers. `fault` is `faulttrunc1287 <dir> 2000`, or 3000 rounds. The rows behind every cell are in `table-1287.md`.

| Arm | large pwrite 300 / 3000 | metal pwrite 300 / 3000 | faulttrunc1287 |
|---|---|---|---|
| T (trunk) | #1282 panic (VMCache.cpp:1140), round 11 | #1282 panic (VMCache.cpp:1140), round 31 | - |
| A (#1289 only) | **deadlock** (no output, then a diagnostic interrupt) | **deadlock**; stacks below | - |
| B (#1289 + #1290) | pass / pass, `touch` and SSM working during the run; two earlier runs (`large-B-pwrite-205246`, `large-B-pwrite3k-205536`) panicked with #1296, set off by the `sync` loop the first `runtest.sh` ran beside the test | pass / pass | (as L) |
| L (B + counters) | pass / pass; #1300 in two other runs | pass / #1296 | large 3000: pass |
| M2 (page-in mark dropped) | pass / pass | pass (one other run: #1296, from a stray `sync`) | metal 2000: pass |
| M3r (do_cache_io mark dropped) | pass / #1300 | pass / - | metal 2000: pass; large: 1791 of 2000 rounds at the 900 s limit, not hung (the readers were in NVMe I/O) |
| M3 (old build = **both** marks dropped) | **deadlock** at round 51-60 | pass / - | metal 2000: pass |

Deadlock stacks (`kdl-deadlocks.txt`):
- **A, large and metal**: the same cycle as the #1282 hunt capture. The truncater is in `_FreePageRange()` <- `bfs_write_stat`, waiting on a page that is busy without `busy_io` (`waiting other <page>`). One writer is in `cache_io()` -> `lock_memory_etc()` -> `vm_soft_fault()` -> `VMVnodeCache::Read()`, blocked on the inode's rw_lock. The other writer waits on that same rw_lock.
- **M3 (both marks dropped), large**: the same cycle. Thread 382, the truncater, waits on page `0xffff000002db4920`. Threads 384 and 385 wait on the inode rw_lock (`0xffff00000ac65578`). 384 is in `lock_memory_etc()` -> `vm_soft_fault()`, so the page the truncater waits on is that fault's page-in page.

What the reproducers reach (L counters, `serial-marks-*.txt`):
- `do_cache_io copy page removed by truncate`: up to 1100 per boot on large and 600 on metal. So `wiredtrunc1282 pwrite` **does** reach the `do_cache_io()` path that the M3 mutation drops.
- `fault page-in removed by truncate`: **0** in every run on both boxes, including 3000 rounds of `faulttrunc1287`. Neither reproducer gets a truncate to remove a page-in page while it is being read. So the restart in `fault_get_page()`, and the review's reservation fix in it, are **not exercised on hardware**. The reservation fix rests on code reading. `FreeRemovedPage(page, &context.reservation)` returns the page to the reservation the restarted fault allocates from.

Reading the mutations together:
- With neither mark (A), `pwrite` deadlocks on both boxes.
- With both dropped (old M3), it deadlocks on large.
- With either mark alone it did not deadlock. M2 passed 300 + 3000 rounds on large and 300 on metal. M3r passed 300 on each box.
- In the A and M3 stacks, the writer reaches the page-in only after a `do_cache_io()` copy fails, through #1281's `lock_memory()` retry. With the `do_cache_io()` mark in place, a truncate removes the copy page and ends that request instead, so the retry no longer races the truncate.
- So with this reproducer each mark alone breaks the cycle. "Page-in mark dropped -> deadlock again" was **not** reproduced with M2 alone, only together with M3. Both marks stay. The page-in mark covers page-ins that do not follow a failed `do_cache_io()` copy, and no test here reaches one (counter 0).
