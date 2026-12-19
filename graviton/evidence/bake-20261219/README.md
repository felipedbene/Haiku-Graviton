# Candidate canonical AMI from trunk `fc89ec3168` (2026-12-19)

Oven bake from trunk `fc89ec3168`. Since the canonical AMI (`ami-0729f8df76bc364e0`, trunk `75805cc9b2`), it adds
#1313 (the #1288 boot deadlock fix: the network stack no longer unloads when the last socket closes, and the
network/notifications module is `B_KEEP_LOADED`), #1312 (#1311 app_server remote scroll repair) and #1310 (evidence).
The AMI is a candidate only and has **not** been promoted. The maintainer promotes with
`graviton/scripts/haiku-canonical promote <ami-id>`.

Result: **`ami-0cf70e1ff134ff1f6`** (`haiku-oven-1797700979`, `debeos-revision=debeos-r70985-gfc89ec3168`,
`bake-path=native`, `candidate=true`, `oven=true`). The perf gate **passed**: RX 6227.4 Mbit/s (floor 3000), TX 5715.1
Mbit/s (floor 2000), MTU 9001. Tags: `20261219T1758Z_ami-0cf70e1ff134ff1f6_tags.json`.

**#1288: 22 c9g.metal-48xl boots (launch, 10 `reboot-instances`, 10 in-guest `shutdown -r`, 1 stop/start), 0 hangs, 0 `SetupEnvironment` timeouts, and the network stack loaded once per boot** (section 4). Everything else passed; metal part B was cut short to make room for the boot loop (section 3).

## 1. Pre-checks (2026-12-19T16:55Z)

- No bake was running. The last `haiku-oven-bake` execution (`7484e8ec`, 12-18 20:20Z) and the last
  `haiku-graviton-bake` execution (12-11) had finished. `haiku-bake-lock status` said `UNLOCKED` for both pipelines.
  This run took the oven lock (`bake1219`) for the bake and released it after the perf gate.
- No issue labelled `type:blocker` was open.
- The pools are unchanged since 12-16: trunk pool 91 hpkgs, oven pool 92, newest object
  `amazon_ssm_agent-3.3.3270.0-11` (2026-12-16). `haiku-hpkg-provenance check-pool` against `fc89ec3168`
  (`20261219T1655Z_check-pool.log`):
  - Both pools: `amazon_ssm_agent-3.3.3270.0-11` ok, `debeos_cloudwatch-0.1.0-2` ok.
  - `aws_cli`: the trunk pool has none, and the oven pool's `aws_cli-2.44.0-3` predates trunk (as on 12-16 to 12-18b).
    The bake does not stage it. The image gets `aws_cli` from green.
- Nothing was published to `hpkg-pool/` during the bake. The pool ETags are byte-identical to the 12-18b bake's.

## 2. Oven bake

`haiku-oven-bake` execution **`746754f0-8934-498b-86ef-e8135d8fbaa7`**, source `fc89ec3168` (pinned with
`--source-revisions`). Every stage Succeeded on the first attempt (`20261219T1655Z_oven-746754f0_pipeline-execution.log`):
CrossBuild, NativeBake (builder `ami-08d98825dd913c94c`, `NATIVE_BAKE_SECS` 1060), Parity, Register and
Hardware_Perf_Gate.

### Parity gate (#1254, #1295) (`20261219T1722Z_oven-746754f0_parity.log`)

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

- **Pool ETags (#1295).** The CodeBuild cross-build log shows `pool etags: 92 hpkg(s)` for both `pool.etags.before`
  and `pool.etags`, and printed no `changed while it was being synced` FATAL. The native bake's sidecar `pool.etags` is
  byte-identical to a fresh `haiku-pool-etags` listing taken after Parity, and to the 12-18b bake `7484e8ec`'s sidecar
  (`20261219T1733Z_oven-746754f0_pool-etags.log`, which also holds the sidecar and the revendor record).
- **Revendor record.** The native `revendored.sha256` lists 14 re-stamped packages. `gcc_syslibs` is the only pool
  package among them, and parity checked it against the record. On both test boxes the image's `gcc_syslibs` is the
  record's "after" digest, and the pool file is its "before" digest (section 3).
- The parity log has no `too large to inline` line (0 matches).
- The action output is `PARITY=pass` (also `USERDATA_WATCHDOG=armed`).
- NativeBake's `RAW_S3_KEY` is
  `import/haiku-ec2-native-1797699389-haiku-oven-native-bake-35b70862-e7ec-433a-bfac-96808ed72c3b.raw`.
  `Import_and_Register` registered that same key with no re-upload (`native raw already uploaded by the native bake
  ... (no upload)`, `20261219T1731Z_oven-746754f0_register.log`).

## 3. Test boxes from the candidate

Both boxes were launched with `haiku-launch --ami ami-0cf70e1ff134ff1f6` (`ssm-instance-profile`, Patch Group tag
set by the tool). Both are now terminated. Scripts: `box-run.sh` (drives one box), `box-func.sh`, `pvre.sh`,
`box-tests.sh` (part A), `box-long.sh` (part B, started detached with Python `start_new_session` and polled),
`bootwatch.sh` (launch boot) and `syslog-loads.sh` (section 4). Both boxes run kernel `6266687ec1674bdc` (new, with
#1313) and bfs `8e09be082d8beeff` (the same as 12-18b). These are sha256 prefixes, from `_tests.log`.

The test tools were built from trunk's `graviton/scripts/` sources on a builder-AMI box (`i-0d8e8119190c069f5`,
c9g.large, now terminated). The six older binaries are byte-identical to the 12-18 and 12-18b builds; `netunload1288`
is new (`20261219T1658Z_build-tools.log`).

### Functional checks

| check | c9g.large `i-08b42f84a18ec1e0f` | c9g.metal-48xl `i-091a0f32eb5dc6549` |
|---|---|---|
| boot, sshd, SSM | SSM answered 23 s after launch (`/dev` +15 s); `sshd -D` running | SSM answered at +31 s (`/dev` +20 s); `sshd -D` running; SSM Online, 3.3.3270.0, Haiku |
| baked agent | `amazon_ssm_agent-3.3.3270.0-11`, sha256 `425b6e42…6a6b` = pool | same |
| every pooled hpkg on the image vs the pool (#1254) | 27 hpkgs: 13 MATCH, 13 not in the pool (built by the bake), `gcc_syslibs` = revendor record, 0 DIFF | identical result |
| PVRE `bdd14515` / Epoxy `16d79f59` | Success, COMPLIANT / Success, COMPLIANT; summary COMPLIANT 2 / 0 (the first compliance read ran before the report landed; the re-read is appended in `_compliance.log`) | the same |
| `AWS:Application` | 27 entries, incl. `amazon_ssm_agent 3.3.3270.0 release 11` | 27 |
| `AmazonCloudWatch-ManageAgent action=status` | Linux step ran the ctl: rc 1 "CloudWatch Agent not installed" (opt-in agent, as expected); Windows and MacOS skipped | same |
| remote desktop (#1311, #1312) | `remote_broker -q`, the `remote-desktop` launcher and `app_server` running; no app_server crash line in syslog or in the console after part B | same, and no app_server crash line in any boot console of section 4 |

### Image tests

`pkgman install -y aws_cli` from green installed **`aws_cli-2.44.0-6`** on both boxes. The image ships no `aws_cli`.
No `~/.aws/config` exists and `AWS_CONFIG_FILE` is unset, so the packaged `preferred_transfer_client = crt` applies.
The object is a 450887680-byte (430 MiB) random file, `scratch/bake1219/obj430.bin`, sha256 `85152e4b…0ce4`.

| test | c9g.large | c9g.metal-48xl |
|---|---|---|
| `ulimit -Sn` / `-Hn` in an SSM shell (#1307) | **1024 / 8192** | **1024 / 8192** |
| `checkfs -c /boot` before / after (full output in `_tests.log` / `_long.log`) | 521 nodes, 0 not allocated, 0 already set, 1 could be freed / 697 nodes, 0 / 0 / 1 | 510 nodes, 0 / 0 / 1 / after the 20-boot loop and the stop/start: 1287 nodes, 0 / 0 / 1 (`metal-boots/metal-stopstart.log`) |
| aws-cli `s3 cp` x5 of 430 MiB, default (CRT) client, **no ulimit change** (#1301) | **5/5 sha256 match**, rc 0, 5-10 s each | **5/5 sha256 match**, rc 0, 4-11 s each |
| `ssm-run` upload of the part A output | no WARNING (`output from the agent copy`, `Success`) | same |
| `setsize1278 /boot/home/t 5 64 0` (#1278) | `RESULT: clean` | same |
| `fatmkdir1283.sh minimal` (#1283) | `SUMMARY: PASS` | same |
| `netunload1288 30 4` (#1288 smoke; it cannot tell trunk from the fix, see its header) | `RESULT PASS`, 13391491 sockets, no stall, syscall always present | `RESULT PASS`, 13234725 sockets, same |
| `pwjournal1303 d 15 2048 8 8 0 0 1` (#1303, #1305; stall = one `write()` over 8 s) | `RESULT stalls=0 rounds=15` | `RESULT stalls=1 rounds=4`: round 4 write 123 took **9.05 s**; console 0 `is busy!`, 2 `quota wait timed out` (5 s each). This is the #1305 kind (no `is busy!` storm, under 60 s), which the 12-18b brief counts as expected |
| `readgap1275 d 5 256 2 <m> 1024`, modes 0-6 and 8 (no evict hook) (#1275, #1279) | 0 of 5 rounds leaked in every mode, 0 words leaked, 0 poison | modes 0 and 1: 0 of 5 rounds leaked; modes 2-6 and 8 not run on metal (see below) |
| `cacherace1279 unmapped d 256` (#1279) | PASS, 0 RAM-poison words, 0 other non-zero words | not run on metal (see below) |
| `wiredtrunc1282 sem d 20` / `mlock d 300` (#1282) | 20 rounds ok / 300 rounds ok, no panic | not run on metal (see below) |
| `faulttrunc1287 cold d 3 256 3072` (#1287) | 3 passes ok, 4947 shrinks, 452 slow (cold) touches in pass 3, no deadlock | not run (c9g.large is enough for this one) |

- **Metal part B was cut short on purpose.** The 20-boot #1288 loop is the main point of this bake and needs about
  100 minutes, so part B on metal was stopped at 17:40Z, after `pwjournal1303` and `readgap1275` modes 0 and 1
  (`_long.log` ends with the stop note). `readgap1275` modes 2-6 and 8, `cacherace1279` and `wiredtrunc1282` ran on c9g.large only this time; on metal they passed on 12-18 and 12-18b, and #1313 touches only the network stack and the notifications module.
- `wiredtrunc1282 mlock` again reports every `mlock()` call failing (`mlock calls 308086, failures 308086`), as in
  earlier runs. `sem` is the deterministic wired-page case.
- No `is busy!`, KDL or panic line is in the c9g.large console after part B (`metal-boots/large-after-partB.console.txt`).

## 4. c9g.metal-48xl boots (#1288)

The loop is trunk's `graviton/scripts/hunt1288-nocap` with `HUNT_EXPECT=fix`, pattern `reboot,guest` (alternating EC2
`reboot-instances` and in-guest `sync; shutdown -r` over SSH through EICE), and **no serial session attached** (it only
polls SSM, and reads `get-console-output` after each boot). A boot is good when SSM pings from it, and the SSM shell's
team id before the trigger is larger than after it (a new boot). Its log is `metal-boots/hunt/hunt.log`, with each
boot's console tail in `metal-boots/hunt/boot<k>.console.txt` (hunt boot `k` is boot `k+1` below; boot 1 is the launch).

**Stack-load count.** `init_stack()` prints `network/stack: rxdiag-1 receive drop attribution active` once per load of
the network stack (`src/add-ons/kernel/network/stack/device_interfaces.cpp:1302`); trunk before #1313 showed 4-13 per
boot. `hunt1288-nocap` counts it in the 64 KiB console tail. Because the metal console flood can push the start of a
boot out of that tail, `syslog-loads.sh` ran beside the loop and, after each good boot and before the next trigger,
counted the same line in the box's own `/var/log/syslog.1` + `/var/log/syslog` after that boot's last
`Welcome to kernel debugger output!` marker (the whole boot). Its log is `metal-boots/hunt/syslog-loads.log`.

| boot | trigger | SSM ping after trigger | shell team before -> after | console stack loads (tail) | syslog stack loads (whole boot) | unix unregister (syslog) | `SetupEnvironment` lines | hang |
|---|---|---|---|---|---|---|---|---|
| 1 | launch | +31 s (`/dev` +20 s, `bootwatch.sh`) | - | - | **1** (`_box.log`) | 1 | 0 | no |
| 2 | `reboot-instances` | +270 s | 4135 -> 612 (new) | 1 | **1** | 1 | 0 | no |
| 3 | in-guest `shutdown -r` (SSH) | +261 s | 786 -> 552 (new) | 1 | **1** | 1 | 0 | no |
| 4 | `reboot-instances` | +274 s | 787 -> 550 (new) | 1 | **1** | 1 | 0 | no |
| 5 | in-guest `shutdown -r` (SSH) | +258 s | 784 -> 551 (new) | 1 | **1** | 1 | 0 | no |
| 6 | `reboot-instances` | +260 s | 785 -> 548 (new) | 1 | **1** | 1 | 0 | no |
| 7 | in-guest `shutdown -r` (SSH) | +306 s | 784 -> 611 (new) | 1 | **1** | 1 | 0 | no |
| 8 | `reboot-instances` | +276 s | 785 -> 610 (new) | 1 | **1** | 1 | 0 | no |
| 9 | in-guest `shutdown -r` (SSH) | +257 s | 783 -> 552 (new) | 1 | **1** | 1 | 0 | no |
| 10 | `reboot-instances` | +255 s | 786 -> 612 (new) | 1 | **1** | 1 | 0 | no |
| 11 | in-guest `shutdown -r` (SSH) | +264 s | 785 -> 714 (new) | 1 | **1** | 1 | 0 | no |
| 12 | `reboot-instances` | +274 s | 891 -> 552 (new) | 1 | **1** | 1 | 0 | no |
| 13 | in-guest `shutdown -r` (SSH) | +274 s | 786 -> 612 (new) | 1 | **≥1 (boot start rotated out of the syslog)** | ? | 0 | no |
| 14 | `reboot-instances` | +275 s | 913 -> 550 (new) | 1 | **1** | 1 | 0 | no |
| 15 | in-guest `shutdown -r` (SSH) | +266 s | 785 -> 615 (new) | 1 | **1** | 1 | 0 | no |
| 16 | `reboot-instances` | +274 s | 790 -> 551 (new) | 1 | **1** | 1 | 0 | no |
| 17 | in-guest `shutdown -r` (SSH) | +306 s | 785 -> 612 (new) | 1 | **≥1 (boot start rotated out of the syslog)** | ? | 0 | no |
| 18 | `reboot-instances` | +255 s | 786 -> 611 (new) | 1 | **1** | 1 | 0 | no |
| 19 | in-guest `shutdown -r` (SSH) | +305 s | 786 -> 610 (new) | 1 | **1** | 1 | 0 | no |
| 20 | `reboot-instances` | +270 s | 992 -> 553 (new) | 1 | **1** | 1 | 0 | no |
| 21 | in-guest `shutdown -r` (SSH) | +259 s | 788 -> 553 (new) | 1 | **≥1 (boot start rotated out of the syslog)** | ? | 0 | no |
| 22 | stop-instances (graceful, 273 s to stopped), then start | +24 s (`/dev` +14 s) | - | 0 (tail starts after the load) | **1** | 1 | 0 | no |

- **0 hangs in 22 boots.** Every trigger produced a new boot (the shell team id dropped each time), SSM pinged from it
  (`reboot-instances` +255-276 s, in-guest `shutdown -r` +257-306 s, stop/start +24 s), no console showed
  `SetupEnvironment`, and no `MISMATCH` was logged. The in-guest path never fell back (`guest-FAILED`: 0).
- **One stack load per boot.** The whole-boot syslog count is exactly 1 on 19 of the 22 boots (launch, stop/start and
  17 loop boots). On boots 13, 17 and 21 the metal console flood rotated the boot's start out of `syslog.1` before the
  count ran, so the syslog shows only that the stack line appears (>= 1, and no second load in the part that is
  left); the console tail of those three boots also shows exactly 1. Trunk before #1313 loaded it 4-13 times per boot.
  The stop/start console tail starts after the load line, so its 0 there is the tail limit; the syslog count is 1.
- `unregister_domain(..., 9, unix)` appears once per boot. The script header calls it informative only: the unix
  domain module unloads on its own when its last socket closes, which the fix allows.
- `hunt1288-nocap` ran in two parts, because its 15-minute `HUNT_DEADLINE` margin stopped the first run after 18
  boots (`metal-boots/hunt/`); a second run did the last 2 (`metal-boots/hunt2/`). Rate on candidate kernels: 0 of 6
  boots on `845495bf78` (12-17), 0 of 6 on `96ffad01a1` (12-18), 1 of 7 on `75805cc9b2` (12-18b), 0 of 22 here.
- `ulimit -n` after the stop/start: 1024 / 8192. `remote_broker` and `app_server` running after the stop/start, and no
  app_server crash, `PANIC` or `KDL>` line in any captured console.

## Resources

- Instances, all terminated: builder `i-0d8e8119190c069f5` (c9g.large, builder AMI), `i-08b42f84a18ec1e0f`
  (c9g.large), `i-091a0f32eb5dc6549` (c9g.metal-48xl).
- S3 `s3://haiku-graviton-668984504585-us-east-2/scratch/bake1219/` (tool sources and binaries, the 430 MiB
  object): deleted.
- The candidate AMI `ami-0cf70e1ff134ff1f6` and its snapshot are kept.

## Incidental observations

- **`netunload1288` build line.** The header's `cc -O2 -Wall -Wextra -o netunload1288 netunload1288.c` does not link
  on the image (`undefined reference to socket`); it needs `-lnetwork`. Not filed.
- **Metal `pwjournal1303` stall.** One 9.05 s `write()` in round 4 with two 5 s quota-wait timeouts and no `is busy!`
  line: the #1305 pattern, which 12-18b did not hit in 15 rounds. One run; not run down.
