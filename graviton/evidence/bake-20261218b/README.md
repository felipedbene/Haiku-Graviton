# Candidate canonical AMI from trunk `75805cc9b2` (2026-12-18, evening)

Oven bake from trunk `75805cc9b2`. Since the canonical AMI (`ami-0fed2eac2fa3876b4`, trunk `96ffad01a1`), it adds
#1307 (kernel default fd limit 256 -> 1024, and the raise-only helper in Tracker, FilePanel, Installer and
netfs_server), #1308 (`aws_cli-2.44.0-6`: the CRT loop cap and the `launch-aws` raise; it ships through green, not in
the image) and #1306 (evidence). The AMI is a candidate only and has **not** been promoted. The maintainer promotes
with `graviton/scripts/haiku-canonical promote <ami-id>`.

Result: **`ami-0729f8df76bc364e0`** (`haiku-oven-1797626876`, `debeos-revision=debeos-r70982-g75805cc9b2`,
`bake-path=native`, `candidate=true`, `oven=true`). The perf gate **passed**: RX 3285.4 Mbit/s (floor 3000), TX 5879.9
Mbit/s (floor 2000), MTU 9001. RX is lower than the 12-18 candidate's 4939.5 but above the floor.
Tags: `20261218T2106Z_ami-0729f8df76bc364e0_tags.json`.

**One c9g.metal-48xl boot out of 7 hung with the #1288 signature** (section 4). Everything else passed.

## 1. Pre-checks (2026-12-18T20:19Z)

- No bake was running. The last `haiku-oven-bake` execution (`fdeb6662`, 12-18 16:24Z) and the last
  `haiku-graviton-bake` execution (12-11) had finished. `haiku-bake-lock status` said `UNLOCKED` for both pipelines.
  This run took the oven lock (`bake1218b`) for the bake and released it after the perf gate.
- No issue labelled `type:blocker` was open.
- The pools are unchanged since 12-16: trunk pool 91 hpkgs, oven pool 92, newest object
  `amazon_ssm_agent-3.3.3270.0-11` (2026-12-16). `haiku-hpkg-provenance check-pool` against `75805cc9b2`
  (`20261218T2019Z_check-pool.log`):
  - Both pools: `amazon_ssm_agent-3.3.3270.0-11` ok, `debeos_cloudwatch-0.1.0-2` ok.
  - `aws_cli`: the trunk pool has none, and the oven pool's `aws_cli-2.44.0-3` predates trunk (as on 12-16, 12-17 and
    12-18). The bake does not stage it. The image gets `aws_cli` from green.
- Nothing was published to `hpkg-pool/` during the bake. The pool ETags are byte-identical to the 12-18 bake's.

## 2. Oven bake

`haiku-oven-bake` execution **`7484e8ec-5123-461f-940f-6f274cbb5c38`**, source `75805cc9b2`. Every stage Succeeded on
the first attempt (`20261218T2020Z_oven-7484e8ec_pipeline-execution.log`): CrossBuild, NativeBake (builder
`ami-08d98825dd913c94c`, `NATIVE_BAKE_SECS` 1074), Parity, Register and Hardware_Perf_Gate.

### Parity gate (#1254, #1295) (`20261218T2041Z_oven-7484e8ec_parity.log`)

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

- **Pool ETags (#1295).** The `pool digests ... at the versions both bakes synced` line means the native and CodeBuild
  ETag lists were byte-identical and every pool hpkg was read with `--if-match`. The CodeBuild log shows
  `pool etags: 92 hpkg(s)` for both `pool.etags.before` and `pool.etags`, and no `changed while it was being synced`
  FATAL. The native bake's sidecar `pool.etags` is byte-identical to a fresh `haiku-pool-etags` listing taken after
  Parity, and to the 12-18 bake `fdeb6662`'s sidecar (`20261218T2048Z_oven-7484e8ec_pool-etags.log`, which also holds
  the sidecar and the revendor record).
- **Revendor record.** The native `revendored.sha256` lists 14 re-stamped packages. `gcc_syslibs` is the only pool
  package among them, and parity checked it against the record. On both test boxes the image's `gcc_syslibs` is the
  record's "after" digest, and the pool file is its "before" digest (section 3).
- The parity log has no `too large to inline` line (0 matches).
- The action output is `PARITY=pass` (also `USERDATA_WATCHDOG=armed`).
- NativeBake's `RAW_S3_KEY` is
  `import/haiku-ec2-native-1797625262-haiku-oven-native-bake-2949db4c-2ded-45d1-9729-596260c32ea1.raw`.
  `Import_and_Register` registered that same key with no re-upload (`native raw already uploaded by the native bake
  ... (no upload)`, `20261218T2047Z_oven-7484e8ec_register.log`).

## 3. Test boxes from the candidate

Both boxes were launched with `haiku-launch --ami ami-0729f8df76bc364e0` (`ssm-instance-profile`, Patch Group tag
set by the tool). Both are now terminated. Scripts: `box-func.sh`, `pvre.sh`, `box-tests.sh` (part A), `box-long.sh`
(part B, started detached with Python `start_new_session` and polled) and `bootwatch.sh`. Both boxes run kernel
`dfa5d4e9a2d0fb73` (new, with #1307) and bfs `8e09be082d8beeff` (the same as 12-18). These are sha256 prefixes, from
`_tests.log`.

The test tools were built from trunk's `graviton/scripts/` sources on a builder-AMI box (`i-05858e7a6e0cd0916`,
c9g.large, now terminated). The sources have not changed since `96ffad01a1`, and every binary is byte-identical to the
12-18 build (`20261218T2025Z_build-tools.log`).

### Functional checks

| check | c9g.large `i-00aa8be939cd1b9a3` | c9g.metal-48xl `i-09c0c2d31ab5d3b6f` |
|---|---|---|
| boot, sshd, SSM | SSM answered 12 s after `LaunchTime` (`/dev` +6 s); `sshd -D` running | SSM answered at +28 s (`/dev` +14 s); `sshd -D` running; SSM Online, 3.3.3270.0, Haiku |
| baked agent | `amazon_ssm_agent-3.3.3270.0-11`, sha256 `425b6e42…6a6b` = pool | same |
| every pooled hpkg on the image vs the pool (#1254) | 27 hpkgs: 13 MATCH, 13 not in the pool (built by the bake), `gcc_syslibs` = revendor record, 0 DIFF | identical result |
| PVRE `bdd14515` / Epoxy `16d79f59` | Success, COMPLIANT / Success, COMPLIANT; summary COMPLIANT 2 / 0 | the same |
| `AWS:Application` | 27 entries, incl. `amazon_ssm_agent 3.3.3270.0 release 11` (inventory ran before part A installed `aws_cli`) | 27 |
| `AmazonCloudWatch-ManageAgent action=status` | Linux step ran the ctl: rc 1 "CloudWatch Agent not installed" (opt-in agent, as expected); Windows and MacOS skipped | same |

### Image tests

`pkgman install -y aws_cli` from green installed **`aws_cli-2.44.0-6`** on both boxes. The image ships no `aws_cli`.
No `~/.aws/config` exists and `AWS_CONFIG_FILE` is unset, so the packaged `preferred_transfer_client = crt` applies.
The object is a 450887680-byte (430 MiB) random file, `scratch/bake1218b/obj430.bin`, sha256 `b48118b4…f660`.

| test | c9g.large | c9g.metal-48xl |
|---|---|---|
| `ulimit -Sn` / `-Hn` in an SSM shell (#1307) | **1024 / 8192** | **1024 / 8192** |
| `checkfs -c /boot` before / after (full output in `_tests.log` / `_long.log`) | 527 nodes, 0 not allocated, 0 already set, 1 could be freed / 603 nodes, 0 / 0 / 1 | 498 nodes, 0 / 0 / 1 / 583 nodes, 0 / 0 / 1 |
| aws-cli `s3 cp` x5 of 430 MiB, default (CRT) client, **no ulimit change** (#1301) | **5/5 sha256 match**, rc 0, 4-10 s each | **5/5 sha256 match**, rc 0, 4-10 s each (12-18 candidate: 5/5 failed with `AWS_ERROR_SYS_CALL_FAILURE`) |
| `ssm-run` upload of the part A output | no WARNING (`output from the agent copy`, `Success`) | same |
| `setsize1278 /boot/home/t 5 64 0` (#1278) | 0/5 rounds leaked, `RESULT: clean` | same |
| `fatmkdir1283.sh minimal` (#1283) | `SUMMARY: PASS` | same |
| `pwjournal1303 d 15 2048 8 8 0 0 1` (#1303, #1305; stall = one `write()` over 8 s) | `RESULT stalls=0 rounds=15` | **`RESULT stalls=0 rounds=15`**, longest write 2.04 s; console: 0 `is busy!`, 0 `quota wait timed out` |
| `readgap1275 d 5 256 2 <m> 1024`, modes 0-6 and 8 (no evict hook) (#1275, #1279) | 0 of 5 rounds leaked in every mode, 0 words leaked, 0 poison | same |
| `cacherace1279 unmapped d 256` (#1279) | PASS, 0 RAM-poison words, 0 other non-zero words | same |
| `wiredtrunc1282 sem d 20` / `mlock d 300` (#1282) | 20 rounds ok / 300 rounds ok, no panic | same |
| `faulttrunc1287 cold d 3 256 3072` (#1287) | 3 passes ok, 4861 shrinks, 324 slow (cold) touches in pass 3, no deadlock | not run (c9g.large is enough for this one) |

- `wiredtrunc1282 mlock` again reports every `mlock()` call failing (`mlock calls 309917, failures 309917`), as in
  earlier runs. `sem` is the deterministic wired-page case.
- No `is busy!`, KDL or panic line is in either box's console after part B (`metal-boots/*-after-partB.console.txt`;
  the `kernel debugger extension ... loaded` lines are boot noise). The metal capture covers the boot through the end
  of part B, so it includes the whole `pwjournal1303` run.

## 4. c9g.metal-48xl boots (#1288)

Each boot is timed from the EC2 call. A boot counts as up when an SSM command answers from that boot, judged by
`/dev` (devfs) having an mtime later than the call. The serial console was captured every time (`metal-boots/`, with
`\r` and escape bytes stripped).

| boot | trigger | SSM answer from the new boot | `/dev` created | `SetupEnvironment timed out` | KDL / panic / hang |
|---|---|---|---|---|---|
| 1 | launch | +28 s | +14 s | no | no |
| 2 | `reboot-instances` (after part B) | 276 s | +257 s | no | no |
| 3 | `reboot-instances` | 277 s | +258 s | no | no |
| 4 | `reboot-instances` | **none** (watched to +616 s) | - | **yes** | **hang**: EC2 instance status `impaired`, SSM `LastPingDateTime` stayed at the boot-3 ping, console stopped at the timeout line |
| 5 | stop (graceful stop did not finish in 7 min; `stop-instances --force`, 516 s total), then start | 25 s | +15 s | no | no |
| 6 | `reboot-instances` after writing and syncing 4 x 512 MiB (the #1288 trigger) | 276 s | +261 s | no | no |
| 7 | `reboot-instances` | 275 s | +260 s | no | no |

- **#1288 recurred on boot 4.** It was a plain `reboot-instances`, with no large write before it. The last console
  line is

  ```
  launch_daemon: env script "/system/boot/SetupEnvironment": timed out after 15000000 us; launching without its environment
  ```

  It came straight after `package_daemon ... Volume::InitialVerify(): volume at "/boot/home/config" is consistent`.
  Nothing came after it: no KDL and no panic. The good boots instead continue with `Running first login script ...`
  (`metal-boot3-reboot.console.txt:890-892`). The console is `metal-boot4-reboot-HANG.console.txt`, and
  the watcher log is `metal-boot4-reboot.log`. This is the same signature as the 12-17 hang in #1288. There, too, the
  box recovered with a stop/start.
- Rate on candidate kernels: 0 of 6 boots on `845495bf78` (12-17), 0 of 6 on `96ffad01a1` (12-18), 1 of 7 here.
  These boots are too few to say whether #1307 changed the rate.
- `checkfs -c /boot` after the recovery boot 5: 699 nodes, 0 not allocated, 0 already set, 1 could be freed
  (`metal-boots/metal-boot5-checkfs.log`). After boot 7: 794 nodes, 0 / 0 / 1, and `ulimit -Sn` / `-Hn` 1024 / 8192 (`metal-boots/metal-boot7-checkfs.log`).
- **Reboot timing:** 275-277 s per good `reboot-instances`, the same as 12-17 and 12-18.

## Resources

- Instances, all terminated: builder `i-05858e7a6e0cd0916` (c9g.large, builder AMI), `i-00aa8be939cd1b9a3`
  (c9g.large), `i-09c0c2d31ab5d3b6f` (c9g.metal-48xl).
- S3 `s3://haiku-graviton-668984504585-us-east-2/scratch/bake1218b/` (tool sources and binaries, the 430 MiB
  object): deleted.
- The candidate AMI `ami-0729f8df76bc364e0` and its snapshot are kept.

## Incidental observations

- **Perf gate RX.** 3285.4 Mbit/s against 4939.5 on the 12-18 candidate: above the 3000 floor, but lower. It was one
  gate run and was not run down.
- **Graceful stop of the hung box.** With userland stalled after the SetupEnvironment timeout, `stop-instances` did
  not finish in about 7 minutes, so the box was force-stopped. This fits a hang where the power-button path does not
  reach shutdown either. It was not run down.
