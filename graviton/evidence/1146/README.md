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

## Live acceptance at head `30b5c0c6e1` (after the independent review's SHIP)

The run used one box: c9g.8xlarge `i-0853f108fb67fe93a` (32 vCPUs, canonical
`ami-02db26ca181636cd2`, now terminated). The `bfs` was built from this head
(sha256 `ad4b0872…`) and preloaded as above. The trunk arm then ran on the
same box after the override was removed and the box rebooted (`listimage`:
16 @ `0x…2360000` on the fix, 47 @ `0x…2124000` on trunk).

| Run | trunk | fix |
|---|---|---|
| `pwrite1146 300 8 64 256` | — | **0/300** |
| `pwrite1146 50 10 5 8192` (aws-cli shape: 10 threads x 8 MiB parts) | — | **0/50** |
| `pwrite1146 20 8 64 256 1` (prealloc control) | — | 0/20 |
| aws-cli 2.44.0 `s3 cp` (CRT), 4 loops x 25, dirty-page pressure (`cploop-pressure.sh`) | **6/100** damaged; 3 have the issue's exact hole `(16777216, 8388608)` | **0/100** |
| checkfs, before and after each arm | `0 not allocated, 0 already set, 1 could be freed` | the same |

On the fix arm, the checkfs taken after the 370 `pwrite1146` rounds is the
"before" of `accept-30b5c0c6e1-fix-awscli.txt`. The first aws-cli section of
`accept-30b5c0c6e1-fix-pwrite-checkfs.txt` is invalid: the canonical AMI has
no aws-cli, so every copy failed to run. The log marks this, and the rerun
installed `aws_cli` first.

Two gaps in these logs come from the scripts as they ran:

- `accept-30b5c0c6e1-fix-awscli.txt` does not record which `bfs` was loaded.
  It has no `listimage` line and no sha256, unlike the trunk log. It is the
  fix arm because it ran in the same boot as
  `accept-30b5c0c6e1-fix-pwrite-checkfs.txt`, whose `listimage` shows the
  override (16 @ `0x…2360000`, sha256 `ad4b0872…`). The trunk arm came after
  the reboot.
- `accept-30b5c0c6e1-fix-pwrite-checkfs.txt` used `checkfs -c /boot | tail -6`.
  That prints only block-run totals, not the `not allocated / already set /
  could be freed` lines. The pwrite arm's clean "after" is the "before" of
  `accept-30b5c0c6e1-fix-awscli.txt`.

The committed scripts were fixed after the run (#1274 item 6), so the logs
above are from the earlier versions:

- On the box, the pressure loop was named `cploop-p.sh`. Both scripts now call
  it by its committed name, `cploop-pressure.sh`, so they run as committed.
- `accept-ab.sh` now prints `listimage 1 | grep " bfs"` and the sha256 of the
  override, as the trunk log does.
- `accept-run.sh` now uses `accept-ab.sh`'s checkfs grep, which keeps the
  clean lines.
