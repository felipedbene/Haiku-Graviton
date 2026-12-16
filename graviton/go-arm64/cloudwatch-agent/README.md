# amazon_cloudwatch_agent hpkg: the official CloudWatch agent, opt-in (#1205)

This directory packages the official Amazon CloudWatch agent
(`github.com/aws/amazon-cloudwatch-agent`, MIT), built for DeBeOS (Haiku) arm64
from the fork <https://github.com/felipedbene/amazon-cloudwatch-agent>, as the
`amazon_cloudwatch_agent` hpkg. It is the same model as the SSM agent
(`../ssm-agent/`, #1177): the port lives in the fork, this tree holds the pin
and the recipe.

What it gives a DeBeOS box today: CloudWatch Logs (file tailing), the StatsD
and collectd listeners, EMF, and agent configuration from SSM Parameter Store,
driven by `amazon-cloudwatch-agent-ctl` or the `AmazonCloudWatch-ManageAgent`
SSM document. What it does **not** do yet: host metrics. gopsutil has no Haiku
backend, so on Haiku the fork's translator drops the `cpu`, `mem`, `disk`,
`diskio`, `net`, `netstat`, `swap`, `processes`, `procstat`, `ethtool` and
`nvidia_gpu` inputs with one `I!` line each, instead of logging errors every
interval or publishing 0/0. A configuration that the drop leaves with nothing
to run (no metrics input, no logs, no traces) is refused: config-translator
exits 1, so `fetch-config` fails and the old configuration stays: the running
TOML and the JSON files in `etc/amazon-cloudwatch-agent.d/` are both left as
they were, since the ctl removes the refused download (`*.tmp`) again. Upstream's
`-c default` configuration (`mem` and `disk` only) is one, so on DeBeOS
`ctl -a start` with no configuration refuses too, instead of applying it. Host metrics stay with `debeos-cloudwatch`
(`DeBeOS/Host`, `../debeos-cloudwatch/`); the two run side by side and never
publish the same metric. The gopsutil backend is #1205 step 4.

## Opt-in

The package is **not in the default bake set**: neither
`graviton/ssh/UserBuildConfig` nor `graviton/pipeline/buildspecs/cross-build.yml`
names it (`haiku-hpkg-provenance-selftest` checks that). The main binary is
about 212 MB, so baking it into the lean image is a separate decision. An
operator installs it on a box (`pkgman install amazon_cloudwatch_agent` once it
is in a repo, or the hpkg copied into `/boot/system/packages`).

Installed, it starts nothing. Its setup script, which makes the paths below,
runs once at install time (the package's `post-install-scripts`) and again at
every boot (a launch_daemon job), so `AmazonCloudWatch-ManageAgent` finds the
ctl right after `pkgman install`, with no reboot. The agent runs only after it
is configured and started, and then stays on across reboots until it is
stopped. launch_daemon reads launch files only when it starts, so until the
first boot after the install it has no agent job; until then the ctl's `start`
runs the service's command itself and `stop` sends the agent SIGTERM, as
launch_daemon would:

```sh
amazon-cloudwatch-agent-ctl -a fetch-config -m ec2 -c ssm:<parameter> -s   # configure + start
amazon-cloudwatch-agent-ctl -a status
amazon-cloudwatch-agent-ctl -a stop                                         # off, also after a reboot
```

`-a start` before any configuration exits 1 and changes nothing. A start that
does not come up within 45 s turns the agent off again (it removes
`etc/enabled`), so a failed start does not leave a dying agent to restart at
every boot.

## Files

| file | job |
|---|---|
| `SOURCE` | the pin: fork repo, tag, commit |
| `package/amazon_cloudwatch_agent.PackageInfo` | version `<upstream>-<revision>` |
| `package/build-hpkg.sh` | the recipe (on a DeBeOS builder) |
| `package/amazon-cloudwatch-agent-ctl` | the Haiku ctl, from upstream's macOS variant |
| `package/amazon-cloudwatch-agent-run` | what the launch service runs: execs the agent |
| `package/amazon-cloudwatch-agent-setup` | makes the agent directory and the `/opt` path |
| `package/launch-amazon_cloudwatch_agent` | the launch_daemon setup job and opt-in service |
| `package/amazon-software-license.txt` | the Amazon Software License, which the ctl is under; shipped as `data/licenses/Amazon Software License` |
| `tests/manageagent-v18-linux-step.sh` | test fixture: `AmazonCloudWatch-ManageAgent`'s Linux step, verbatim |

## Layout on a box

| path | what |
|---|---|
| `/boot/system/data/amazon_cloudwatch_agent/bin/` | the package: `amazon-cloudwatch-agent`, `config-translator`, `config-downloader`, `CWAGENT_VERSION`, the three scripts (read-only) |
| `/boot/system/bin/amazon-cloudwatch-agent-ctl` | symlink to the packaged ctl, so it is on `PATH` |
| `/boot/system/non-packaged/amazon-cloudwatch-agent/` | the agent directory (`internal/agentdir` in the fork): `etc/` (JSON, TOML, YAML, env config, the `enabled` marker), `logs/`, `var/` (pid file) |
| `…/amazon-cloudwatch-agent/bin` | symlink to the packaged `bin/` |
| `/opt` | symlink to `/boot/system/non-packaged/opt`, made at every boot (the root file system is volatile, and files cannot be written under a plain `/opt` directory). If `/opt` already exists as a symlink to somewhere else, or as a directory with files in it, setup leaves it alone and reports it (exit 1); ManageAgent's path is then missing until the operator fixes `/opt`, and `amazon-cloudwatch-agent-ctl` on `PATH` still works |
| `/boot/system/non-packaged/opt/aws/amazon-cloudwatch-agent` | symlink to the agent directory |

So `/opt/aws/amazon-cloudwatch-agent/bin/amazon-cloudwatch-agent-ctl`, the path
`AmazonCloudWatch-ManageAgent` runs, is the packaged ctl.

## How the agent is started and kept on or off

The launch file declares the service `x-vnd.debeos-amazon-cloudwatch-agent` with
`if { file_exists …/etc/enabled  file_exists …/etc/amazon-cloudwatch-agent.toml }`.
launch_daemon tests that condition every time it would launch the job: at boot,
on `launch_roster start`, and when it restarts the dead service
(`src/servers/launch/LaunchDaemon.cpp`, `_LaunchJob` → `Job::CheckCondition`).
`ctl -a start` writes `etc/enabled` and runs `launch_roster start`; `ctl -a stop`
removes it and runs `launch_roster stop` (SIGTERM, `_StopJob`). launch_roster's
own enable/disable is not used because it does not persist across a boot.

launch_daemon restarts a dead service at once, without a throttle (the `TODO` in
`LaunchDaemon.cpp`'s team-quit handler). `amazon-cloudwatch-agent-run` waits 30 s
before a start that follows a start less than 30 s earlier, so a bad config
cannot spin a CPU. During that wait there is no agent pid, so two things make
`ctl -a stop` hold anyway: the ctl always runs `launch_roster stop`, which ends
the waiting run script, and the run script checks `etc/enabled` and the TOML
again after the wait and exits without starting the agent if either is gone.

The Haiku ctl keeps upstream's command line, actions and status JSON. It
differs from upstream's macOS ctl in: launch_daemon instead of launchd; status
from the pid file instead of `launchctl list`; the root check is uid 0 (on
DeBeOS uid 0 is named `baron`, not `root`); `start` with no configuration
refuses instead of applying `-c default`; a failed start turns the agent off;
the downloader's and translator's output is shown when they fail; and POSIX
`sh` only (the canonical image has no `tar`, `curl`, `python3` or `which`).

## Licenses

The agent and the fork are MIT (`data/licenses/MIT`, the fork's `LICENSE`).
The ctl is derived from upstream's `packaging/darwin/amazon-cloudwatch-agent-ctl`,
whose header puts it under the Amazon Software License; the header is kept
verbatim, and the package declares both licenses and ships the ASL text as
`data/licenses/Amazon Software License`. `package/amazon-software-license.txt`
is the ASL as Amazon distributes it with its ASL-licensed code, verbatim from
`awslabs/amazon-kinesis-producer` v0.12.11 `LICENSE` (identical, but for a
leading blank line, to `awslabs/amazon-kinesis-client` v1.6.0 `LICENSE.txt`).
The ctl's header points to <https://aws.amazon.com/asl/>.

## AmazonCloudWatch-ManageAgent on DeBeOS

The document's Linux step only needs the ctl at the `/opt` path above;
`haiku-cwagent-selftest` runs that step (document version 18, verbatim) against
the ctl for configure (one and several parameters), start, stop, status and
status-with-workloads.

`ControlCloudWatchAgentLinux` carries the precondition `platformType` `Linux`,
and the SSM agent skips such steps on Haiku (#1170). For this one document it
does not (#1260): from `amazon_ssm_agent-3.3.3270.0-11` the agent checks
`AmazonCloudWatch-ManageAgent`'s preconditions as `linux`, so the step runs the
ctl and the Windows and MacOS steps stay skipped (`../ssm-agent/README.md`,
"Step preconditions"; `graviton/ops/SOPs.md` 13.11). With an older SSM agent
the document reports Success with nothing run; use `AWS-RunShellScript` with
the same ctl commands there, e.g.
`/opt/aws/amazon-cloudwatch-agent/bin/amazon-cloudwatch-agent-ctl -a fetch-config -m ec2 -c ssm:<parameter> -s`.
Live runs of configure, status, stop and start through the document:
`graviton/evidence/1260/`.

## IAM

The instance role needs `CloudWatchAgentServerPolicy` (logs, metrics, and
`ssm:GetParameter` on `AmazonCloudWatch-*` parameters). The fleet profile
`ssm-instance-profile` has it.

## Build

On a DeBeOS arm64 builder (`/haiku-graviton/builder-ami-id`) with
`pkgman install golang`, network access to github.com and the Go module proxy,
from a checkout of this tree:

    sh graviton/go-arm64/cloudwatch-agent/package/build-hpkg.sh

It clones the fork at the pinned tag and refuses to build unless the tag is the
pinned commit, the checkout is clean before and after the build, and the tag is
`v<upstream>-haiku.<N>` for the PackageInfo's upstream version. It runs the
fork's `haiku/build.sh` (a module overlay with `-modfile`; `go.mod` and `go.sum`
stay upstream's, every module is checked against `go.sum`), checks that the
packaged agent reports `CWAgent/<fork tag> (…; haiku; arm64)`, stamps the source
digest (`graviton/scripts/hpkg-source-manifest amazon_cloudwatch_agent`) into the
description, and writes `amazon_cloudwatch_agent-<ver>-<rev>-arm64.hpkg` (zlib).

`haiku-hpkg-provenance check-pool --package amazon_cloudwatch_agent <dir>`
refuses a file whose stamp is not this tree's digest. No bake runs it, because
no bake pool holds the package; run it against wherever the hpkg is staged or
published.

## Changing the agent

`graviton/ops/SOPs.md` 13.14: PR against the fork branch, merge, annotated tag
`<upstream>-haiku.<N+1>` on the tip, then here move `tag` and `commit` in
`SOURCE` and bump the PackageInfo revision (`haiku-hpkg-provenance check-bump`
fails without it).

## Tests

- `graviton/scripts/haiku-cwagent-selftest`: the ctl, run and setup scripts and
  the launch file, offline, against stubs (the launch_roster stub restarts a
  dead service while its conditions hold, as launch_daemon does), plus the
  ManageAgent step. `--mutate` applies each of these on its own and shows the
  test catches it: upstream's root-by-name check, an un-removed pid file,
  upstream's `start` that applies `-c default`, a failed start that leaves
  `etc/enabled` or only removes it without stopping the service, a `stop`
  that skips `launch_roster stop` with no live pid, a run script that does not
  check `etc/enabled` or the TOML again after the crash backoff, and a refused
  `fetch-config` that leaves its `.tmp` download behind.
- `graviton/scripts/haiku-hpkg-provenance-selftest`: the manifest, check-pool,
  the recipe's pin checks, and that nothing bakes the package.
- In the fork: `go test ./translator/cmdutil/ ./translator/config/
  ./translator/context/`.
