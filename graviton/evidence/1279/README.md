# #1279 / PR #1281 live acceptance (file cache races)

Run on 2026-12-17, us-east-2, AMI ami-0301c8dd88ca14cbf (haiku-oven-1797447477).
Each box ran every arm in turn: the same instance, the same directory (`/boot/home/t1281`)
and the same file sizes. Only `kernel_arm64` changed between arms, and in pass 2 the bfs add-on changed as well.

| Box | Instance | CPUs |
|---|---|---|
| c9g.large (Nitro, EL1) | i-0cc2ca399c462eb87 | 2 |
| c9g.metal-48xl (metal, EL2) | i-08c85a526cadfe212 | 192 Neoverse-V3 |

Both instances are terminated.

## Arms

| Arm | Built from | kernel_arm64 sha256 |
|---|---|---|
| trunk | origin/graviton ecea28340e | 50ae5b1894a7cd61b46c04ff36107bd88033b867a311314cff32b2bff1ec3730 |
| fix | PR head c003795c60 | 83e687cacb898289547a1e186174a993b81bd4d9647859f47d6bb05a1469e417 |
| mutA | fix + [mutA.diff](mutA.diff): adds back trunk's unlock/WaitIfOverQuota before the pending range is satisfied | bcb996bbaae43facbf9124bafc56519c552981947b1de676f699015ca1e6967d |
| mutB | fix + [mutB.diff](mutB.diff): never takes the failed-copy path in write_to_cache | 6d8b137220c618d09fe4459aa6d450863f23c9a61e38535a19383263946a33cc |
| mutC | fix + [mutC.diff](mutC.diff): the 128 KiB retry loop runs one pass only | 223aff4a290671ce8c5fe1feccc387b7d6c14424fe77a3a697402413d517e1a2 |

The AMI's bfs predates #1271 (the #1146 BFS fix), so pwrite1146 loses data on every kernel there.
Pass 2 therefore also swaps in trunk bfs, built with `jam -q bfs` at ecea28340e.
Its sha256 is ad4b0872ec55eadf365f632a2fe756a076f91dd0c01137c868a2b0c401e15982.

Method:
- [repack.sh](repack.sh) / [repack2.sh](repack2.sh) swap the files inside `haiku-r1~beta6_hrev59996-1-arm64.hpkg`, using the same method as `graviton/evidence/1167`.
- The arm is then rebooted.
- [tests.sh](tests.sh) / [tests2.sh](tests2.sh) run the tests. Each test result is synced to disk before the next test starts.
- [drive.sh](drive.sh) / [drive2.sh](drive2.sh) detect KDL. On a KDL they save the console with `\r` and escape bytes stripped, reboot, and resume at the next step.
- The tests are `graviton/scripts/cacherace1279.c` (this PR), `readgap1275.c` and `pwrite1146.c`, compiled on the box.

## Main pass (AMI bfs)

| Test | trunk large | trunk metal | fix large | fix metal | mutA large / metal | mutB large / metal |
|---|---|---|---|---|---|---|
| self 512 MiB | FAIL, 65798144 bad words | FAIL, 65798144 | PASS, 0 | PASS, 0 | PASS / PASS | FAIL / FAIL |
| shortcount | FAIL (32768 vs 16384) | FAIL | PASS | PASS | PASS / PASS | FAIL / FAIL |
| unmapped 256 KiB | FAIL, 2 full successes, 32268 poison words | FAIL, 2, 26124 | PASS (EFAULT) | PASS | PASS / PASS | FAIL / FAIL |
| truncate 30 s (16 / 48 readers) | PASS | PASS | PASS | PASS | PASS / PASS | PASS / PASS |
| writers 30 s (8 / 32 writers) | **PANIC** InsertPage | **PANIC** InsertPage | PASS | PASS | **PANIC** / **PANIC** | PASS / PASS |
| racedet (stress mode; 16 / 48 readers) | PASS | PASS | PASS | PASS | PASS / PASS | PASS / PASS |
| readgap 512 MiB mode 2 | 0 reads (no signal) | 0 reads | 0 reads | 0 reads | 0 reads | 0 reads |
| pwrite1146 16 threads, AMI bfs | 15/30 lost | 28/30 | 12/30 | 29/30 | 20/30 / 29/30 | 15/30 / 28/30 |

The main-pass pwrite1146 losses come from the AMI's pre-#1271 bfs. They appear on every arm and are not a regression.

Logs: `c9g-{large,metal}-{trunk,fix,mutA,mutB}.txt`.
Consoles: `c9g-*-console-*.txt`. Each panic is `VMCache::InsertPage(): there's already page ...` from `write_to_cache` / `do_cache_io`.

## Pass 2 (trunk bfs)

| Test | trunk large | fix large | trunk metal | fix metal |
|---|---|---|---|---|
| pwrite1146 30 x 16 threads x 64 x 256 KiB | 0/30 lost | 0/30 | 0/30 | 0/30 |
| pwrite1146 aws-cli shape 5 x 10 x 8 x 8 MiB | 0/5 | 0/5 | 0/5 | 0/5 |
| readgap 64 MiB mode 2, 20 rounds | 1/20 leaked, no panic | 1/20 leaked, no panic | **PANIC** InsertPage via bfs FillGapWithZeros -> cache_io | 1/20 leaked, no panic |
| readgap 512 MiB mode 2, 5 rounds | 0 reads | 1/5 leaked, 4006 reads, no panic | 0 reads | 0 reads, no panic |
| racedet (stress mode) | PASS | PASS | PASS | PASS |

The readgap leaks are the #1275 BFS stale-data bug, which is out of scope for this PR. They show up on both kernels.
The metal trunk panic is in `pass2-c9g-metal-console-trunk-184407.txt`.
Logs: `pass2-c9g-*-arm-*.txt`.

## `self` write sizes (delta review point 1)
`self` takes a write size, and a short or failed write now counts as FAIL.

This run used a fresh c9g.large, i-05e8dc3f3617e8f40, now terminated, with the AMI bfs.
- One instance ran all three arms.
- Each size used its own uncached 512 MiB `self.dat` (prepared, then reboot).
- Scripts: [repack-r3.sh](repack-r3.sh), [tests-r3.sh](tests-r3.sh), [drive-r3.sh](drive-r3.sh).
- Logs: `self-sizes-c9g-large-{trunk,fix,mutC}.txt`.

| `self` 512 MiB | trunk | fix | mutC |
|---|---|---|---|
| 128 KiB writes | FAIL, 65798144 bad words | PASS | PASS |
| 1024 KiB writes | FAIL, 65798144 bad words | PASS | FAIL, 512 of 512 writes short, 0 bad words |
| 300 KiB writes (the last one 176 KiB) | FAIL, 65798144 bad words | PASS | FAIL, 1748 of 1748 writes short, 0 bad words |

mutC is caught only by the short-write count. With one retry pass the data stays intact, because the write simply stops after 128 KiB. A test that checked only the data could not tell mutC from the fix.

## Not shown

- `racedet` is a stress mode only: it has not failed on any kernel, trunk included, so its PASS proves nothing. The `writers` race is reproduced only by the random `writers` mode and by the readgap mode-2 panic.
- `truncate` passes on trunk. It is a stress test for the busy_io check and does not prove that check.

## Boot

The first boot of the fix arm on metal hung: `launch_daemon: env script "/system/boot/SetupEnvironment": timed out` (`c9g-metal-console-fix-boot-hang.txt`).
It booted after a stop/start (`c9g-metal-console-fix-after-hardreboot.txt`).
The [drive3.sh](drive3.sh) A/B of 3 reboots per arm is below.

[boot-ab-c9g-metal.log](boot-ab-c9g-metal.log) has 3 reboots per arm with the AMI bfs.
- trunk: up after 275, 274 and 279 s.
- fix: up after 285, 335 and 286 s.

None of the six boots logged a `SetupEnvironment` timeout. The hang was not reproduced in 3 further boots with the fix kernel; its rate is unknown. It is tracked in #1288.
