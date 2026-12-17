# PR #1292 acceptance: the bitmap-off gate (stopped)

The run was on 2026-12-17 in us-east-2, on AMI ami-0301c8dd88ca14cbf (hrev59996). It used three boxes, all now terminated:

| Box | Instance | RAM | CPUs |
|---|---|---|---|
| c9g.large | i-0aa605b92ea496fef | 4 GiB | 2 |
| c9g.medium | i-07a409495db87ea91 | 2 GiB | 1 |
| c9g.metal-48xl | i-0a673b07b2a466b70 | 384 GiB | 192 |

The delta review (https://github.com/felipedbene/Haiku-Graviton/pull/1292#pullrequestreview-6400749023) set a hard gate: `readgap1275` mode 8, run under a memory hog, must **fail** with the write-back bitmap stubbed out, on c9g.large and on a small-RAM box. **It did not fail on either box**, so the run stopped there, before the other arms and tests.

## Arms
| Arm | kernel_arm64 | bfs |
|---|---|---|
| fix | `f02697eaf26b…` (built from `aa1e472309`: the PR at `2a92a60fb8`, with #1290 `f66d9cc12e` and #1289 `d19dd18f09` merged locally, never pushed) | `b61fb1ea3c6f…` |
| bitmap-off | fix | `ca5ddf2f7f9b…`: fix plus [mut-bitmapoff-1292.diff](mut-bitmapoff-1292.diff), where `NoteWrittenBack()` returns at once |
| hooks-off | fix | `5ce907f407d2…`: fix plus [mut-hooksoff-1292.diff](mut-hooksoff-1292.diff), where `TranslateForRead()` is plain `file_map_translate()` |

[mut-double-1292.diff](mut-double-1292.diff) (no short-write shrink and no abort reset) was built as `85a20c4d1d9e…`, but never booted. The arm goes into the system package with [repack-1292.sh](repack-1292.sh), the method of graviton/evidence/1167 and 1279. After each reboot, the box printed the hashes of `/boot/system/kernel_arm64` and of the bfs add-on, and they matched the arm.

## Gate runs (bitmap-off arm)
Arguments: `readgap1275 <dir> <rounds> <size-MiB> 2 8 <poison-MiB = size> <hog-MiB>`. The `readgap1275.c` version is its sha256 prefix.

| Box | readgap1275.c | Size | Hog | Lowest free memory seen during the run | Result |
|---|---|---|---|---|---|
| c9g.large | 73c480e6 | 512 MiB | 2560 MiB | (not sampled) | 0 of 3 rounds failed |
| c9g.large | 618aa6c0 | 256 MiB | 3200 MiB | 218 MB free, 216 MB cached | 0 of 3 |
| c9g.large | 618aa6c0 | 256 MiB | 3450 MiB | 24 MB free, 22 MB cached; console `low resource pages: critical` | 0 of 4 (13,257,002 reads) |
| c9g.large | 618aa6c0 | 256 MiB | 3550 MiB | the box stopped answering SSM; the test waited on memory and was killed, then the box was rebooted | no result |
| c9g.large | 8991d935 | 256 MiB | 3400 MiB | | 0 of 6 (86,647,176 reads) |
| c9g.medium | 618aa6c0 | 128 MiB | 1100 MiB | 474 MB free | 0 of 4 |
| c9g.medium | 618aa6c0 | 128 MiB | 1350 MiB | 192 MB free | 0 of 4 |
| c9g.medium | 8991d935 | 128 MiB | 1500 MiB | 115 MB free, 113 MB cached | 0 of 4 (9,090,062 reads) |

Changes to the test between versions:
- `618aa6c0`: mode 8 readers read a 2 MiB window around the highest data they have seen, instead of the upper half of the file. A failed `mmap()` is retried instead of ending the reader.
- `8991d935` (the version committed here): under a hog, mode 8 copies from a mapping of a separate, synced file of the data. The copy then faults its source in from disk as it goes, which slows each 1 MiB chunk down.

## Positive control (hooks-off arm, c9g.medium, `8991d935`, 128 MiB, hog 1500 MiB)
```
LEAK at 1310736: 0x000a00120000330c
round 0: LEAK 299201 words (0 poison) in 3301209 reads, first at 1310736 = 0x000a00120000330c
round 1: clean (1975097 reads)
readgap1275: 1 of 2 rounds leaked stale data or read zeros early (mode 8, size 128 MiB, readers 2, poison 128 MiB, hog 1500 MiB; 299201 words leaked, 0 poison, 5276306 reads, 0 mmap retries)
```
Mode 8 with the hog does catch a kernel whose page-ins read the disk. It does not catch the bitmap-off kernel.

## Why bitmap-off survives (analysis, not measured)
The bitmap matters only for a page of the chunk being copied that write-back has cleaned and that is then evicted before the chunk ends. Two things make that unlikely:
- **The file is mapped.** The file cache's own synchronous write-back in `reserve_pages()` (`file_cache.cpp:302-321`) runs only for a cache with no areas, and mode 8's readers map the file. So the copied pages are cleaned only by the page writer, in modified-queue order.
- **Eviction is oldest first.** A clean unmapped page goes to the tail of the cached queue, and allocation takes the oldest cached pages first. The current chunk's pages are the newest, so they are evicted only after every older cached page of the file is gone. Even at 22 MB cached on the large box, that is about 20 chunks of headroom.

A clean mapped page is stolen only after the page daemon ages it, and that takes passes far longer than one 1 MiB chunk.

So no workload here could show the bitmap-off kernel failing. That does not show the bitmap is unnecessary: the window it closes is real, it is only out of reach of this test.

## Not run
Everything else in the plan was not run: trunk, fix, hooks-off on modes 0-7, the double mutation, abortgrow with a reboot, cacherace, pwrite1146 and append throughput, preadbench, checkfs, and the metal box (set up, never repacked).
