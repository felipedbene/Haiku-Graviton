# #1205 step 5 evidence: the amazon_cloudwatch_agent hpkg, before review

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
