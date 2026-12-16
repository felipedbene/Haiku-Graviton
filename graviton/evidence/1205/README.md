# #1205 step 5 evidence: the amazon_cloudwatch_agent hpkg

## Summary by package revision

The sections below are in run order. Each section describes the state at the time of that run.

| revision | built from | proven | evidence section |
|---|---|---|---|
| `-1` | trunk `36f82702a7` (needed a hand `go mod download`) | ManageAgent configure/start/status/stop after a reboot, StatsD and a tailed log in CloudWatch, reboot opt-in, no crash-loop without config. Defect: no `/opt` before a reboot (fixed by #1264) | "Live acceptance on a canonical box" |
| `-2` | trunk `83774d46a0`, no hand step (#1263) | `/opt` and the ctl right after `pkgman install` (#1264). Defect: `start` fails before the first boot after install, `launch_roster … Name not found` (fixed by #1266) | "Final check on trunk" |
| `-3` (branch) | PR #1266 head `43457973e0`, not staged | start/stop before the first boot, StatsD and a log line in CloudWatch | "Final check on trunk" |
| **`-3` (staged)** | **merged trunk `3086873ab3`** | **every check in the "Last round" section: no-reboot configure + start, StatsD + log, reboot with exactly one agent, still shipping, `stop` through the launch job** | "Last round: the staged -3 from trunk" |

After the last round, `staging/amazon-cloudwatch-agent/` holds only `amazon_cloudwatch_agent-1.300075.0-3-arm64.hpkg` and its `SOURCE-MANIFEST`. The `-1` and `-2` objects were deleted.

## Build-side evidence, before review

Builder `i-0c1bde430d410275b` (builder AMI from `/haiku-graviton/builder-ami-id`,
hrev59996, `golang-1.26.1-3` from green), us-east-2, 2026-12-16. Build-side
only: the live acceptance on a canonical box (StatsD counter and a tailed log in
CloudWatch, start/stop/status, a reboot, `DeBeOS/Host` still flowing) comes
after the review.

The fork tag `v1.300075.0-haiku.2` does not exist yet (fork PR
felipedbene/amazon-cloudwatch-agent#1 is unmerged). For this run the builder's
checkout of the fork branch got a **local** tag of that name on
`53cfda745141afafa707fc4a330b74ef532debdf`, the commit `SOURCE` pins, and
`build-hpkg.sh` was given that checkout as `SRC`. Nothing was pushed.

| file | what |
|---|---|
| `20261216T0240Z_…_fork-tests-and-mutation.log` | fork unit tests natively on haiku/arm64 with the overlay modfile (`translator/cmdutil`, `translator/config`: ok); the same tests with the drop function made a no-op: 2 FAIL; a translator run on the default config (no `.tmp` input, so the translator fell back to the default config: `disk`, `mem` dropped, no metrics pipeline); `config-downloader` failing without `common-config.toml`, which led to commit 927d6eb |
| `20261216T0246Z_…_build-hpkg-checkpool-smoke.log` | `build-hpkg.sh` refusing a checkout with a stray file; the real recipe run (agent reports `CWAgent/1.300075.0-haiku.2 (go1.26.1; haiku; arm64)`, digest stamped, zlib hpkg); `package list` of the result; `haiku-hpkg-provenance check-pool` ok; the packaged `config-translator` on a mixed config (`cpu`, `mem`, `processes` dropped with `I!` lines; TOML keeps `inputs.logfile` and `inputs.statsd`; `-schematest` valid); packaged `config-downloader -download-source default` with the template |

The hpkg from this run is not staged anywhere: it was built from a local tag.
It is rebuilt from the real tag once the fork PR is merged and tagged.

## Round 2 (fixes for the review of #1259)

Builder `i-04fd7e25a51b688a8` (same AMI and golang), us-east-2, 2026-12-16,
terminated after the run. The fork is at
`393b212ef9ab7c76acb0b41c9d6699a568c624ff`, the commit `SOURCE` now pins. Again a
**local** `v1.300075.0-haiku.2` tag on the builder's checkout, nothing pushed.

| file | what |
|---|---|
| `20261216T0321Z_…_round2-fork-tests-mutations-build-hpkg.log` | fork tests natively on haiku/arm64 (`translator/cmdutil`, `translator/config`, `translator/context`, `tool/translator`: ok; the new `TestHaikuCheckSomethingToRun*` and `TestHaikuTarget` pass; `TestGenerateMergedJsonConfigMapHaiku` skips its linux half on haiku). Three mutations, each FAILs the matching test: the translator not calling the check, the check never refusing, `haikuTarget` ignoring `-os`. `build-hpkg.sh` builds the hpkg, and `check-pool` says ok. The first standalone `haiku/build.sh` run in this log hit a one-off `compile: exit status 255` and wrote no binaries, so its smoke steps failed (exit 127). The `build-hpkg.sh` build after it succeeded, and the next file reruns those steps on its binaries |
| `20261216T0349Z_…_round2-empty-config-and-ctl.log` | the hpkg ships `data/licenses/{MIT,Amazon Software License}` and declares both. The packaged `config-translator` on upstream's `-c default` config (mem and disk) exits 1 with `haiku: nothing is left to run` and writes no TOML. The empty config the old drop produced (same as an agent-only JSON: an empty `[agent]` TOML and no YAML) makes the real agent exit rc 1 within 1 s: `E! Error running agent: cannot resolve the configuration: … amazon-cloudwatch-agent.yaml: no such file or directory`. That is the crash loop the review predicted. The branch's ctl with the packaged binaries: `-a start` unconfigured refuses (rc 1, no `etc/enabled`, no `launch_roster` call); `-a fetch-config -c default -s` fails with the translator's lines and `Configuration validation first phase failed` (rc 1, no TOML, no `etc/enabled`); `-a stop` with nothing running still calls `launch_roster stop` |

This hpkg is not staged anywhere either.

## Live acceptance on a canonical box (after #1259 and #1261 merged)

us-east-2, 2026-12-16. Both boxes were terminated afterwards. Nothing was published to green and no bake pool was touched.

**Build.** Builder `i-0d3a7a6a936bd190e`: builder AMI from `/haiku-graviton/builder-ami-id`, `pkgman install golang`, trunk `36f82702a7` cloned fresh, empty module cache.
- `build-hpkg.sh` cloned the fork at `v1.300075.0-haiku.2` = `393b212ef9`.
- The first run stopped: `module … has no directory (run go mod download)`. That is the recipe defect fixed in PR #1263; for this build, `go mod download` was run by hand first.
- The unmodified trunk recipe then built `amazon_cloudwatch_agent-1.300075.0-1-arm64.hpkg`, sha256 `e58e4536068f7e1563088f70a292d0f881caccaf69be1200c6dfba205566d828`. The agent reports `CWAgent/1.300075.0-haiku.2 (go1.26.1; haiku; arm64)`.
- `check-pool` printed `ok … built from this tree's source (sha256:5cb67cc3…)` on the builder and again on the staged copy.
- Staged under `s3://haiku-graviton-668984504585-us-east-2/staging/amazon-cloudwatch-agent/`, with its `SOURCE-MANIFEST`.

**Box.** `i-04e16cc7c8df81191`, canonical `ami-02db26ca181636cd2`, `haiku-launch` (Patch Group tag).
- The SSM agent was upgraded `-10` -> `-11` by hand (`../1260/`).
- The cwagent hpkg was installed with `pkgman install` (`…install-cwagent.log`).
- Driven through `AmazonCloudWatch-ManageAgent` (`../1260/…manageagent-runs-agent-11.log`).
- SSM parameter `AmazonCloudWatch-cw1205-accept`: `statsd` on `127.0.0.1:8125` and a `files` input tailing `/boot/home/cw1205/accept.log` into log group `DeBeOS/cwagent-1205-accept` (retention 1 day).
- The parameter and the log group were deleted afterwards.

Files are prefixed `20261216T1505Z_i-04e16cc7c8df81191_` unless named otherwise.

| check | result | evidence |
|---|---|---|
| fresh build from trunk + check-pool + stage | pass (with the hand `go mod download`, see above) | `20261216T1531Z_i-0d3a7a6a936bd190e_fresh-build-trunk-checkpool-stage.log` |
| ManageAgent configure / start / status / stop | pass, the ctl really runs (on `-10` the step was skipped) | `../1260/README.md` |
| StatsD counter | 20 increments sent to `127.0.0.1:8125` at 15:48:20Z with `udpsend` (`udpsend.c` here; the image has no nc or python3, and its bash and gawk have no networking). `CWAgent` `debeos_cw1205_accept` (`InstanceId`, `metric_type=counter`; StatsD turns the dots into underscores): **Sum 20** at 15:48. After reboot 1, 7 more: **Sum 7** at 15:54 | `statsd-and-logfile-in-cloudwatch.log`, `reboot-opt-in.log` |
| tailed log file | 6 lines appended at 15:45:49Z, all 6 in `DeBeOS/cwagent-1205-accept`, stream `i-04e16cc7c8df81191`, ingested 15:45:54-59Z. Retention 1 set by the agent (`with retention 1`). A line written after reboot 1 arrived too | same |
| reboot, started | agent started, then reboot at 15:52:24Z: `/opt -> /boot/system/non-packaged/opt` recreated at boot, `etc/enabled` kept, service running, agent restarted 15:52:33Z, `status` running | `reboot-opt-in.log` |
| reboot, stopped | `ManageAgent stop`, then reboot at 15:56:21Z: `/opt` recreated, no `etc/enabled`, service **stopped**, `status` stopped / configured, no new `Starting AmazonCloudWatchAgent` line | same |
| `DeBeOS/Host` alongside | `debeos-cloudwatch` CPUUtilization for the box has one datapoint a minute 15:30-15:57Z while the agent ran, with gaps only at the two reboots (15:52, 15:56). All 9 `DeBeOS/Host` metrics are listed for the box | `debeos-host-alongside.log` |
| start with no config | ManageAgent `start` `9e7feb21-…` **Failed** rc 1: `amazon-cloudwatch-agent is not configured; it stays stopped…`. About 50 s later: no `etc/enabled`, no TOML, service `stopped`, `launched = false`, no agent process, no agent log. It does not crash-loop | `start-without-config.log` |
| right after `pkgman install` | **defect**: no `/opt` until a reboot (the setup job runs only at boot), so ManageAgent failed `CloudWatch Agent not installed` (`082ef84d-…`). Fixed in PR #1264 (`post-install-scripts`). The same box with a repack of this hpkg plus that entry had `/opt` and a working ManageAgent `status` right after `pkgman install` | `post-install-script-repack.log` |
| packages | before vs after on the box: `amazon_ssm_agent` `-10` -> `-11`, plus `amazon_cloudwatch_agent` (the repack `-2` at the end) | `pkg-diff.txt` |

## Final check on trunk (after #1263 and #1264 merged)

us-east-2, 2026-12-16. Every box was terminated afterwards, and the SSM parameter `AmazonCloudWatch-cw1205-final` and log group `DeBeOS/cwagent-1205-final` were deleted. Nothing was published to green and no bake pool was touched.

**Build (#1263 works).** Fresh builder `i-0a4e9d72090dea529`: builder AMI, `pkgman install golang`, trunk `83774d46a0` cloned fresh. The module cache did not exist and nothing was run by hand.
- The recipe ran its own `== go mod download ==` and built `amazon_cloudwatch_agent-1.300075.0-2-arm64.hpkg`, sha256 `a8d2448ef2e30924b03c08d4a0b5497001dec5b91fea996c8a3b55e50eca768a`.
- The agent reports `CWAgent/1.300075.0-haiku.2`. `package list` shows the `post-install script`.
- `check-pool` ok (`sha256:5cb67cc3…`) on the builder and locally against trunk.
- Staged under `s3://haiku-graviton-668984504585-us-east-2/staging/amazon-cloudwatch-agent/` with its `SOURCE-MANIFEST`. The old `-1` hpkg and `-1` `SOURCE-MANIFEST` were deleted from that prefix, so only `-2` was staged then. `-2` was replaced by `-3` in the last round.

**Box.** Fresh canonical `i-04c32bcbc95e5b525` (c9g.large, `ami-02db26ca181636cd2`, `haiku-launch`, Patch Group tag). SSM agent `-10` -> `-11` by hand, then `pkgman install` of the real `-2`. It was **never rebooted**: system_time grew from 1089 s at the `-2` install to 4288 s at the end. SSM parameter `AmazonCloudWatch-cw1205-final`: `statsd` on `127.0.0.1:8125`, plus `/boot/home/cw1205/final.log` into `DeBeOS/cwagent-1205-final` (retention 1).

| check | result | evidence |
|---|---|---|
| fresh build from trunk, no hand `go mod download` (#1263) | **pass** | `20261216T1626Z_i-0a4e9d72090dea529_fresh-build-trunk-2-checkpool-stage.log` |
| `/opt` and the ctl right after `pkgman install`, no reboot (#1264) | **pass**. `/opt -> /boot/system/non-packaged/opt` right after the install. ManageAgent `status` `f8fca012-…` Success, `stopped` / `not configured` (not `CloudWatch Agent not installed`). `configure` `ce5f56c6-…` Success, validation succeeded | `20261216T1626Z_i-04c32bcbc95e5b525_install-2-manageagent-no-reboot.log` |
| ManageAgent `start` on `-2`, no reboot | **defect**. `bbfdbc9f-87a9-4a04-b83b-29db4cc3e360` Failed rc 1: `launch_roster: Starting job "x-vnd.debeos-amazon-cloudwatch-agent" failed: Name not found`. launch_daemon reads launch files only in `LaunchDaemon::ReadyToRun()` (`src/servers/launch/LaunchDaemon.cpp:494-543`, at boot), so a package installed after boot has no job until the next boot. `launch_roster info` of it prints `Name not found` but returns rc 0, and `stop` returns rc 1. Fixed in **PR #1266**, merged as `3086873ab3` (ctl runs the service command itself while there is no job, and `stop` sends SIGTERM), version `1.300075.0-3` | same |
| `-3` from PR #1266 | built by its recipe on fresh builder `i-0bd880f68e49015d2` from branch head `43457973e0`, sha256 `af5905fc08143593ed2a7e97e060bee9038a2ec2ff72f6a91dcfaa2e5c5b7996`, `check-pool` ok (`sha256:19c5b533…`). Not staged. The first `go build` hit `runtime_loader: …/compile: Could not map image: Out of memory` twice (32 GB free) and exited 255. That is the same one-off `compile: exit status 255` as in round 2; an unchanged retry built cleanly | `20261216T1709Z_i-0bd880f68e49015d2_build-3-fix-branch-1266.log` |
| ManageAgent on `-3`, no reboot | **pass**. `pkgman` upgraded `-2` -> `-3` in place, and launch_daemon still has no job. `status` `e5c664cb-…` stopped / configured. `configure` `3bc3b5f6-…` Success. `start` `cd40a830-5b6a-4cfa-9a29-bce951849f67` **Success** rc 0, with the ctl's note `launch_daemon has no … until the next boot …; starting the agent directly` (stderr, which SSM labels `ERROR`). `status` `74c67381-…` **running** | `20261216T1626Z_i-04c32bcbc95e5b525_upgrade-3-manageagent-statsd-log-no-reboot.log` |
| StatsD counter | 20 increments sent at 17:35:47Z with `udpsend` (`udpsend.c`). `CWAgent` `debeos_cw1205_accept` (`InstanceId=i-04c32bcbc95e5b525`, `metric_type=counter`): **Sum 20**, SampleCount 1, at 17:35 | same |
| tailed log file | 5 lines appended 17:35:47-51Z, all 5 in `DeBeOS/cwagent-1205-final`, stream `i-04c32bcbc95e5b525`, ingested within 7 s. Retention 1 | same |
| ManageAgent `stop` with no job | **pass**. `2136e499-…` Success. The agent log shows `Received signal from OS … termination requested`, then `Shutdown complete.` (SIGTERM, not the SIGKILL fallback). No `etc/enabled`. `status` `db46baf5-…` stopped | same |

## Last round: the staged -3 from trunk (after #1266 merged)

us-east-2, 2026-12-16. Both boxes were terminated afterwards, and the SSM parameter `AmazonCloudWatch-cw1205-last` and log group `DeBeOS/cwagent-1205-last` were deleted. Nothing was published to green and no bake pool was touched.

**Build and stage.** Fresh builder `i-0425d4e45d3233867`: builder AMI `ami-08d98825dd913c94c`, `pkgman install golang`, trunk `3086873ab3` cloned fresh, no hand `go mod download`.
- Attempt 1 of `build-hpkg.sh` hit the go compile flake: `compile: exit status 255`, with `runtime_loader: …/compile: Could not map image: Out of memory` twice in syslog. Builds that have hit it: round 2, the #1266 branch build, and this one. A retry of the unchanged recipe succeeded each time.
- Attempt 2 built `amazon_cloudwatch_agent-1.300075.0-3-arm64.hpkg`, sha256 `12729881eb1c4013572654fa0525de157cfd9d27310520443503986a8c472a6a` (agent `CWAgent/1.300075.0-haiku.2`, digest `sha256:19c5b533…`).
- `check-pool` ok on the builder, locally against trunk, and on a copy downloaded back from staging.
- Staged with its `SOURCE-MANIFEST`. Then `amazon_cloudwatch_agent-1.300075.0-2-arm64.hpkg` and `amazon_cloudwatch_agent-1.300075.0-2.SOURCE-MANIFEST` were deleted, so only `-3` is staged.

**Box.** Fresh canonical `i-0f050cff6989c4887` (c9g.large, `ami-02db26ca181636cd2`, `haiku-launch`, Patch Group tag). SSM agent `-10` -> `-11`, then `pkgman install` of the staged `-3`. SSM parameter `AmazonCloudWatch-cw1205-last`: `statsd` on `127.0.0.1:8125`, plus `/boot/home/cw1205/last.log` into `DeBeOS/cwagent-1205-last` (retention 1).

| check | result | evidence |
|---|---|---|
| build from trunk, check-pool, stage, `-2` deleted | **pass** (attempt 2, see the flake above) | `20261216T1749Z_i-0425d4e45d3233867_build-3-trunk-checkpool-stage.log` |
| install with no reboot | `/opt -> /boot/system/non-packaged/opt` right after the install, and launch_daemon has no job (`Name not found`) | `20261216T1749Z_i-0f050cff6989c4887_install-3-manageagent-reboot-stop.log` |
| ManageAgent before the first boot | **pass**. `status` `c485488b-…` stopped / not configured. `configure` `cf390d0c-…` Success. `start` `17679792-16fe-4b6c-a983-2d0bfbe0a951` Success rc 0, with `…starting the agent directly`. `status` `1a6919df-…` running. One agent process | same |
| StatsD and log, before the reboot | **pass**. `debeos_cw1205_accept` (`InstanceId=i-0f050cff6989c4887`, `metric_type=counter`) **Sum 20** at 18:12. 5 of 5 lines in `DeBeOS/cwagent-1205-last` within 7 s | same |
| reboot | `aws ec2 reboot-instances` at 18:14:35Z. The directly started agent logged `Shutdown complete.` at shutdown. After boot (system_time 79 s): `/opt` recreated, `etc/enabled` kept, job `x-vnd.debeos-amazon-cloudwatch-agent` running with team 34, and **exactly one** agent process (team 34 = pid file) | same |
| still shipping after the reboot | **pass**. 7 more increments gave **Sum 7** at 18:16, and 3 of 3 post-reboot lines arrived within 7 s | same |
| ManageAgent `stop` through the launch job | **pass**. `status` `ec13ed78-…` running. `stop` `99a573f3-8d3b-4c38-b8d0-d307fcea0d94` Success. `status` `a76963c8-…` stopped. The job is `stopped`, enabled `no`. 0 agent processes, no `etc/enabled`, agent log `Shutdown complete.` | same |

