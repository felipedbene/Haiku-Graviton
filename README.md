<img src="data/artwork/debeos/debeos-logo-256.png" alt="DeBeOS" width="180" align="right">

# DeBeOS

DeBeOS is an independent operating system descended from [Haiku](https://www.haiku-os.org/)
and BeOS. It is ARM-first: AWS Graviton (arm64 EC2) is the first target, and Raspberry Pi
and RISC-V are on the [roadmap](ROADMAP.md).

Most of the code is still Haiku's, under Haiku's licence. DeBeOS does not track or merge from
upstream Haiku. A read-only `haiku-upstream` remote is kept for lineage only. Work here is
DeBeOS's own implementation, not a patch queue for Haiku (see [AGENTS.md](AGENTS.md)).

The project is built with heavy [Claude Code](https://claude.com/claude-code) assistance. Claims
about hardware behaviour are backed by logs under [`graviton/evidence/`](graviton/evidence/),
one directory per issue.

## Finding the current state

This README does not record state that changes. Look it up live instead. Region: **us-east-2**.

| What | How to read it |
|---|---|
| The golden (canonical) AMI | `graviton/scripts/haiku-canonical check`, which reads the one self-owned AMI tagged `canonical=true`. The SSM mirror is `aws ssm get-parameter --name /haiku-graviton/canonical-ami-id --region us-east-2`. If the two disagree, the tag wins |
| How that AMI was built and gated | Its tags: `aws ec2 describe-images --image-ids <ami> --region us-east-2 --query 'Images[0].Tags'`. `source-commit`, `bake-path` and `oven` say what was baked; the `perf-*` tags (`perf-gate`, `perf-rx-mbps`, `perf-tx-mbps`, `perf-mtu`) hold the perf gate's result |
| Which instance types work | [`graviton/docs/hardware-support.md`](graviton/docs/hardware-support.md): one row per type, with evidence and a last-verified date |
| SSM agent version on a box | `aws ssm describe-instance-information --region us-east-2 --filters Key=InstanceIds,Values=<iid> --query 'InstanceInformationList[].AgentVersion'`, or `pkgman search amazon_ssm_agent` on the box |
| What the package repo serves | `pkgman refresh && pkgman search <name>` on a box. The repo is `http://packages.debene.dev/arm64` (`repo.info` there) |
| Which fork tag and commit a ported agent builds | The `SOURCE` file in its tree: `cat graviton/go-arm64/{ssm-agent,cloudwatch-agent,aws-cli,debeos-cloudwatch}/SOURCE` |
| Open work and known gaps | The [issue tracker](https://github.com/felipedbene/Haiku-Graviton/issues) and [ROADMAP.md](ROADMAP.md) |

## What DeBeOS does on EC2

DeBeOS targets Graviton Nitro instances and bare-metal Graviton. Per-type results are in
[hardware-support.md](graviton/docs/hardware-support.md).

- **Kernel:** SMP (PSCI), GICv3 with ITS and MSI-X, MSI DeviceIDs from the ACPI IORT (`src/system/kernel/arch/arm64/`, `src/add-ons/kernel/busses/pci/ecam/IORT.cpp`).
- **Devices:** ENA network driver with jumbo frames (`src/add-ons/kernel/drivers/network/ether/ena/`), NVMe EBS root, ACPI power button for a clean EC2 stop, and a root filesystem that grows to the EBS volume on first boot.
- **Management:** a port of the official amazon-ssm-agent ([`graviton/go-arm64/ssm-agent/`](graviton/go-arm64/ssm-agent/README.md)): Run Command, Session Manager shell, associations and `AWS:Application` inventory from installed hpkgs ([`evidence/1170/`](graviton/evidence/1170/), [`evidence/1169/`](graviton/evidence/1169/)). The agent README lists what does not apply on Haiku, such as `AWS-RunPatchBaseline`.
- **Metrics:** the image bakes `debeos-cloudwatch`, which publishes host metrics to the CloudWatch namespace `DeBeOS/Host` ([`graviton/docs/cloudwatch-metrics-bake.md`](graviton/docs/cloudwatch-metrics-bake.md)).
- **CloudWatch agent (opt-in):** a port of the official amazon-cloudwatch-agent ([`graviton/go-arm64/cloudwatch-agent/`](graviton/go-arm64/cloudwatch-agent/README.md)) ships as the `amazon_cloudwatch_agent` hpkg. It is not baked into the image; install it on a box. It gives CloudWatch Logs file tailing, the StatsD listener and configuration from SSM Parameter Store, managed with `amazon-cloudwatch-agent-ctl` or the `AmazonCloudWatch-ManageAgent` document (the SSM agent port runs that one document's Linux-gated step on Haiku, [#1260](https://github.com/felipedbene/Haiku-Graviton/issues/1260)). Host metrics still come from `debeos-cloudwatch`: the agent's host inputs need a gopsutil Haiku backend ([#1205](https://github.com/felipedbene/Haiku-Graviton/issues/1205) step 4). Live evidence: [`evidence/1205/`](graviton/evidence/1205/), [`evidence/1260/`](graviton/evidence/1260/).
- **Packages:** `pkgman`, with the DeBeOS repo `http://packages.debene.dev/arm64` pre-registered in the image ([`graviton/docs/packages/`](graviton/docs/packages/)). Tools that are not in the image, such as the AWS CLI (`aws`, hpkg `aws_cli`), come from there.
- **Remote desktop:** `app_server`'s remote interface streams drawing commands to a client ([`graviton/docs/remote-desktop-broker.md`](graviton/docs/remote-desktop-broker.md), [DeBeOS-RDP](https://github.com/felipedbene/DeBeOS-RDP)).

## Quick start

Run these from a checkout, with AWS credentials for the project account and `AWS_REGION=us-east-2`.

```bash
graviton/scripts/haiku-canonical check            # exactly one AMI is canonical=true
graviton/scripts/haiku-launch                     # default type, canonical AMI, private subnet
graviton/scripts/haiku-launch --type c8g.large --disk 60 --wait
```

`haiku-launch` resolves the AMI by the `canonical=true` tag, not by date and not by the
`/haiku-graviton/canonical-ami-id` SSM parameter (that mirror has drifted before). It uses the
`ssm-instance-profile` role and the DebeosOpsStack build VPC, tags the box `auto-stop=no`, and
prints the instance id (stdout) and an SSH recipe (stderr). `haiku-launch --help` lists the options.

Connect:

```bash
aws ssm start-session --target <iid>                    # Session Manager shell
graviton/scripts/ssm-run <iid> -f script.sh             # Run Command, full output via S3
graviton/scripts/haiku-ssh \
  -o ProxyCommand="aws ec2-instance-connect open-tunnel --instance-id <iid> --instance-connect-endpoint-id <eice-id>" \
  baron@<iid>                                          # SSH over the EC2 Instance Connect Endpoint
```

`<iid>` is the instance id `haiku-launch` prints on stdout. Its recipe on stderr gives the full SSH
command, with the build VPC's EC2 Instance Connect Endpoint id filled in for `<eice-id>`. `haiku-ssh`
fetches the `baron` key from Secrets Manager into tmpfs for the session.

Install software on the box:

```bash
pkgman refresh
pkgman install -y gcc make cmake ninja
```

[`graviton/docs/native-ec2-builds.md`](graviton/docs/native-ec2-builds.md) covers the toolchain and
building HaikuPorts recipes natively.

## Building

- **Cross build** on a Linux host with Jam: [`ReadMe.Compiling.md`](ReadMe.Compiling.md), and the
  short version in [AGENTS.md](AGENTS.md#build-system--jam-not-make-not-brazil).
- **AMI bakes** run in the CDK app in [`graviton/pipeline/`](graviton/pipeline/README.md)
  (`bin/pipeline.ts`). `HaikuGravitonBakePipeline` is trunk: CodeBuild cross build, register,
  hardware test and perf gate, then an `Approve` stage and a `Promote` stage that runs
  `Promote_Canonical` on the approved AMI (`lib/haiku-graviton-pipeline-stack.ts`, stages list). `HaikuGravitonOvenPipeline` is test-only; it also runs
  the native bake path on a DeBeOS builder ([#1157](https://github.com/felipedbene/Haiku-Graviton/pull/1157))
  and checks it against the cross build with `haiku-image-parity` ([#1140](https://github.com/felipedbene/Haiku-Graviton/pull/1140)).
- **Promotion:** the oven has no Approve or Promote stage. An oven candidate is promoted by hand with
  `graviton/scripts/haiku-canonical promote <ami-id>`, which moves the `canonical=true` tag to that
  one AMI and updates the SSM mirror.
- **Process:** [`graviton/docs/feature-cook-flow.md`](graviton/docs/feature-cook-flow.md) and the
  operator runbook [`graviton/ops/SOPs.md`](graviton/ops/SOPs.md) (build waves, publishing to green,
  builder AMIs).

## Repository layout

| Path | Contents |
|---|---|
| `src/`, `headers/`, `build/jam/`, `docs/` | The Haiku-derived tree: kernel, drivers, kits, servers, apps, Jam build |
| `src/system/kernel/arch/arm64/` | arm64 kernel: GICv3 ITS, MMU, EL2 setup |
| `src/add-ons/kernel/drivers/network/ether/ena/` | ENA driver; fault injector in `src/bin/ena_fault/` |
| `graviton/scripts/` | Launch, SSM, SSH, canonical, publish and test tooling, with `*-selftest` checks |
| `graviton/pipeline/` | CDK bake pipelines and the ops stack |
| `graviton/ops/` | Operator SOPs and state sync |
| `graviton/docs/` | Design notes and measurements; `graviton/docs/archive/` is history, not current state |
| `graviton/evidence/<issue>/` | Hardware evidence, one directory per issue |
| `graviton/go-arm64/` | Go for haiku/arm64, plus the native-tool port trees that each pin their own source repo: the SSM agent (`ssm-agent/`), the official CloudWatch agent (`cloudwatch-agent/`), the AWS CLI v2 (`aws-cli/`) and the CloudWatch host-metrics daemon (`debeos-cloudwatch/`) |
| `graviton/ports/`, `graviton/haikuports-patches/` | DeBeOS recipes and HaikuPorts patches |
| `data/artwork/debeos/` | Logo and marks |

## Ecosystem

| Repository | What it is | Role |
|---|---|---|
| [felipedbene/DeBeOS-RDP](https://github.com/felipedbene/DeBeOS-RDP) | Portable C++ remote-desktop client for `app_server`'s remote protocol | The client |
| [felipedbene/DeBeOS-RDP-swift](https://github.com/felipedbene/DeBeOS-RDP-swift) | Swift/AppKit macOS prototype client | Frozen prototype, read-only |
| [felipedbene/ladybird-haiku](https://github.com/felipedbene/ladybird-haiku) | Native [Ladybird](https://github.com/LadybirdBrowser/ladybird) browser engine port (its own engine, not WebKit): Skia CPU raster, the multi-process pipeline, live HTTPS rendering, `BSoundPlayer` audio, and a no-device GLES/EGL shim | The browser. Its patches, build recipe and renders live there |
| [felipedbene/amazon-ssm-agent](https://github.com/felipedbene/amazon-ssm-agent) | Fork of the official SSM agent, with the Haiku port on `haiku/<upstream tag>` branches | Source of the agent hpkg. `graviton/go-arm64/ssm-agent/SOURCE` pins the tag and commit that `cross-build.sh` builds ([#1177](https://github.com/felipedbene/Haiku-Graviton/issues/1177), [#1178](https://github.com/felipedbene/Haiku-Graviton/issues/1178)) |
| [felipedbene/aws-cli](https://github.com/felipedbene/aws-cli) | Haiku/arm64 port fork of the official AWS CLI v2 (the CLI builds unmodified; the branch adds only a `HAIKU.md`) | Source of the `aws_cli` hpkg providing `aws` ([`graviton/go-arm64/aws-cli/`](graviton/go-arm64/aws-cli/README.md)), which replaced the retired `debeos-aws`. `graviton/go-arm64/aws-cli/SOURCE` pins the upstream and forks that `build-install-tree.sh` builds. Status and evidence: [#1190](https://github.com/felipedbene/Haiku-Graviton/issues/1190) |
| [felipedbene/aws-crt-python](https://github.com/felipedbene/aws-crt-python) + [felipedbene/aws-c-io](https://github.com/felipedbene/aws-c-io) | Haiku build and `poll()` event-loop forks of the AWS Common Runtime | Make the CRT S3 transfer client work on Haiku (the default for `aws_cli`); why kqueue did not and `poll()` does is [#1203](https://github.com/felipedbene/Haiku-Graviton/issues/1203). Pinned in `aws-cli/SOURCE` |
| [felipedbene/debeos-cloudwatch](https://github.com/felipedbene/debeos-cloudwatch) | The CloudWatch host-metrics daemon (publishes to the `DeBeOS/Host` namespace), now in its own repo | Source of the `debeos_cloudwatch` hpkg the image bakes; `graviton/go-arm64/debeos-cloudwatch/SOURCE` pins the tag and commit ([#1186](https://github.com/felipedbene/Haiku-Graviton/issues/1186)) |
| [felipedbene/amazon-cloudwatch-agent](https://github.com/felipedbene/amazon-cloudwatch-agent) | Fork of the official CloudWatch agent, with the Haiku port on `haiku/<upstream tag>` branches (build and rebase steps in its `haiku/HAIKU.md`) | Source of the opt-in `amazon_cloudwatch_agent` hpkg (Logs, StatsD, ManageAgent). `graviton/go-arm64/cloudwatch-agent/SOURCE` pins the tag and commit that `package/build-hpkg.sh` builds. Host metrics move to it from `debeos-cloudwatch` once gopsutil is ported ([#1205](https://github.com/felipedbene/Haiku-Graviton/issues/1205)) |
| [felipedbene/haiku-mgmt-agent](https://github.com/felipedbene/haiku-mgmt-agent) | The interim from-scratch SSM-compatible agent | Legacy, superseded by the official agent port |
| [felipedbene/haiku-on-ec2](https://github.com/felipedbene/haiku-on-ec2) | The first native boot of Haiku on Graviton (Aug 2026) | History |

A repository's archived state is shown on its GitHub page.

## Contributing

GitHub issues in this repo are the tracker. Search open and closed issues before filing
(rules in [AGENTS.md](AGENTS.md#issue-tracking)). Changes land on topic branches as a draft PR
against `graviton`, get an independent review, and are squash-merged. Behaviour or performance
claims need real-Graviton evidence committed under `graviton/evidence/<issue>/`. Commit subjects
follow `area: imperative subject` (`arm64: …`, `ena: …`, `tooling: …`). Never commit to
`graviton` directly.

## Licence

Haiku's code is under the MIT licence with its authors' copyright, and some files carry other
licences (see [`License.md`](License.md) and each file's header). Ported software keeps its own
licence, for example Apache-2.0 for amazon-ssm-agent.
