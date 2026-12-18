# #1282 / PR #1289 acceptance (review round 2)

Boxes (us-east-2, both terminated after the runs):
- `i-0fd5692cbb9c196bc`, `1282-acc-large`: c9g.large (Nitro, EL1, 2 vCPU).
- `i-0b5c10dd436c02602`, `1282-acc-metal`: c9g.metal-48xl (EL2, 192 CPUs).

Both run the canonical `ami-0301c8dd88ca14cbf` (hrev59996). For each arm,
`tools/repack.sh` puts that arm's `kernel_arm64` into the `haiku` package
and the box reboots. The driver then checks the kernel's sha256 and runs
each test once through `tools/runtest.sh`, under the `wdog1282` watchdog.
A run that stops printing for N seconds enters KDL. A run with no result
after 900 s (1500 s for `*3k`) gets a diagnostic interrupt.

`tools/seriald.py` keeps the serial console connected. On a KDL entry the
driver sends `bt`, `threads`, `bt <tid>` for each test thread, and `page <p>`
for each page a test thread waits on, and then `reboot`. The kdl files are cut
from the serial log at those points. `\r`, escape sequences and colour codes
are stripped.

## Kernels (`kernels.sha256`)

Every kernel is `jam -q kernel_arm64` with the default KDEBUG level 2. The
mutations are applied with `patches/*.diff`, and every touched object is
rebuilt. `objdump` confirmed the function-level difference from B.

| Arm | Source | Differs from B in | sha256 |
|---|---|---|---|
| T | trunk `c611b6ea24` (no `src`/`headers` change up to `7977f91744`) | - | `94f5c716…` |
| A | PR #1289 alone (kernel sources unchanged since `b008c9867f`) | - | `7dad651b…` |
| B | PR #1289 + PR #1290 (merge; the same tree as `git merge-tree` of both heads) | - | `487d70ae…` |
| L | B + `patches/L-instrument.diff`: rate-limited `dprintf` counters (`128[27]log:`) | counters only | `59fc0b85…` |
| M1 | B + `M1.diff`: orphan path skipped in `_FreePageRange()` | `_FreePageRange` | `cf729204…` |
| M2 | B + `M2.diff`: page-in page not `busy_io` (#1287) | `vm_soft_fault` | `6149e4f9…` |
| M3r | B + `M3r.diff`: `do_cache_io()` copy page not `busy_io` (#1287) | `do_cache_io` | `e2e01cfa…` |
| M4r | B + `M4.diff`: review point 1 unfixed (`IncrementWiredCount()` counts orphans, keeps the assert) | inlined `IncrementWiredCount` | `59af3944…` |
| M3 (old) | B + `M2+M3.diff` (= `M2.diff` + `M3r.diff`): **both** #1287 marks dropped | `vm_soft_fault`, `do_cache_io` | `d1b391ef…` |
| M4 (old) | B + `M3r.diff` + `M4.diff`: contaminated by the wrong build; superseded by M4r | - | `a68a3741…` |

The old M3 and M4 builds reused objects from the previous mutation. M3 is
kept and labelled as the double mutation it really is. The M4 (old) runs
mean nothing for M4 and are listed only for completeness.

## Tests (`graviton/scripts/`)
- `wiredtrunc1282 sem|mutex|mlock|profiler|rawread|pwrite`: the hunter's reproducer.
- `orphan1282`:
  - `leak`: proves it made 16 orphans per round and that sem_post woke every waiter. Used-page growth is compared with control phases that truncate after the unwire.
  - `wao`: wire after orphan, in the same process and in a forked child.
  - `dirty`: a dirty orphan, the page writer, `sync()`, and a re-extend while wired.
  - `iobusy`: an `fsync()` loop on the wired page while truncating, so the page is wired and `busy_io` at once. Its controls run the I/O and the truncates without wiring.
- `anonsan1282 anon`: anonymous memory, `mlock`, `B_FULL_LOCK` and fork COW. Used pages must stay flat.
- `faulttrunc1287`: stress for page-ins against truncates.
- Every `results-*/<run>.txt` has the arm, the kernel sha and the command, plus `pages now: max/used/cached/free` before and after the run.

## Results

Summary (details in `table-large.md` / `table-metal.md`, raw output in
`results-*/`, KDL captures in `kdl-*.txt`, counter and panic lines in
`serial-marks-*.txt`):

Legend:
- **pass** means the test printed its own PASS / "N rounds ok".
- **1140** means `PANIC: ASSERT FAILED (VMCache.cpp:1140): page->WiredCount() == 0`. That is trunk's `_FreePageRange()`; in the M1 build the same assert is at line 1286.
- **409** means `ASSERT FAILED (VMCache.h:409): !orphaned || fWiredCount > 0`, review point 1.
- **deadlock** means no output, then the 900 s diagnostic interrupt (`ESR=be0000xx`). The stacks are in `kdl-*.txt`.
- **#1296** and **#1300** are the two pre-existing bugs filed from these runs.
- Only runs with the final test versions are counted, unless the row says otherwise.

### c9g.large

| Arm | sem, mutex, mlock, profiler, rawread | pwrite 300 / 3000 | leak | wao | dirty | iobusy 300 / 3000 | anon |
|---|---|---|---|---|---|---|---|
| T | 1140 ×5 | 1140 (round 11) / - | 1140 | 1140 | 1140 | 1140 / - | pass |
| A (#1289) | pass ×5 | deadlock (#1287) / - | pass | pass | (binary lost to a forced stop; pass on metal) | FAIL by 5 pages (excess 144, limit 139), then pass / pass | pass |
| B (#1289+#1290) | pass ×5 | pass / pass, `touch` during the run OK (two earlier runs: #1296 from the old sync loop) | pass ×2 | pass | pass | pass ×4 / pass | pass |
| L (B + counters) | pass ×5 | pass / pass (other runs: #1300 ×2, #1296 from the old sync loop) | pass (`c47c88d1a1` version) | pass | pass | pass ×2 (older versions) | pass |
| M1 (orphan path skipped) | sem 1286, mlock 1286 | - | 1286 | - | - | 1286 | - |
| M4r (point 1 unfixed) | - | - | pass | - | - | - / **409** within seconds | - |

### c9g.metal-48xl

| Arm | sem, mutex, mlock, profiler, rawread | pwrite 300 / 3000 | leak | wao | dirty | iobusy 300 / 3000 | anon |
|---|---|---|---|---|---|---|---|
| T | sem: 1140 | 1140 (round 31) / - | - | - | - | - | - |
| A (#1289) | pass ×5 | deadlock (#1287), stacks of 1125/1127/1128 / - | (older test only) | pass | pass | (older test only) | pass |
| B (#1289+#1290) | pass ×5 | pass / pass, `touch` OK | pass | pass | pass | see below / see below | pass |
| L (B + counters) | pass ×5 | pass / #1296 | (older test only) | pass | pass | (older test only) | pass |
| M4r (point 1 unfixed) | - | - | pass | - | - | - / **409** within seconds | - |

`iobusy` on metal: the used-page count of a 192-CPU box is too noisy for this check. Round 4 (`r4/README.md`, `d812208643`) makes the count information only. The gate is now `VMCache::Delete()`, plus at least one wired page truncated. With that, B iobusy 3000 passed 3 of 3 runs on metal. The FAIL rows below were judged with the old check.
- B iobusy 300, run 1 (00:02): the first control phase was −8827 pages, because other activity freed pages. The test phase was +62 and the second control +59. The old rule failed it with an "excess" of 8830. `8f7a57ec5f` now counts a control that went down as 0, which gives excess 3, PASS.
- B iobusy 300, run 2 (01:00): excess 113, PASS.
- B iobusy 3000, three runs back to back with no reboot between them: excess 4010, 925 and 236. Two FAILs, then a PASS.

A page leaked per orphan would give the same excess every run. Here it fell by 17× in three runs, which looks like per-CPU and slab caches warming up after the reboot. The L counters also show every orphan freed (next section). Even so, these metal iobusy runs do **not** prove the absence of a leak; only the c9g.large runs do. The page-count check is the weak point of the test on metal.

### L counters (`serial-marks-*.txt`; the highest value logged per boot)
| Counter | large | metal |
|---|---|---|
| orphans made / orphans freed | 40000 / 40000 | 38000 / 38000 |
| orphan made while `busy_io` (I/O in flight) | 100 | 19 |
| orphan freed by its I/O owner (`FreeRemovedPage()`) | 8 | 1 |
| orphan wired again from 0 while busy (the review point 1 path) | 4 | 1 |

### Anonymous memory and free pages
- `anonsan1282 anon 10` passes on every arm and box, including T.
- Every `results-*/<run>.txt` has `pages now: max/used/cached/free` before and after the run.
- The B and L runs end within a few hundred used pages of where they started on large, and within about 0.3 % of 2.07 M used pages on metal. The tables list "used before -> after" for each run.

### Mutation M1, and the FreeOrphanedPage claim
- M1 (`_FreePageRange()` skips the orphan path) panics like trunk on every wired mode: proof that the orphan path is what fixes them.
- The round-1 body claimed that a kernel which never calls `FreeOrphanedPage()` would fail `leak`. That is wrong. Such an orphan stays on `fOrphanedWiredPages`, and `VMCache::Delete()` panics ("still has orphaned wired pages", `VMCache.cpp:683-686`). That mutation was not built; the claim comes from reading the code.

### Old, contaminated builds
The old M4 (`a68a3741…`, really M3+M4) passed iobusy, leak and sem on large. Those runs prove nothing about review point 1 and are replaced by M4r.

### Trimmed from the captures
`kdl-*.txt` drops:
- the KDL `threads` rows of threads that are not the test's;
- the boot output after each `reboot`;
- the 7084 `vm_soft_fault returned error 'Device/File/Resource busy'` lines, which are `wiredtrunc1282 pwrite`'s expected EBUSY faults.

The untrimmed serial logs were not kept, because they are 3.6 MB and 8.7 MB.

