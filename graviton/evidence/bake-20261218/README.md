# Candidate canonical AMI from trunk `96ffad01a1` (2026-12-18)

Oven bake from trunk `96ffad01a1`. Since the 2026-12-17 candidate (`ami-0381cb49cd875bb5c`, trunk `845495bf78`), it adds
#1295 (parity: pool ETags before and after each sync, `--if-match` pool reads, the revendor record; this is its first
live run), #1297 (tests), #1289 (#1282 orphan wired pages), #1290 (#1287 truncate busy deadlock), #1304 (#1303
removed-vnode page discard), #1292 (#1275/#1279 BFS sparse-gap rework) and #1302 (evidence). The AMI is a candidate
only and has **not** been promoted. The maintainer promotes with `graviton/scripts/haiku-canonical promote <ami-id>`.

Result: **`ami-0fed2eac2fa3876b4`** (`haiku-oven-1797612749`, `debeos-revision=debeos-r70979-g96ffad01a1`,
`bake-path=native`, `candidate=true`, `oven=true`), perf gate **pass** (RX 4939.5 Mbps, TX 4960.6 Mbps, MTU 9001).
Tags: `20261218T1727Z_ami-0fed2eac2fa3876b4_tags.json`.

## 1. Pre-checks (2026-12-18T16:23Z)

- No bake was running: the last `haiku-oven-bake` execution (`650c9a37`, 12-17) and the last `haiku-graviton-bake`
  execution (12-11) had finished. `haiku-bake-lock status` said `UNLOCKED` for both pipelines.
- No issue labelled `type:blocker` was open.
- The pools are unchanged since 12-16 (newest objects: `amazon_ssm_agent-3.3.3270.0-11` 2026-12-16, trunk pool 91
  hpkgs, oven pool 92). `haiku-hpkg-provenance check-pool` against `96ffad01a1` (`20261218T1623Z_check-pool.log`;
  the `rc=` lines there are `tail`'s, so read the `ok:` / `FATAL:` lines):
  - Both pools: `amazon_ssm_agent-3.3.3270.0-11` ok, `debeos_cloudwatch-0.1.0-2` ok.
  - Oven pool: `aws_cli-2.44.0-3` still predates trunk's `-5`, as on 12-16 and 12-17. The bake does not stage it.
- Nothing was published to `hpkg-pool/` during the bake.

## 2. Oven bake

`haiku-oven-bake` execution **`fdeb6662-2a4c-47a2-9494-95baf1fc4d28`**, source `96ffad01a1`, every stage Succeeded
on the first attempt (`20261218T1624Z_oven-fdeb6662_pipeline-execution.log`): CrossBuild, NativeBake (builder
`ami-08d98825dd913c94c`, `NATIVE_BAKE_SECS` 1070), Parity, Register, Hardware_Perf_Gate.

### Parity gate (#1254, #1295) (`20261218T1645Z_oven-fdeb6662_parity.log`)

```
native-bake: pool digests: 92 hpkg(s) of s3://haikugravitonovenpipeline-workbucketf885502b-4hygknb3vxrw/hpkg-pool/, at the versions both bakes synced
  pool content (sha256 against --pool-sha256):
    A: 14 package(s) checked, 0 differ; 13 not in the pool
    B: 14 package(s) checked, 0 differ; 13 not in the pool
    rewritten by revendor and checked against its record: gcc_syslibs-13.3.0_2026_03_29_bootstrap-1-arm64.hpkg
  zero runs (>= 1048576 bytes, every package): A: 27 scanned, 0 with a run; B: 27 scanned, 0 with a run
  PASS: same file list, same package set and versions, same entry names in every hpkg, no zero run of 1048576 bytes or more in any hpkg, and every pool package matches the pool or, if revendor rewrote it, its record
  PARITY-RC 0
```

- **Pool ETags (#1295).** The `pool digests ... at the versions both bakes synced` line is printed only after
  `pool_digests()` (`graviton/scripts/haiku-native-bake-driver:665-693`) has found the native and CodeBuild ETag
  lists byte-identical (`cmp`) and has read every one of the 92 pool hpkgs with `get-object --if-match` on its
  ETag. Each bake also compares its own list before and after its sync and fails on any change
  (`haiku-native-image-bake:209-220`, `buildspecs/cross-build.yml`). Both did so without a failure: the
  CodeBuild log shows `pool etags: 92 hpkg(s)` for `pool.etags.before` and `pool.etags`, with no `changed while it
  was being synced` line. The native bake ended rc 0. Its sidecar `pool.etags` is byte-identical to a fresh
  `haiku-pool-etags` listing taken after Parity (`20261218T1655Z_oven-fdeb6662_pool-etags.log`, which also holds
  both sidecars).
- **Revendor record.** The native `revendored.sha256` lists 14 re-stamped packages (before and after digests).
  `gcc_syslibs` is the only pool package among them, and parity checked it against the record. On both test boxes the
  image's `gcc_syslibs` is the record's "after" digest and the pool file is its "before" digest (section 3).
- No `too large to inline` line in the parity log (0 matches).
- The action output is `PARITY=pass` (also `USERDATA_WATCHDOG=armed`).
- NativeBake's `RAW_S3_KEY` is
  `import/haiku-ec2-native-1797611134-haiku-oven-native-bake-7f036a1b-d64d-46eb-b85b-22b19ae5b52d.raw`.
  `Import_and_Register` registered that same key with no re-upload (`native raw already uploaded by the native bake
  ... (no upload)`, `20261218T1652Z_oven-fdeb6662_register.log`).

## 3. Test boxes from the candidate

Both boxes were launched with `haiku-launch --ami ami-0fed2eac2fa3876b4` (`ssm-instance-profile`, the Patch Group
tag set by the tool) and are now terminated. Scripts: `box-func.sh`, `pvre.sh`, `box-tests.sh` (part A),
`box-long.sh` (part B, started with `nohup` and polled) and `bootwatch.sh`. Both boxes run kernel `7a7ed64f65e3a164`
and bfs `8e09be082d8beeff` (sha256 prefixes, `_tests.log`).

The test tools were built from trunk's `graviton/scripts/` sources on a builder-AMI box (`i-052aa3266f0e7d00f`,
c9g.large, terminated), because the image has no compiler. They were staged in S3 and deleted afterwards. The source
and binary sha256s are in `20261218T1626Z_build-tools.log`. `setsize1278` is byte-identical to 12-17's (`5e0ab9cc…`).

### Functional checks

| check | c9g.large `i-04a1acac2f89c5dcf` | c9g.metal-48xl `i-02fa6646de1128b4c` |
|---|---|---|
| boot, sshd, SSM | SSM Online, 3.3.3270.0, Haiku; `sshd -D` running; `/dev` created 10 s after `LaunchTime` | same; `/dev` created 19 s after `LaunchTime` |
| baked agent | `amazon_ssm_agent-3.3.3270.0-11`, sha256 `425b6e42…6a6b` = pool | same |
| every pooled hpkg on the image vs pool (#1254) | 27 hpkgs: 13 MATCH, 13 not in the pool (built by the bake), `gcc_syslibs` = revendor record (pool = "before", image = "after"), 0 DIFF | identical result |
| PVRE `bdd14515` / Epoxy `16d79f59` | Success, COMPLIANT / Success, COMPLIANT; summary COMPLIANT 2 / 0 | the same |
| `AWS:Application` | 42 entries, incl. `amazon_ssm_agent 3.3.3270.0 release 11` (27 image packages plus `aws_cli` and its 15 dependencies, installed by part A before the inventory ran) | 42 |
| `AmazonCloudWatch-ManageAgent action=status` | Linux step ran the ctl: rc 1 "CloudWatch Agent not installed" (opt-in agent, as expected); Windows and MacOS skipped | same |

### Image tests

`aws_cli-2.44.0-5` was installed from green with `pkgman install aws_cli`. No `~/.aws/config` exists and
`AWS_CONFIG_FILE` is unset, so the packaged `preferred_transfer_client = crt` applies. The object is the 158087846-byte
`rust_bin` hpkg from the oven pool.

| test | c9g.large | c9g.metal-48xl |
|---|---|---|
| `checkfs -c /boot` before / after (full output in `_tests.log` / `_long.log`) | 484 nodes, 0 not allocated, 0 already set, 1 could be freed / 0, 0, 1 | 455 nodes, 0 / 0 / 1; after: 583 nodes, 0 / 0 / 1 |
| aws-cli `s3 cp` x5, default (CRT) client | **5/5 sha256 match** | **5/5 failed**: rc 255, `AWS_ERROR_SYS_CALL_FAILURE`, no file written (#1301 still open, `ulimit -n` 256) |
| aws-cli `s3 cp` x5, CRT with `ulimit -n 4096` | 5/5 match | 5/5 match |
| aws-cli `s3 cp` x5, classic client (`AWS_CONFIG_FILE` with `preferred_transfer_client = classic`) | 5/5 match | 5/5 match |
| `setsize1278 /boot/home/t 5 64 0` (#1278) | 0/5 rounds leaked, `RESULT: clean` | same |
| `fatmkdir1283.sh minimal` (#1283) | `SUMMARY: PASS` | same |
| `pwjournal1303 d 15 2048 8 8 0 0 1` (#1303; stall = one `write()` over 8 s) | **`RESULT stalls=0 rounds=15`**, longest write 4.84 s | **stalled, 2 of 2 runs**: `stalls=1 rounds=14` (10.05 s at 1128 MiB) and, re-run, `stalls=1 rounds=4` (15.91 s at 1368 MiB). See below |
| `readgap1275 d 5 256 2 <m> 1024`, modes 0-6 and 8 (no evict hook) (#1275, #1279) | 0 of 5 rounds leaked in every mode, 0 words leaked, 0 poison | same |
| `cacherace1279 unmapped d 256` (#1279) | PASS, 0 RAM-poison words, 0 other non-zero words | same |
| `wiredtrunc1282 sem d 20` / `mlock d 300` (#1282) | 20 rounds ok / 300 rounds ok, no panic | same |
| `faulttrunc1287 cold d 3 256 3072` (#1287) | 3 passes ok, 4937 shrinks, 429 slow (cold) touches in pass 3, no deadlock | not run (c9g.large is enough for this one: a 3 GiB evictor cannot empty the cache on this box) |

- `wiredtrunc1282 mlock` reports every `mlock()` call failing (`mlock calls 312734, failures 312734`), as it did in
  the #1282 and #1303 acceptance runs. The mode still runs its truncates, but this result says nothing about the
  `lock_memory` wire path. `sem` is the deterministic wired-page case.
- No `is busy!`, KDL or panic line is in any console capture (`metal-boots/*.console.txt`).

### pwjournal1303 on c9g.metal-48xl is #1305, not #1303

- The two stalls on the metal box last 10.05 s and 15.91 s, against 315-495 s for the #1303 cycle on trunk
  (`graviton/evidence/1303/acc/README.md`). Each round still finishes (26.4 s for 2 GiB).
- The serial console has **0** `is busy!` lines, the #1303 signature.
- It has one `page writer: quota wait timed out after 5000003 us` line per 5 s of stall. Run 1 has 2 timeouts (10.05 s)
  and run 2 has 3 more (timeouts 3-5, 15.91 s). The queue reached 228791 pages at about 58 us per page
  (`metal-boots/metal-boot2-reboot.console.txt`, captured after the re-run;
  `_pwjournal1303-rerun.log`).
- That is the open #1305 (multi-second `write()` stalls in the quota wait on c9g.metal-48xl during large appends,
  pre-existing). The #1303 acceptance's fixed kernel had the same stall once on this type (8.78 s). The evidence was
  added to #1305 as a comment. c9g.large ran 15 rounds without a stall.

### c9g.metal-48xl boots (#1288)

Each boot is timed from the EC2 call. A boot counts as up when an SSM command answers from that boot, judged by
`/dev` (devfs) having an mtime later than the call. The serial console was captured every time (`metal-boots/`,
with `\r` and escape bytes stripped). The launch watcher started about 100 s after `LaunchTime`, so for boot 1 only
the `/dev` time is a real boot time.

| boot | trigger | SSM answer from the new boot | `/dev` created | `SetupEnvironment timed out` | KDL / panic / hang |
|---|---|---|---|---|---|
| 1 | launch | by the first poll, +119 s (watcher started late; agent `LastPingDateTime` 31 s after `LaunchTime`) | +19 s after `LaunchTime` | no | no |
| 2 | `reboot-instances` | 276 s | +262 s | no | no |
| 3 | `reboot-instances` | 277 s | +259 s | no | no |
| 4 | `reboot-instances` | 281 s | +258 s | no | no |
| 5 | `reboot-instances` after writing and syncing 4 x 512 MiB (the #1288 trigger) | 275 s | +252 s | no | no |
| 6 | stop (274 s to `stopped`), then start | 25 s | +15 s | no | no |

- **#1288:** not seen in 6 boots (0 `SetupEnvironment timed out`, KDL or panic lines in any console).
- `checkfs -c /boot` after boot 6: 776 nodes, 0 not allocated, 0 already set, 1 could be freed
  (`metal-boots/metal-boot6-checkfs.log`).
- **Reboot timing:** 275-281 s per `reboot-instances`, the same as 12-17 (271-273 s) and the #1279 A/B (274-335 s).

## Resources

- Instances, all terminated: builder `i-052aa3266f0e7d00f` (c9g.large, builder AMI), `i-04a1acac2f89c5dcf` (c9g.large),
  `i-02fa6646de1128b4c` (c9g.metal-48xl).
- S3 `s3://haiku-graviton-668984504585-us-east-2/scratch/bake1218/` (tool sources and binaries): deleted.
- The candidate AMI `ami-0fed2eac2fa3876b4` and its snapshot are kept.

## Incidental observations

- **Metal `reboot-instances`.** About 4.5 min each again, matching 12-17 and the #1279 A/B. Not run down.
