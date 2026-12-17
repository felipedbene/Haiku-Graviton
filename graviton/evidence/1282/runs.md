# #1282 hunt: wired file cache pages vs truncate

Reproducer: `graviton/scripts/wiredtrunc1282.c`. Serial captures, cut to the KDL
blocks (`\r` and escape bytes stripped): `kdl-c9g.large.txt`, `kdl-c9g.metal-48xl.txt`.
The `wiredtrunc1282 ... round N` lines before each block are the reproducer's own
`debug_printf()` marks. Racy modes mark every 10 rounds.

Kernels, cross-built with `jam -q kernel_arm64` and swapped into the `haiku` package
on the box (the PR #1281 worker's repack method):

| Arm | Source | kernel_arm64 sha256 |
|---|---|---|
| stock | canonical `ami-0301c8dd88ca14cbf` (hrev59996) | `e5fb6be3…` |
| trunk | `origin/graviton` `ecea28340e` | `e856ecc8…` |
| fix | PR #1281 head `c003795c60` | `150c49ed…` |

Boxes: `i-09c5ba52e67f0b8fb` (c9g.large), `i-09f615720c90a48c1` (c9g.metal-48xl,
192 CPUs). Both terminated.

## c9g.large (`kdl-c9g.large.txt`)
| Line | Arm | Mode | Result |
|---|---|---|---|
| 2 | stock | sem | panic, round 1 |
| 73 | trunk | sem | panic, round 1 |
| 144 | trunk | mutex | panic, round 1 |
| 215 | trunk | profiler | panic, round 1 |
| 288 | trunk | pwrite | no panic; deadlock at rounds 21-30, KDL entered by hand for the stacks |
| 381 | trunk | mlock | panic, rounds 1-10 (an SSM command queued behind the deadlock, re-delivered after the reboot) |
| 450 | trunk | mlock | panic, rounds 1-10 |
| 519 | trunk | rawread | panic, rounds 1-10 |
| 588 | trunk | sem | panic, round 1 (repeat: a kernel install had failed) |
| 659 | fix | sem | panic, round 1 |
| 730 | fix | mutex | panic, round 1 |
| 801 | fix | profiler | panic, round 1 |
| 872 | fix | mlock | panic, rounds 1-10 |
| 941 | fix | rawread | panic, rounds 1-10 |
| 1011 | fix | pwrite | panic, rounds 11-20 |
| 1081 | fix | pwrite | panic, rounds 11-20; writer stacks follow (`bt 428`: `cache_io` -> `lock_memory_etc`) |

## c9g.metal-48xl (`kdl-c9g.metal-48xl.txt`)
| Line | Arm | Mode | Result |
|---|---|---|---|
| 3 | trunk | sem | panic, round 1 |
| 74 | trunk | mutex | panic, round 1 |
| 145 | trunk | mlock | panic, rounds 1-10 |
| 214 | trunk | rawread | panic, rounds 1-10 |
| 283 | trunk | sem | panic, round 1 (repeat: a kernel install had failed) |
| 354 | fix | sem | panic, round 1 |
| 425 | fix | mlock | panic, rounds 1-10 |
| 494 | fix | rawread | panic, rounds 1-10 |
| 565 | fix | pwrite | panic, rounds 41-50 |
