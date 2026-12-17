# #1275 evidence: a read of a growing BFS file returns deleted files' data

Box: c9g.large `i-052ebab155f6ef4f2` (Graviton5, 2 vCPUs, 4 GiB), canonical
`ami-02db26ca181636cd2` (hrev59996), 60 GiB root, us-east-2. It is now terminated.
`gcc` was installed with `pkgman`, because the canonical image has no compiler.

The fixed `bfs` was cross-built from this branch with `jam -q bfs` (sha256
`91195f62…`). It was preloaded from
`/boot/home/config/non-packaged/add-ons/kernel/boot/bfs`, the same override path
#1146 used. `listimage` shows the fix as image 16 @ `0x…2360000`, and trunk's
`bfs` as image 47 @ `0x…2124000`. The syslog shows `Duplicate module name
(file_systems/bfs/v1) detected... ignoring new one`. Both arms ran on the same
box. Between arms the override was installed or removed, and the box was
rebooted.

`graviton/scripts/readgap1275.c` writes a 64 MiB (or 512 MiB) "poison" file in
which every word has a known pattern, syncs it and deletes it. It then grows a
new file while two threads read the new range. Any word that is not zero (or not
the written data, in mode 1) is a leak, and every leak seen here was the poison
pattern.

| Run (20 rounds unless noted) | trunk | fix |
|---|---|---|
| mode 1: `pwrite()` of 64 MiB at offset 0, a plain extending write with no gap | **20/20** rounds leaked (327680 poison words) | 0/20 (43218 reads) |
| mode 3: `ftruncate()` to 64 MiB, the `bfs_write_stat()` fill | **20/20** (327680) | 0/20 (17955 reads) |
| mode 0: 1-byte `pwrite()` at 64 MiB, the gap fill | **20/20** (327680) | 0/20 (21720 reads) |
| mode 0: 512 MiB gap, 5 rounds | **kernel PANIC** `VMCache::InsertPage(): there's already page` in `FillGapWithZeros` (`trunk-kdl-console.txt`, `trunk-gap512-kdl-console.txt`) | 0/5 |
| mode 2: readers fault the gap in through `mmap()` | **kernel PANIC**, the same one (`trunk-mmap-kdl-console.txt`). An earlier 10-round run with no panic leaked in 1/10 rounds | **kernel PANIC**, the same one (`fix-mmap-kdl-console.txt`). Not fixed by this change, see below |
| checkfs before and after the fix arm | `0 not allocated, 0 already set, 1 could be freed` | the same |
| `preadbench`, a cached 4 KiB `pread()`, 5 x 1M calls | 955 / 964 / 967 / 1076 / 2522 ns | 957 / 959 / 960 / 1551 / 1967 ns |
| `pwrite1146` 30 x (8 x 64 x 256 KiB) and 5 x (10 x 8 MiB), smoke test only | (#1146) | 0/30, 0/5 |

The panic is the reader's half of the race that #1146 saw between two writers. A
read of a gap page that the fill has not reached yet inserts that page into the
file cache. The fill's `write_to_cache()` then inserts its own page at the same
offset. With the fix, a `read()` waits for the fill, so this can no longer happen
through `read()`. A page fault on a mapping does not go through
`Inode::ReadAt()`, so it can still panic or leak. That is #1274 item 2's
territory.

The `preadbench` minimum and median are the same on both arms (955 against 957
ns, and 967 against 960 ns). The outliers come from the box and show up in both
arms.

Files:

- `run-arm.sh`, `bench-arm.sh`: the scripts for each arm, run from
  `/boot/home/t`.
- `preadbench.c`: the cached `pread()` cost probe.
- `trunk-arm.txt`, `fix-arm.txt`, `trunk-bench.txt`, `fix-bench.txt`,
  `fix-pwrite1146-smoke.txt`: the runs, as printed. `trunk-arm.txt` ends at
  mode 2 (`rc=255`) because that run panicked the box, and `trunk-bench.txt`
  ends the same way at the 512 MiB run.
- `*-kdl-console.txt`: the console from each panic.
