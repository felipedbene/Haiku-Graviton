<img src="data/artwork/debeos/debeos-logo-256.png" alt="DeBeOS" width="180" align="right">

# DeBeOS

DeBeOS is an independent operating system descended from [Haiku](https://www.haiku-os.org/)
and BeOS. It is ARM-first: AWS Graviton (arm64 EC2) is the current target, and Raspberry Pi
and RISC-V are on the [roadmap](ROADMAP.md).

Most of the code is still Haiku's, under Haiku's licence. DeBeOS does not track or merge from
upstream Haiku. A read-only `haiku-upstream` remote is kept for lineage only. Work here is
DeBeOS's own implementation, not a patch queue for Haiku (see [AGENTS.md](AGENTS.md)).

The project is built with heavy [Claude Code](https://claude.com/claude-code) assistance. Claims
about hardware behaviour are backed by logs under [`graviton/evidence/`](graviton/evidence/),
one directory per issue.

## Status

Region: **us-east-2** only. The golden image is the one self-owned AMI tagged `canonical=true`.
On 2026-12-14 that is `ami-0883fe98dbcfd649d` (`haiku-oven-1797280645`), an oven native bake
(`bake-path=native`) of trunk `9b60e470ce`, promoted by hand. Its perf-gate tags read 4945.8 Mbit/s
receive and 4962.4 Mbit/s transmit at MTU 9001.

The rows below were verified on test builds of trunk changes (the kernel, `haiku` package and loader
of the PR under test swapped into a canonical-derived AMI), not on the canonical AMI itself. The
evidence names the exact build.

| EC2 type | State | Evidence |
|---|---|---|
| c7g.large, c8g.large, c9g.large (Nitro) | Boot, ENA on MSI-X, NVMe, SSM Online (#1175 test build `4a8b01955d`) | [`evidence/1172/`](graviton/evidence/1172/), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) |
| c7g.metal (Graviton3, 64 CPUs) | Boot, NVMe and ENA on MSI-X, SSM Online (#1164 and #1175 test builds) | [`evidence/1161/`](graviton/evidence/1161/), [`evidence/1172/`](graviton/evidence/1172/) |
| c8g.metal-24xl (Graviton4, 96 CPUs) | Boots on trunk since [#1164](https://github.com/felipedbene/Haiku-Graviton/pull/1164) (EFI loader, RAM above 512 GiB) and [#1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) (MSI DeviceID from the IORT). The current canonical AMI predates #1175, so on it MSI-X is not delivered and the box has no network | [`evidence/1161/`](graviton/evidence/1161/), [`evidence/1172/`](graviton/evidence/1172/), [acceptance](https://github.com/felipedbene/Haiku-Graviton/pull/1175#issuecomment-7713149601) |
| c9g.metal-48xl (192 CPUs) | Not validated; more CPUs than `SMP_MAX_CPUS` (128) | [#1181](https://github.com/felipedbene/Haiku-Graviton/issues/1181) |

What works, and where it is shown:

- **Kernel:** SMP (PSCI), GICv3 with ITS and MSI-X, MSI DeviceIDs from the ACPI IORT (`src/system/kernel/arch/arm64/`, `src/add-ons/kernel/busses/pci/ecam/IORT.cpp`).
- **Devices:** ENA network driver at MTU 9001 (`src/add-ons/kernel/drivers/network/ether/ena/`), NVMe EBS root, ACPI power button for a clean EC2 stop, and a root filesystem that grows to the EBS volume on first boot.
- **Management:** the official [amazon-ssm-agent](graviton/go-arm64/ssm-agent/README.md) port: Run Command and Session Manager shell ([`evidence/1170/`](graviton/evidence/1170/)); PVRE and Chronicle associations COMPLIANT and `AWS:Application` inventory from installed hpkgs ([`evidence/1169/`](graviton/evidence/1169/)).
- **Metrics:** `debeos-cloudwatch` is in the image and publishes namespace `DeBeOS/Host` every 60 s (CPU, memory, disk, network, threads); see [`graviton/docs/cloudwatch-metrics-bake.md`](graviton/docs/cloudwatch-metrics-bake.md).
- **Packages:** `pkgman` against the green DeBeOS repo at `http://packages.debene.dev/arm64`, pre-registered in the image. Green held 3298 packages after the #1169 publish ([`evidence/1169/`](graviton/evidence/1169/)).
- **Remote desktop:** `app_server`'s remote interface streams drawing commands to a client; see [`graviton/docs/remote-desktop-broker.md`](graviton/docs/remote-desktop-broker.md) and [DeBeOS-RDP](https://github.com/felipedbene/DeBeOS-RDP).

Known gaps:

- The canonical AMI `ami-0883fe98dbcfd649d` ships `amazon_ssm_agent-3.3.3270.0-8`, which reports AgentVersion `3.3.0.0`. Revision `-9`, built from the fork, reports `3.3.3270.0` and has been in green since 2026-12-14; update a running box with `pkgman update amazon_ssm_agent`. The canonical AMI picks it up at its next promotion ([#1177](https://github.com/felipedbene/Haiku-Graviton/issues/1177), [PR #1182](https://github.com/felipedbene/Haiku-Graviton/pull/1182)).
- `AWS-RunPatchBaseline` reports Success with every step skipped; there is no Haiku patch path yet (see the [agent README](graviton/go-arm64/ssm-agent/README.md)).
- The canonical image does not ship `debeos-aws` (install it with `pkgman install debeos_aws`), and there is no `aws` CLI package.
- c8g.metal-24xl needs a canonical AMI built after #1175; c9g.metal is open (#1181).
- Everything else open is in the tracker: `gh issue list`.

## Quick start

Run these from a checkout, with AWS credentials for the project account and `AWS_REGION=us-east-2`.

```bash
graviton/scripts/haiku-canonical check            # exactly one AMI is canonical=true
graviton/scripts/haiku-launch                     # c7g.large from the canonical AMI, private subnet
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
pkgman install -y gcc make cmake ninja python3.14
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
  one AMI and updates the SSM mirror. The current canonical was promoted this way.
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
| `graviton/go-arm64/` | Go for haiku/arm64, the SSM agent port (`ssm-agent/`) and `debeos-aws` |
| `graviton/ports/`, `graviton/haikuports-patches/` | DeBeOS recipes and HaikuPorts patches |
| `data/artwork/debeos/` | Logo and marks |

## Ecosystem

| Repository | What it is | Status |
|---|---|---|
| [felipedbene/DeBeOS-RDP](https://github.com/felipedbene/DeBeOS-RDP) | Portable C++ remote-desktop client for `app_server`'s remote protocol | Current client |
| [felipedbene/DeBeOS-RDP-swift](https://github.com/felipedbene/DeBeOS-RDP-swift) | Swift/AppKit macOS prototype client | Frozen, archived (read-only) |
| [felipedbene/ladybird-haiku](https://github.com/felipedbene/ladybird-haiku) | Native [Ladybird](https://github.com/LadybirdBrowser/ladybird) browser engine port (independent, not WebKit) — Skia CPU raster, multi-process pipeline, live HTTPS rendering, `BSoundPlayer` audio, no-device GLES/EGL shim | Builds and renders live sites. Was `graviton/ports/ladybird` + `graviton/ladybird` here; that copy is removed and the repo is the only home |
| [felipedbene/amazon-ssm-agent](https://github.com/felipedbene/amazon-ssm-agent) | Fork of the official SSM agent; Haiku port on branch `haiku/3.3.3270.0`, tag `3.3.3270.0-haiku.1` | In use. `graviton/go-arm64/ssm-agent/SOURCE` pins that tag and commit, and `cross-build.sh` builds the hpkg from it ([#1177](https://github.com/felipedbene/Haiku-Graviton/issues/1177), [PR #1182](https://github.com/felipedbene/Haiku-Graviton/pull/1182), merged). Upgrade to 3.3.6133.0: [#1178](https://github.com/felipedbene/Haiku-Graviton/issues/1178) |
| AWS CLI | Today: `debeos-aws` ([`graviton/go-arm64/debeos-aws/`](graviton/go-arm64/debeos-aws/README.md)), a small native S3 and CloudFront client, hpkg `debeos_aws` | A spike showed the official aws-cli v1 1.46.3 runs on DeBeOS under python3.14. v2 works with the classic transfer client once `awscrt` is built with Haiku patches; its CRT transfer client fails (the kqueue event loop does not work on Haiku). The port from pinned forks is planned in [#1190](https://github.com/felipedbene/Haiku-Graviton/issues/1190); no repo yet |
| CloudWatch | Today: `debeos-cloudwatch`, an hpkg in the image; its source is on [haiku-mgmt-agent](https://github.com/felipedbene/haiku-mgmt-agent) branches | Planned: its own repo ([#1186](https://github.com/felipedbene/Haiku-Graviton/issues/1186)) and an amazon-cloudwatch-agent fork for StatsD and Logs ([#1187](https://github.com/felipedbene/Haiku-Graviton/issues/1187)). Neither repo exists yet |
| [felipedbene/haiku-mgmt-agent](https://github.com/felipedbene/haiku-mgmt-agent) | The interim from-scratch SSM-compatible agent | Archived; superseded by the official SSM agent port |
| [felipedbene/haiku-on-ec2](https://github.com/felipedbene/haiku-on-ec2) | The first native boot of Haiku on Graviton (Aug 2026) | Archived |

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
