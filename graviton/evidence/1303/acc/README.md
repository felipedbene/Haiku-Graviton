# #1303 / PR #1304 acceptance (after the review)

Boxes (us-east-2, canonical `ami-0301c8dd88ca14cbf`, both terminated after the runs):
- `i-0c12851c33f66e0a4`, `1303-acc-large`: c9g.large (Nitro, EL1, 2 vCPU, 4 GiB), 60 GiB gp3.
- `i-007cf71fff5d61de1`, `1303-acc-metal`: c9g.metal-48xl (EL2, 192 CPUs, 384 GiB), 60 GiB gp3.

## Arms (`kernels.sha256`)
Each arm's `kernel_arm64` and `bfs` are put into the `haiku` system package by
`tools/repack.sh`, and the box reboots. The driver checks the kernel sha256
before each arm. Every kernel is `jam -q kernel_arm64` (default KDEBUG).

| Arm | Source | kernel | bfs |
|---|---|---|---|
| T | trunk `7a256e499b` (PR #1304's base) | `7c6397d8…` | trunk `ad4b0872…` |
| F | PR #1304 at `4e5ef85ca7` (src unchanged since) | `010e8481…` | trunk |
| M | F + `M-revert.diff`: the `discard_removed_vnode_pages()` call disabled, everything else as F | `83b65504…` | trunk |
| X | F + PR #1292 head `01b61518f1`, merged locally only (never pushed) | `a17ab69a…` | X `b61fb1ea…` |

`objdump`: `dec_vnode_ref_count()` has two more calls in F than in T and M
(the inlined `discard_removed_vnode_pages()`: `VMCache::Discard` and the lock).

## Tools
- `tools/drive.sh` runs each arm's tests in order. `tools/boxrun.sh` starts
  each test detached from the SSM command (`nohup sh -c`), so the SSM agent is
  not one more journal writer, and the driver polls its output file.
- `graviton/scripts/haiku-kdl-continue` logs the serial console for the whole
  run and answers the KDL entries of `pwjournal1303 ... 10` (stacks with
  `page_writer_quota; vnodes 3 | grep {BUSY}; STACKS`).
- `tools/summ.py` counts, from the serial console, the page writer's
  `quota wait timed out` lines and the `vnode D:N is busy!` lines (with their
  `Last message repeated N times`) inside each run's start/end window.
- Raw output per test: `results/out-<box>/<box>-<arm>-<test>-<n>.txt`. The
  serial consoles are `serial-large.txt` and `serial-metal.txt` (escape
  sequences stripped; the metal one without its `interrupts: rebalanced` lines and the ~8,000 x 4 repeating USB/PMA boot-error lines).

## pwjournal1303 A/B (`./pwjournal1303 d 15 2048 8 8 {10|0} 0 1`: up to 15 rounds of a 2 GiB append, 8 MiB writes, stall = a write over 8 s, stop on the first stall)
| run | result | stalled write | quota timeouts (serial) | "vnode is busy!" (serial, incl. repeats) |
|---|---|---|---|---|
| large-T-pwjkdl-1 | RESULT stalls=1 rounds=6 first_stall_round=6 | r6:459.63s | 66 | 683484129 |
| large-T-pwj-2 | RESULT stalls=1 rounds=8 first_stall_round=8 | r8:314.86s | 64 | 660937362 |
| large-M-pwj-1 | RESULT stalls=0 rounds=15 first_stall_round=0 |  | 0 | 603413 |
| large-M-pwj-2 | RESULT stalls=1 rounds=9 first_stall_round=9 | r9:324.96s | 66 | 679530244 |
| large-F-pwjfix-1 | RESULT stalls=0 rounds=15 first_stall_round=0 |  | 0 | 0 |
| large-F-pwjfix-2 | RESULT stalls=0 rounds=15 first_stall_round=0 |  | 0 | 0 |
| large-F-pwjfix-3 | RESULT stalls=0 rounds=15 first_stall_round=0 |  | 0 | 0 |
| large2-M-pwj-1 | RESULT stalls=0 rounds=15 first_stall_round=0 |  | 0 | 649808 |
| large2-M-pwj-2 | RESULT stalls=1 rounds=5 first_stall_round=5 | r5:15.23s | 3 | 30772106 |
| metal-F-pwjfix-1 | RESULT stalls=0 rounds=6 first_stall_round=0 |  | 0 | 0 |
| metal-M-pwj-1 | RESULT stalls=0 rounds=15 first_stall_round=0 |  | 1 | 11345551 |
| metal-T-pwjkdl-1 | RESULT stalls=1 rounds=4 first_stall_round=4 | r4:495.03s | 64 | 662519124 |
| metal2-F-pwjfix-1 | RESULT stalls=1 rounds=8 first_stall_round=8 | r8:8.78s | 0 | 0 |

- **Trunk stalls every time**: 3 of 3 runs (2 large, 1 metal), 315-495 s for
  one 8 MiB `write()`.
- **The revert mutation stalls again**: 3 of 5 runs (large 2 of 4, metal 0
  of 1). Even where no write crossed 8 s, the page writer hit the busy
  removed vnode 0.6-11 million times. That spin is the race firing.
- **The fix never shows the #1303 cycle**: 5 runs, 59 rounds (large 3 x 15,
  metal 6 + 8), with **zero** `is busy!` lines, against 0.6-683 million on T
  and M. On c9g.large, 45 rounds had no stall and zero quota timeouts. T and M
  stalled within 4-9 rounds there.
- **One F write on metal crossed the 8 s mark** (`metal2-F-pwjfix-1`: round 8,
  write #128 at offset 1024 MiB, 8.78 s, one 5 s quota timeout at 09:18:27).
  It has none of #1303's marks:
  - it is mid-file, not the first write after the unlink;
  - the page writer logged no busy-vnode hit;
  - the wait is one bounded 5 s timeout, not 64 in a row.
  This is a separate over-quota wait in which the page writer did not notify
  within 5 s (the adjacent lost-wakeup windows the design lists, upstream
  `599236b8ef`/`8ee2718f06`). It is unexplained, and not tracked yet.
- **KDL signature** (`kdl-large.txt`, `kdl-metal.txt`, 10 s into the stalled
  write, T): writer `WaitIfOverQuota` ← `do_cache_io` ← `Inode::WriteAt`;
  `vnode undertaker` `Journal::Lock` ← `bfs_remove_vnode` ← `free_vnode`. This is
  the hunter's capture (`../hunt/`).

## rmvnode1303 (c9g.large, T and F)
| Test | T | F |
|---|---|---|
| `openunlink 1024` (write, unlink while open, write more, read back, close) | PASS | PASS |
| `mmapshared 1024` | PASS | PASS |
| `mmapprivate 1024` | PASS | PASS |
| `pressure 30` | PASS, worst round 1.57 s | PASS, worst round 1.12 s |
| `closelat 4096`: close() of a 4 GiB dirty unlinked file | 0.000 s; side writer worst 0.000 s during (0.407 s before) | 0.000 s; side writer worst 0.945 s during (1.077 s before) |

- `pressure` did **not** stall on trunk, so it is a hang and leak check only.
  It is not a #1303 reproducer. The console has no
  `free_vnode(): ... still has ... references` line on either box.
- `closelat`: `close()` returns in under 1 ms on both kernels. On F the last
  reference to the file is dropped by whoever puts it last. That was the page
  writer, still writing the file's pages, not `close()`. So the discard ran
  there, and the side writer's 1 MiB `pwrite()`s stayed at their pre-close
  latency. The discard's own duration is not measured directly.

## Regressions on F (c9g.large)
| Test | Result |
|---|---|
| `wiredtrunc1282 sem / mutex 20`, `pwrite 300` | ok, ok, ok |
| `orphan1282 iobusy 300` | PASS |
| `faulttrunc1287 cold 3 256 3072` | 3 passes ok |
| `unmount1303.sh` (3 runs, after the device-parse fix) | PASS x3 (regression smoke only: it cannot see the mutation, review point 1) |
| `checkfs -c /boot` after all F runs (`results/out-large/large-F-checkfs-boot.txt`) | 0 blocks not allocated, 0 blocks already set; 30128 blocks "could be freed" (not compared with a trunk run) |

No `unremove_vnode(...): node is already being freed` line, and no panic, on either box.

## #1303 Done-when: PR #1292's 8 MiB append after the full-plan steps (c9g.metal-48xl)
The full plan's `readgap1275` modes 0-8, `cacherace1279 unmapped` and the two
`pwrite1146` steps, then `NOSYNC=1 appdiag.sh 8M 256 3` (PR #1292's
`acceptance-1292/driver/appdiag.sh`):

| Arm | run 1 | run 2 | run 3 | quota timeouts |
|---|---|---|---|---|
| F (trunk + #1304) | 17.1 s | 28.0 s | 16.9 s | 0 |
| X (trunk + #1304 + #1292) | 17.2 s | 28.9 s | 17.4 s | 0 |

The X times match F. On F, `readgap1275` reports trunk's #1275 leaks, as
expected, since #1292 is not in F. X passes them: see `results/out-metal/`.
The 600-740 s stall PR #1292 saw in its full plan does not appear with #1304.
