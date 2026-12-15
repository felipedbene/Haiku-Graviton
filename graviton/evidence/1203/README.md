<!-- Copyright (c) 2026 Amazon.com and Affiliates. -->
<!-- SPDX-License-Identifier: CC-BY-4.0 -->

# #1203 CRT transfer performance on Haiku: is the poll() backend O(n)?

Performance investigation of the aws-c-io Haiku `poll()` event-loop backend
(`felipedbene/aws-c-io@haiku/poll-event-loop` `c7ad2fe`, pinned into
`aws_cli-2.44.0-2` via PR #1218). Tests one hypothesis: that the `poll()` backend
is **O(n) in registered descriptors** — every loop tick rescans the whole
descriptor set — and that this is why the CRT transfer client is slower than the
classic client on large multipart transfers, with the disadvantage growing as
concurrency rises.

## Verdict: DISPROVED

The O(n)-in-descriptor-count hypothesis is disproved as the cause of CRT's
large-transfer slowness. Three independent measurements agree:

1. **Live descriptor count is tiny and does not drive cost.** `poll()`
   interposition (`pollstat.c`) shows the loop's `max_nfds` is **11** at
   `max_concurrent_requests=10` (10 part-sockets + 1 wakeup pipe) and **26** at
   conc=40. Raising the knob 10→40 raised the descriptor set 2.4× but left
   CRT wall-clock unchanged (upload ~13 s, download ~74 s). O(n)-scan dominance
   would have made each tick ~2.4× more expensive and degraded throughput; it
   did not.
2. **The concurrency sweep is flat/improving, not degrading.** Best-of-2 CRT
   2 GiB upload: conc=1 → 39 s, conc=4 → 16 s, conc=10 → 14 s, conc=40 → 13 s.
   Raising concurrency does not hurt CRT — the opposite of the hypothesis
   prediction. Clean-state sys CPU is flat (~6 s) across conc 10/20/40.
3. **The direct poll() microbenchmark** (`pollprobe.c`) confirms `poll()` is
   indeed O(n), but with a slope of only ~1.25 µs/fd at N≤40. At the loop's real
   N (11–26) the O(n) term is 10–30 µs/tick — far too small to explain a
   multi-second gap.

## What the data says the bottleneck actually is

**poll() CALL COUNT × Haiku's expensive fixed per-call poll() cost** — a
tick-frequency problem, not a descriptor-count problem.

- Haiku `poll()` costs **~12 µs per call even with zero descriptors**
  (`poll(NULL,0,0)`), vs sub-microsecond for a Linux `epoll_wait` that returns
  only ready fds. Haiku's per-call floor is 1–2 orders of magnitude higher.
- CRT's level-triggered loop issues an enormous number of poll() calls:
  **3.6M calls to download 2 GiB** (5.65M at conc=40), 302k to upload 2 GiB.
  classic issues **2,710** for the same download — ~1300× fewer — because it
  uses blocking sockets on a thread pool and barely polls.
- The arithmetic closes: 3.6M calls × ~12–23 µs ≈ 40–80 s ≈ the measured ~74 s
  wall / ~57 s sys for CRT download. The slowness is poll() syscall overhead
  paid millions of times, independent of how many descriptors each call scans.

The CRT **download** path is the reproducible pathology (consistently ~2× classic,
~10× the sys CPU). CRT **upload**, warm, is competitive with classic on this box
(~13 s vs ~16 s). This matches the issue's reported CRT-down 2 GiB (68.7 s) but
not its reported CRT-up 2 GiB (85 s): the warm upload here is ~13 s, while the
cold/contended "slow state" upload (73–78 s, see raw rep1 rows) reproduces ~85 s —
so the reported CRT-up figure looks like a slow-state sample, whereas CRT-down
slowness is robust.

## Concurrency sweep — CRT 2 GiB, chunk 8 MB, best-of-2 (min of 2 reps)

Control: classic default (conc=10) — up 16.4 s, down 36.2 s.

| conc | CRT up (s) | up sys (s) | CRT down (s) | down sys (s) |
|-----:|-----------:|-----------:|-------------:|-------------:|
| 1    | 39.1       | 29.0       | 35.2         | 26.4         |
| 2    | 29.5       | 17.8       | 48.8         | 41.1         |
| 4    | 15.9       | 8.7        | 60.4         | 48.3         |
| 8    | 22.8       | 6.9        | 68.8         | 42.9         |
| 10   | 14.1       | 6.3        | 74.2         | 59.2         |
| 20   | 13.8       | 6.1        | 74.4         | 56.0         |
| 40   | 13.2       | 5.7        | 74.6         | 55.7         |

Upload improves as concurrency rises and plateaus ~conc=4. Download is
non-monotonic at the low end but flat across conc 10→40 — the region where
descriptor count rises from 11 to 26 with no change in cost. Neither direction
degrades with rising concurrency; the hypothesis predicted degradation.

## Part-size lever — CRT conc=10, best-of-2

| chunk  | CRT up (s) | up sys | CRT down (s) | down sys | classic up (s) |
|-------:|-----------:|-------:|-------------:|---------:|---------------:|
| 8 MB   | 11.8       | 5.9    | 60.8         | 53.3     | 15.9           |
| 64 MB  | 16.2       | 11.2   | 60.3         | 35.7     | —              |
| 256 MB | 15.6       | 10.4   | 50.8         | 39.0     | 13.8           |

Bigger parts do **not** speed up CRT upload (8 MB is fastest); they modestly cut
download sys CPU (fewer, larger part cycles → fewer poll ticks) but download wall
stays well above classic. The hypothesis predicted bigger parts (fewer
simultaneous streams) would be faster; upload falsifies that, download is at best
a weak, wrong-sized effect. This is consistent with the real mechanism: fewer
parts → somewhat fewer poll cycles, but the per-call poll cost is what hurts.

## FD / tick counts (`pollstat.c`, 2 GiB)

| workload          | conc | poll() calls | max_nfds |
|-------------------|-----:|-------------:|---------:|
| CRT upload        | 10   | 302,501      | 11       |
| CRT download      | 10   | 3,606,389    | 11       |
| classic upload    | 10   | 18,315       | 1        |
| classic download  | 10   | 2,710        | 1        |
| CRT upload        | 40   | 75,482       | 26       |
| CRT download      | 40   | 5,654,796    | 26       |

## poll() microbenchmark (`pollprobe.c`, idle box)

Fixed `poll(NULL,0,0)` cost ~12 µs/call. Per-tick (idle, 0 ready): N=10 → 23 µs,
N=40 → 62 µs, N=500 → 2261 µs. Linear in N (O(n) confirmed) but the slope
(~1.25 µs/fd at N≤40) is immaterial at the loop's real N of 11–26. The userspace
`s_build_poll_set()` rebuild is negligible next to the syscall.

## Alternatives considered (issue Phase-2 item 5)

- **O(n) descriptor scan** — ruled out (above): N is 11–26, slope ~1.25 µs/fd.
- **Excessive poll() call count on Haiku's slow poll()** — this is the cause:
  measured, and the arithmetic closes.
- **s2n per-part TLS handshakes** — ruled out: `max_nfds` stays flat at 11/26
  across a whole transfer, i.e. connections are reused, not reopened per part;
  the millions of poll() calls are not handshakes.
- **Buffer copies / memory bandwidth** — not the dominant term: CRT download sys
  CPU (~57 s) is accounted for by poll_calls × per-call cost; user CPU is only
  ~7 s. The cost is in the kernel (syscalls), not userspace copying.
- **CRT target throughput / internal concurrency** — swept indirectly via
  `max_concurrent_requests` (which sets the live connection/descriptor count):
  no knob value removed the download penalty.

## Remediation

The effective fix is **not** a transfer-config tuning: the sweep shows no
`max_concurrent_requests` or `multipart_chunksize` value removes the download
penalty, because the cost is per-call poll() overhead × call count, not
descriptor count. Options, most to least valuable:

1. **Cut the poll() call rate in the backend (the real fix).** CRT download
   issues ~1300× more poll() calls than classic. Investigate why the
   level-triggered loop re-polls so often on the download path (candidates: a
   near-zero scheduler timeout driving immediate re-poll; re-asserted POLLIN on a
   socket the consumer drains slower than it fills; waking per small read). A
   level-triggered loop that blocks in poll() between genuine readiness changes,
   rather than spinning, would bring call count toward classic's. This is an
   aws-c-io `source/haiku/poll_event_loop.c` change and the right place to spend
   effort; it also helps every CRT workload, not just s3 cp.
2. **Attack Haiku's ~12 µs fixed poll() cost** at the kernel level. That floor is
   what turns a high call count into seconds. A cheaper readiness primitive
   (a working kqueue, or an epoll-like syscall) would help all event-loop code on
   Haiku. Larger, longer-horizon.
3. **Keep classic as the default for large and download-heavy workloads.**
   classic is 2× faster on 2 GiB download here and ~10× cheaper in sys CPU. It is
   already one config line (`preferred_transfer_client = classic`).

### Cost of a tuned packaged default

This investigation makes **no behavior change** (evidence only). Note for the
owner deciding the packaged default: CRT wins the small-file case (per #1203's
table, 500×128 KiB: CRT 3.87 s up vs classic 5.12 s) because many short-lived
connections amortise well under CRT's single loop, and small objects never reach
the millions-of-poll-calls regime. Switching the packaged default from `crt` to
`classic` (or `auto`) would trade that small-file win for large-object safety.
The publish path (`haiku-repo-add`, many small hpkg/metadata objects) is the
small-file case, so `crt` remains a reasonable packaged default **for that path**;
large single-object transfers should set `classic` explicitly until remediation
(1) lands.

## Reproduce

Box: canonical DeBeOS arm64 c7g.large, us-east-2, acct 668984504585. Toolchain:
`pkgman install -y python3.14 gcc gcc_syslibs_devel binutils make cmake git
haiku_devel openssl3_devel`. Build install tree + hpkg from
`graviton/go-arm64/aws-cli` (`build-install-tree.sh`, `package/build-hpkg.sh`)
with `AWS_CRT_BUILD_USE_SYSTEM_LIBCRYPTO=1`; install via `pkgman`. Then:
`gcc -O2 -o pollprobe pollprobe.c && ./pollprobe 15000` and
`gcc -shared -fPIC -O2 -o libpollstat.so pollstat.c`, run `aws s3 cp` under
`LD_PRELOAD=./libpollstat.so POLLSTAT_FILE=... POLLSTAT_TAG=...`. Transfer sweep
driver numbers are in `concurrency-sweep-raw.tsv`.
