# #1146 evidence: BFS gap fill overwrites concurrent writes

Boxes: canonical `ami-02db26ca181636cd2` (hrev59996), us-east-2.

- c9g.2xlarge `i-0b9ac64afc9ec0886`: the `pwrite1146` runs and the step-wise
  checkfs runs.
- c9g.8xlarge `i-04c8dbd00bb8dd5ab`: the aws-cli runs, which are filed under
  `graviton/evidence/1254/`.

Both boxes are terminated.

The fixed `bfs` was cross-built with `jam -q bfs`. Its sha256 is
`2bebbc33894e58adb0922430b49715862f6feb7fa13f440ab089222f5f8813ee`; trunk's is
`6d1fcf68…`. It was preloaded from
`/boot/home/config/non-packaged/add-ons/kernel/boot/bfs`, the same override path
PR #910 used. The loader preloads that directory after the system one, puts each
image at the head of the list, and the kernel keeps the first module of each
name. The syslog shows `Duplicate module name (file_systems/bfs/v1) detected...
ignoring new one`, and `listimage` shows `bfs` at a different id and address
(16 @ `0x…2360000`, against 47 @ `0x…2124000` on trunk). The A/B arms ran on the
same box: the override was removed, the box rebooted, and the same binary was
run again.

| Run | trunk | fix |
|---|---|---|
| `pwrite1146 30 8 64 256` (8 threads, 64 x 256 KiB) | **27/30** rounds lost data | 0/30 |
| `pwrite1146 50 8 64 256` (second trunk boot) | **43/50** | 0/50 |
| `pwrite1146 5 10 8 8192` (aws-cli shape: 10 x 8 MiB parts) | **2/5**, whole 8 MiB parts zero | 0/5 (0/20 at 32 parts) |
| `pwrite1146 ... prealloc=1` (ftruncate first, the control) | 0/10 | 0/10 |
| `steps.sh` (200+100+100+20+50 rounds, checkfs after each) | **kernel PANIC** `VMCache::InsertPage(): there's already page ...` from `Inode::FillGapWithZeros` | every step 0 lost, checkfs `0 not allocated, 0 already set, 1 could be freed` throughout, the same count as trunk's baseline |

In every damaged chunk on trunk, every word reads zero, and the file size is
right. That is the issue's signature.

The panic is a second symptom of the same race. The unlocked gap fill and a
concurrent write into the gap both insert a page at one cache offset. See
`trunk-kdl-console.txt`.

Files:

- `trunk-runs.txt` and `fix-runs.txt`: the runs above, as printed.
- `fix-steps.txt`: the step-wise run on the fix.
- `trunk-kdl-console.txt`: the console around the trunk panic.
