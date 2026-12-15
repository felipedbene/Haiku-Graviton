<!-- Copyright (c) 2026 Amazon.com and Affiliates. -->
<!-- SPDX-License-Identifier: CC-BY-4.0 -->

# #1203 — CRT vs classic large-download A/B (interleaved, matched conditions)

Settles one measurement question: is the AWS CRT transfer client slower than the
classic transfer client for large (2 GiB) single-object downloads on DeBeOS/Haiku
arm64, and by how much. Prior figures for this were contradictory (CRT 2 GiB
download recorded at 43.8–74.2 s across runs, classic at 35.9–37.3 s) because no
run measured the two clients back-to-back under matched conditions, some used
best-of-N, and at least one box was degrading while being measured.

## Verdict: (a) CRT is reliably slower than classic for large downloads

On `aws_cli-2.44.0-3` (the shipped build carrying the POLLOUT-wakeup fix,
`aws-c-io@be485e4`), CRT is **~1.66× the classic wall-clock** for a 2 GiB
download — a **median gap of ~21 s (52.9 s vs 32.0 s)**. The gap exceeds the full
run-to-run spread of either client, and the two distributions **do not overlap**:
the slowest classic run (36.1 s) is still 7.2 s faster than the fastest CRT run
(43.3 s), across 20 interleaved runs spanning a reboot.

The gap is **throughput, not CPU**. The POLLOUT fix is confirmed present in the
shipped binary: CRT download system CPU is ~5 s/run (comparable to classic's
~6 s), not the pre-fix ~54 s. CRT is slower in wall-clock despite spending *less*
user CPU than classic, so the residual gap sits in the data path (read window /
part scheduling), outside the event loop — consistent with the CRT client log's
`initial_read_window=0`, `ideal_connection_count=25`, optimal range size 32 MiB.

## Method

- One fixed 2 GiB source object, same for every run:
  `s3://haiku-graviton-668984504585-us-east-2/scratch/1203-ab/src2g.bin`
  (2 147 483 648 B, sha256 `59a3c5a7…c662a0ba`). Deleted at end of experiment.
- Box `i-0be4ce58b13aebf1b` (c7g.large, us-east-2), `aws_cli-2.44.0-3` installed
  from the hpkg. Rebooted before each block to clear memory/writeback pressure.
- Client selected explicitly per run via `AWS_CONFIG_FILE` →
  `[default].s3.preferred_transfer_client = crt | classic` (no `~/.aws/config`;
  packaged default not relied on). Verified active once per client with `--debug`
  — see `client-active-proof.txt`.
- **Interleaved** CRT/classic within each block (order flipped on even rounds so
  neither client is systematically first), so any drift in network, temperature
  or memory pressure hits both clients equally. Never batched.
- Fresh destination file per run, deleted immediately after measurement.
- Wall clock via `time.monotonic()`; user/system CPU via
  `resource.getrusage(RUSAGE_CHILDREN)` deltas around the child. Harness:
  `driver.py`. Raw data: `results.tsv`.
- Integrity: sha256 round-trip on the first run of each client in each block
  (4 checks, all `SHA_OK`).
- 10 runs per client (2 blocks × 5), reboot between blocks.

## Per-run data, in execution order (reboot boundary marked)

Block A — fresh boot:

| # | client  | wall s | user s | sys s | integrity |
|--:|---------|-------:|-------:|------:|-----------|
| 1 | crt     | 43.309 | 4.844  | 5.064 | SHA_OK |
| 2 | classic | 28.945 | 8.628  | 6.435 | SHA_OK |
| 3 | classic | 29.013 | 9.062  | 6.449 | - |
| 4 | crt     | 47.204 | 4.852  | 4.995 | - |
| 5 | crt     | 52.455 | 4.853  | 5.009 | - |
| 6 | classic | 33.138 | 8.533  | 5.891 | - |
| 7 | classic | 31.761 | 8.490  | 5.255 | - |
| 8 | crt     | 58.142 | 4.832  | 4.989 | - |
| 9 | crt     | 60.672 | 4.862  | 5.627 | - |
| 10| classic | 36.119 | 8.620  | 6.209 | - |

=== reboot (`aws ec2 reboot-instances`) ===

Block B — fresh boot:

| # | client  | wall s | user s | sys s | integrity |
|--:|---------|-------:|-------:|------:|-----------|
| 1 | crt     | 44.223 | 4.881  | 5.396 | SHA_OK |
| 2 | classic | 27.327 | 8.850  | 6.403 | SHA_OK |
| 3 | classic | 29.639 | 8.766  | 6.020 | - |
| 4 | crt     | 46.867 | 4.829  | 4.802 | - |
| 5 | crt     | 53.403 | 4.876  | 5.604 | - |
| 6 | classic | 34.543 | 8.830  | 5.998 | - |
| 7 | classic | 32.168 | 9.098  | 6.205 | - |
| 8 | crt     | 57.519 | 4.890  | 5.584 | - |
| 9 | crt     | 60.423 | 4.872  | 5.674 | - |
| 10| classic | 36.089 | 8.885  | 6.019 | - |

All 20 runs: rc=0, size 2 147 483 648 B. No run discarded.

## Statistics (wall clock, s)

| client  | n | min | median | mean | max | pop. stdev | spread |
|---------|--:|----:|-------:|-----:|----:|-----------:|-------:|
| CRT     | 10| 43.309 | 52.929 | 52.422 | 60.672 | 6.325 | 17.363 |
| classic | 10| 27.327 | 31.965 | 31.874 | 36.119 | 2.950 |  8.792 |

- Median gap: **20.965 s**. Median ratio: **1.656×**.
- Separation (min CRT − max classic): **+7.190 s** → distributions do not overlap.
- System CPU: CRT 4.8–5.7 s, classic 5.3–6.4 s (comparable; POLLOUT fix present).
- User CPU: CRT ~4.85 s, classic ~8.6–9.1 s (classic does more CPU, finishes sooner).

## Why the CRT spread looks wide: deterministic within-block drift

Both clients slow down monotonically across a block as the box accumulates
memory/writeback pressure (console shows `page writer: quota wait timed out`,
climbing `slab memory manager: created area`, `vnode … is busy!`). The drift is
**the same in both blocks** and resets to the low end after the reboot:

| round | A crt | B crt | A classic | B classic | A ratio | B ratio |
|------:|------:|------:|----------:|----------:|--------:|--------:|
| 1 | 43.3 | 44.2 | 28.9 | 27.3 | 1.50 | 1.62 |
| 2 | 47.2 | 46.9 | 29.0 | 29.6 | 1.63 | 1.58 |
| 3 | 52.5 | 53.4 | 33.1 | 34.5 | 1.58 | 1.55 |
| 4 | 58.1 | 57.5 | 31.8 | 32.2 | 1.83 | 1.79 |
| 5 | 60.7 | 60.4 | 36.1 | 36.1 | 1.68 | 1.67 |

The CRT/classic ratio stays in 1.50–1.83 regardless of where in the block the pair
runs. Because the runs are interleaved, the drift inflates both clients equally
and cancels in the comparison. The wide CRT spread is this drift, not measurement
noise in the client — the per-position values reproduce within ~2 s across the
reboot. This is exactly the artifact that produced the earlier contradictory
single-client numbers (a CRT run late in a hot block reads ~60 s; early, ~43 s).

## Box health

Box stayed `ok/ok` on EC2 status checks through both blocks; no ENA watchdog
device reset or `vm_page_allocate_page_run` failure (#1226) occurred. Rebooting
before each block kept the pressure bounded. The box was left **running**.

## Recommendation on the packaged `preferred_transfer_client = crt` default

**Keep CRT as the packaged default.** The default is chosen for the publish path,
which moves one hpkg-sized object (~34 MiB) plus many small index files, and CRT
clearly wins the many-small-files case (500 × 128 KiB: 2.92/4.00 s vs classic
5.17/5.07 s). This A/B does not touch that conclusion; it quantifies a known,
separate weakness — large single-object **downloads**, where CRT is ~1.66× slower.

The publish path is not download-heavy on large objects, so the default serves it
well. For a large/download-heavy workload, classic is one config line faster
(`aws configure set s3.preferred_transfer_client classic`, or `AWS_CONFIG_FILE`
as used here) and should be documented as the override. No default change is
warranted by these numbers alone; closing the residual download gap is a
throughput fix in the CRT read-window/part-scheduling path, tracked separately.

## Not measured / limits

- Only the 2 GiB size was run to completion (10×/client). The optional 512 MiB
  scaling pass was not run: the primary result is unambiguous and the box's
  per-block drift makes a second size on the same box add noise, not signal.
- Single box, single AZ, single object placement. The *relative* result is robust
  (interleaved, reproduced across a reboot); absolute seconds are specific to this
  c7g.large and its network on 2026-12-15.
- CRT's internal throughput knobs (`target_bandwidth`, read-window sizing) were
  left at package defaults; tuning them is the remediation path, not measured here.
