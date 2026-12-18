# PR #1292 acceptance: bitmap gate (test-only eviction hook) and the full plan

The runs were on 2026-12-17/18 in us-east-2, on AMI ami-0301c8dd88ca14cbf (hrev59996). All boxes are terminated.

| Box | Instance | RAM | CPUs | Used for |
|---|---|---|---|---|
| c9g.large | i-00051fd62599f4bc8 | 4 GiB | 2 | gate, full plan, mutations |
| c9g.medium | i-02db54cdc5f4a6ae0 | 2 GiB | 1 | gate |
| c9g.metal-48xl | i-0ec1c6466eee2922b | 384 GiB | 192 | full plan, double mutation |

The logs are under [acceptance-1292/](acceptance-1292/). Every arm log starts with the hashes of `/boot/system/kernel_arm64` and of the bfs add-on as loaded after the reboot. The driver scripts that ran each step in its own `ssm-run` are in [acceptance-1292/driver/](acceptance-1292/driver/). No arm hit KDL, so no consoles are kept.

## Arms
| Arm | kernel_arm64 | bfs |
|---|---|---|
| trunk | `c1f1292ec2f1…` | `ad4b0872ec55…` |
| fix | `f02697eaf26b…`: the PR, with #1290 `f66d9cc12e` and #1289 `d19dd18f09` merged locally (never pushed) | `b61fb1ea3c6f…` |
| double | fix | `85a20c4d1d9e…`: fix plus [mut-double-1292.diff](mut-double-1292.diff) (no short-write shrink, no abort reset) |
| hooks-off | fix | `5ce907f407d2…`: fix plus [mut-hooksoff-1292.diff](mut-hooksoff-1292.diff) (`TranslateForRead()` is plain `file_map_translate()`) |
| fixH | `66ddc52e19ed…`: fix plus the test hook | `69eb792103ad…`: fix plus the test hook |
| bitmap-offH | fixH | `8ac762a381e3…`: fixH plus [mut-bitmapoff-1292.diff](mut-bitmapoff-1292.diff) (`NoteWrittenBack()` returns at once) |
| hooks-offH | fixH | `54379576fdf8…`: fixH plus mut-hooksoff |

The arm goes into the system package with [repack-1292.sh](repack-1292.sh), the method of graviton/evidence/1167 and 1279.

## The test hook is test-only
[test-evict-1292.diff](test-evict-1292.diff) is applied only to the H kernels above. It is never committed to `src/` and does not ship. It adds:
- `file_cache_test_evict(cache, offset, size)` in `file_cache.cpp`. It writes back the modified pages in the range, then frees every page of the range that is now clean and not busy or wired, unmapping it first.
- bfs ioctl `14292` (root only). It calls that function for the file's cache on an `off_t[2]` range and returns the number of pages freed.

`readgap1275 ... 8 <poison> 0 1` (the eighth argument is `evict`) starts an evictor thread. While the copy runs, it calls the ioctl in a loop on `[start of the current 1 MiB chunk, copy position)`, so the part of the chunk already copied is written back and evicted before the chunk ends. This is the window that the bitmap closes and that memory pressure alone could not reach (see "Earlier attempt" below).

## Gate (readgap1275 `ace745de`, mode 8, 256 MiB, 2 readers, evict on)
| Box | Arm | Poison MiB | Result | Pages evicted | Log |
|---|---|---|---|---|---|
| c9g.large | bitmap-offH | 256 | **FAIL** 5/5, 5,693,952 zero words (e.g. first at 10612736 = 0x0) | 4,380,425 | [gate-large-bitmapoffH.txt](acceptance-1292/gate/gate-large-bitmapoffH.txt) |
| c9g.medium | bitmap-offH | 256 | **FAIL** 5/5, 41,420,288 zero words | 11,675,963 | [gate-medium-bitmapoffH.txt](acceptance-1292/gate/gate-medium-bitmapoffH.txt) |
| c9g.large | fixH | 256 | PASS 0/5 (138,901 reads) | 704,718 | [gate-large-fixH.txt](acceptance-1292/gate/gate-large-fixH.txt) |
| c9g.large | fixH | 2048 | PASS 0/5 (134,448 reads) | 701,985 | [large-fixH.txt](acceptance-1292/large/large-fixH.txt) |
| c9g.medium | fixH | 256 | PASS 0/5 (137,964 reads) | 697,480 | [gate-medium-fixH.txt](acceptance-1292/gate/gate-medium-fixH.txt) |
| c9g.medium | hooks-offH | 256 | **FAIL** 5/5, 81,920 poison words | 1,320 | [gate-medium-hooksoffH.txt](acceptance-1292/gate/gate-medium-hooksoffH.txt) |
| c9g.large | hooks-offH | 256 | 0/10: no poison block was reused on this box | 115,410 | [gate-large-hooksoffH-p256.txt](acceptance-1292/gate/gate-large-hooksoffH-p256.txt) |
| c9g.large | hooks-offH | 2048 | **FAIL** 3/3, 49,152 poison words | 2,311 | [gate-large-hooksoffH-p2048.txt](acceptance-1292/gate/gate-large-hooksoffH-p2048.txt) |

The gate holds on both boxes: bitmap-off fails, the fix passes, hooks-off fails.

## Full plan (readgap 5 rounds of 256 MiB, poison 1024 MiB; mode 7 has 10 rounds)
Rounds that leaked stale data or read zeros early:

| Test | large trunk | large fix (run 1 / run 2) | metal trunk | metal fix | large hooks-off (3 rounds) |
|---|---|---|---|---|---|
| rg0 gap | **5/5** | 0/5 / 0/5 | 0/5 | 0/5 | 0/3 |
| rg1 extend | **5/5** | 0/5 / 0/5 | **5/5** | 0/5 | 0/3 |
| rg2 mmap | **1/5** | 0/5 / 0/5 | 0/5 | 0/5 | **2/3** |
| rg3 ftrunc | 0/5 | 0/5 / 0/5 | 0/5 | 0/5 | 0/3 |
| rg4 regrow | 0/5 | 0/5 / 0/5 | 0/5 | 0/5 | 0/3 |
| rg5 mmap+ftrunc | 0/5 | 0/5 / 0/5 | 0/5 | 0/5 | **2/3** |
| rg6 pwrite+map | 0/5 | 0/5 / 0/5 | 0/5 | 0/5 | **2/3** |
| rg7 signal (short writes, tail) | **10/10** (87,719,936 tail words) | 0/10 / 0/10 | **10/10** (100,466,688) | 0/10 | 0/5 |
| rg8 mmap extend | 0/5 | 0/5 / 0/5 | 0/5 | 0/5 | **3/3** |
| cacherace1279 unmapped 256 | PASS | PASS / PASS | PASS | PASS | |
| pwrite1146 16 threads x 30 | 0 lost | 0 / 0 | 0 | 0 | |
| pwrite1146 10 x 8 MiB x 5 | 0 lost | 0 / 0 | 0 | 0 | |
| abortgrow1275 run, reboot, check | **run FAIL** (read of the empty file returned 1 MiB), check PASS | PASS, PASS / PASS, PASS | **run FAIL**, check PASS | PASS, PASS | |

Double mutation: rg7 **9/10** on large and **6/10** on metal, and `abortgrow1275 run` **FAIL** on both. Both catches are lost when the short-write shrink and the abort reset are removed ([large-double.txt](acceptance-1292/large/large-double.txt), [metal-double.txt](acceptance-1292/metal/metal-double.txt)).

Logs: [large-trunk](acceptance-1292/large/large-trunk.txt), [large-fix](acceptance-1292/large/large-fix.txt), [large2-fix](acceptance-1292/large/large2-fix.txt), [large-hooksoff](acceptance-1292/large/large-hooksoff.txt), [large-double](acceptance-1292/large/large-double.txt), [metal-trunk](acceptance-1292/metal/metal-trunk.txt), [metal-fix](acceptance-1292/metal/metal-fix.txt).

## checkfs
The first runs kept only the last three lines of `checkfs -c`, which leave out the error counts. A full `checkfs -c` after all large arms reported `0 blocks not allocated, 0 blocks already set, 80378 blocks could be freed`. That count cannot be attributed to one arm. The volume was then repaired with `checkfs /boot`, and the next `checkfs -c` reported 0. The fix arm's whole plan was then run again ("run 2", [large2-fix.txt](acceptance-1292/large/large2-fix.txt)) with the counts kept. Before and after, it reported `0 not allocated, 0 already set, 10049 could be freed`, so the fix's plan added no free-able or misallocated blocks. The 10049 were already there after the repack and reboot.

## Throughput (dd from /dev/zero, three runs each, MB/s)
| Test | large trunk | large fix (run 1 / run 2) | metal trunk | metal fix |
|---|---|---|---|---|
| append 1 MiB x 2048 | 107, 75.7, 107 | 102, 77.1, 19.3 / 103, 74.9, 104 | 106, 75.0, 106 | 118, 75.2, 118 |
| append 8 MiB x 256 | 77.0, **8.3**, 77.3 | 77.5, **2.9**, 77.1 / 75.8, **3.5**, 76.2 | 74.9, **8.2**, **8.1** | 75.0, **3.6**, 75.1 |
| append 4 KiB x 131072 | 56.3, 57.2, 65.1 | 67.5, 72.5, 65.9 / 76.8, 61.9, 66.7 | 77.8, 71.7, 66.1 | 69.4, 74.5, 91.5 |

The second 8 MiB run (rm of the 2 GiB file, then the same dd again) stalls on both kernels. On trunk it takes about 260 s. On the fix it takes 600-740 s in all three samples. **This is a regression in that slow case.** Normal runs are the same on both kernels. The cause is measured in "Append stall" below.

preadbench1275 (1,000,000 cached 4 KiB preads, ns/call):

| | large trunk | large fix (run 1 / run 2) | metal trunk | metal fix |
|---|---|---|---|---|
| alone | 1051, 1053, 2551 | 1078, 2626, 1571 / 2583, 1629, 1093 | 2357, 1065, 916 | 954, 2185, 955 |
| with appender (ns/call, appends) | 4656 (24,964), 6057 (40,508), 5087 (38,792) | 26278 (215,863), 13300 (109,593), 19023 (160,212) / 29424 (249,348), 19805 (169,211), 11779 (105,731) | 2968 (26,770), 3351 (55,824), 2489 (46,775) | 28745 (476,239), 2184 (87,064), 5171 (151,360) |

Alone, the read cost is the same. With a free-running appender, a read on the fix costs more, but the appender makes 3 to 10 times more appends in the same run, so those runs do not do the same work.

`preadbench1275` now takes a fifth argument: the number of appends, paced by the readers' progress, so both kernels do the same work. It also prints the mean time of an append. Same-box runs, `1000000 4096 append 20000` ([app-trunk.txt](acceptance-1292/append/app-trunk.txt), [app-fix.txt](acceptance-1292/append/app-fix.txt)):

| | trunk | fix |
|---|---|---|
| read, ns/call | 3679, 2233, 2650 (mean 2854) | 3375, 4357, 3296 (mean 3676) |
| append, us each | 121, 184, 76 (mean 127) | 87, 124, 87 (mean 99) |

With the same 20,000 appends, a read costs about 1.3 times as much on the fix (about 0.8 us more). An append is no slower.

## Append stall (2026-12-18, one fresh c9g.large, i-06d7b2f12509690ca, trunk and fix booted in turn)
Logs: [acceptance-1292/append/](acceptance-1292/append/). Each 8 MiB run is [appdiag.sh](acceptance-1292/driver/appdiag.sh), which runs `dd bs=8M count=256` (2 GiB) while it samples free memory and the `dd`, page writer and page daemon threads every 5 s. It also counts the page writer's `quota wait timed out` lines in the syslog.

| Shape | trunk (MB/s) | fix (MB/s) | Log |
|---|---|---|---|
| fresh boot, `sync` between runs, 4 runs | 175, 74.7, 174, 74.4 | 173, 75.0, 173, 74.3 | app-*.txt |
| fresh boot, no `sync` (the full plan's loop), 2 x 3 runs | 172, 74.9, 174 / 74.5, 187, 74.3 | 173, 74.9, 175 / 74.6, 174, 74.4 | app3-*.txt |
| after the full plan's readgap/cacherace/pwrite steps, `sync` between runs | (not run) | 76.5, 106, 75.5 | app2-fix.txt |
| the same, no `sync` | (not run) | 76.2, 105, 76.2 / 76.7, 102, 76.4 | app4-fix.txt, app5-fix.txt |
| the same, no `sync`, 1 MiB writes instead of the full plan's append-1MiB | (not run) | 101, 76.0, 105 | app5-fix.txt |
| trunk, 60 KiB writes (the fix's piece size, so no bypass), 3 runs | 134, 68.4, 157 | | app-trunk.txt |

No 8 MiB run stalled on this box, on either kernel: 12 trunk runs, 18 fix runs. The page writer logged no quota-wait timeout in any of them. Trunk with 60 KiB writes is as fast as with 8 MiB ones, so losing the low-memory bypass by itself costs nothing here. The 4 GiB box never reached low memory in these runs (free stayed above 3.6 GiB).

The stall does show up intermittently in the 1 MiB append that comes after the readgap steps. Its third run took 110.9 s (19.4 MB/s) in [app4-fix.txt](acceptance-1292/append/app4-fix.txt), and 111.1 s (19.3 MB/s) in the first full plan's [large-fix.txt](acceptance-1292/large/large-fix.txt). It was not seen in the other two fix full plans (large run 2, metal), nor in any trunk run.

The stalls in the full plan (8 MiB run 2: about 260 s on trunk, 600-740 s on the fix) can be told apart by CloudWatch `EBSWriteOps` and `EBSWriteBytes` (5-minute sums) of the two boxes:

| Box | Arm | Window (UTC) | Write ops | Bytes written |
|---|---|---|---|---|
| c9g.large | trunk, run 2 (00:23:57-00:28:17; the window also holds run 3) | 00:25-00:30 | 32,201 | 4.6 GB |
| c9g.large | fix, run 2 (01:01:13-01:13:34) | 01:05-01:10 | **60** | **3.5 MB** |
| c9g.metal-48xl | trunk, runs 2 and 3 (00:24:30-00:33:16) | 00:25-00:30 | 18,429 | 2.5 GB |
| c9g.metal-48xl | fix, run 2 (01:08:27-01:18:30) | 01:10-01:15 | **60** | **3.5 MB** |

The 5-minute sums cannot say whether trunk's slow run kept writing: both trunk windows also hold fast runs (run 3 on large; the end of run 2 and run 3 on metal, which also stalled). The fix's windows are idle, while `dd` still advances at 3 MB/s, and EBS byte and IO balances stayed at 99%, so the fix's stall is a wait, not slow I/O or EBS throttling.

### Cause: #1303, fixed on trunk by PR #1304
The stall is [#1303](https://github.com/felipedbene/Haiku-Graviton/issues/1303), a trunk bug that this PR makes longer. `rm -f app.dat` drops the last reference while the page writer still has the old file's pages queued, so the vnode goes to the vnode undertaker, whose `bfs_remove_vnode()` blocks on the journal. The next `dd` already holds the journal across its `write()`. The old file's dirty pages keep the device queue over quota, the page writer skips them (the vnode is busy) and writes nothing, and every quota wait point in `dd`'s `write()` runs out its 5 s timeout. The KDL captures and the reproducer are on #1303.

This PR's growing copy calls `file_cache_write()` once per 60 KiB piece, so it has more wait points per write than trunk's single call:

| Write | Wait points | Worst case | Measured extra |
|---|---|---|---|
| fix, 1 MiB | 18 | 90 s | about 90 s (111.1 s against about 21 s) |
| fix, 8 MiB | 144 | 720 s | 713, 577, 574 s (the last two started partway into a write) |
| trunk, 8 MiB | 64 | 320 s | about 232 s, all three |

PR #1304 (`20ee382898`) discards a removed vnode's pages at its last put, which breaks the cycle. Its acceptance ran this PR's 8 MiB append after the full plan's steps (`NOSYNC=1 appdiag.sh 8M 256 3`) on c9g.metal-48xl ([graviton/evidence/1303/acc/](../1303/acc/README.md)):

| Arm | run 1 | run 2 | run 3 | quota timeouts |
|---|---|---|---|---|
| trunk + #1304 | 17.1 s | 28.0 s | 16.9 s | 0 |
| trunk + #1304 + this PR (`01b61518f1`) | 17.2 s | 28.9 s | 17.4 s | 0 |

The arm with this PR has the same `bfs` (`b61fb1ea…`) as this branch after merging trunk `20ee382898`, and the same kernel source.

Every append step of the plan ([steps.sh](acceptance-1292/driver/steps.sh)) now runs through [appdiag.sh](acceptance-1292/driver/appdiag.sh) with `NOSYNC=1`, so any later stall comes with its samples and the quota-timeout count.

## Earlier attempt: memory pressure without the hook (2026-12-17, readgap1275 `618aa6c0` and `8991d935`)
With a memory hog instead of the hook, bitmap-off did not fail on either box: 0 of 3-6 rounds on c9g.large with hogs of 2560-3450 MiB (down to 24 MB free), and 0 of 4 on c9g.medium with hogs of 1100-1500 MiB. A hooks-off control did fail (1 of 2 rounds, 299,201 stale words), so the test could see page-ins from the disk. Two things put the window out of reach of memory pressure:
- The file is mapped, so `reserve_pages()` skips its synchronous write-back (`file_cache.cpp:302-321`).
- The cached and modified queues are oldest first, and the chunk being copied is the newest.

That is why the test hook was added.
