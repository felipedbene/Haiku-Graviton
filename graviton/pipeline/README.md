# haiku-graviton bake pipeline (CDK)

A cloud-native, IaC-defined replacement for the manual / SSM-driven bake that
turns the `graviton` branch of Haiku into a reachable arm64 EC2 AMI. This is a
self-contained **public AWS CDK** app (TypeScript, `aws-cdk-lib`) — it is a
personal AWS/GitHub project and deliberately uses **no** Amazon-internal
constructs.

> Nothing here is deployed for you. `cdk synth`/`diff` are safe; `cdk deploy`
> and the bake it drives are the operator's call. See **Deploying** below.

---

## Why a CDK pipeline and not EC2 Image Builder

**Decision: CDK-defined CodePipeline. Image Builder is the wrong tool for this
workload.**

EC2 Image Builder's model is: *launch an instance of a **base AMI**, run
components on it to customize/harden it, snapshot the result.* It assumes the OS
you are imaging already boots as an EC2 instance and that "building" means
running steps *inside* that running OS.

Our bake is neither of those things:

1. **It is a cross-build of a foreign OS on a Linux host.** Haiku for arm64 is
   produced by `configure --build-cross-tools arm64` + `jam @minimum-mmc` on an
   Ubuntu/Graviton builder, with OpenSSH cross-built into an `hpkg` and injected
   via `graviton/ssh/UserBuildConfig`. There is no running Haiku instance to run
   "components" in, and Image Builder cannot drive a `jam` cross-compile.
2. **The artifact reaches EC2 via disk-image import, not a base AMI.** The `.mmc`
   build output is converted MBR→GPT (`make-gpt-image.sh`) and turned into an AMI
   with `ec2 import-snapshot` + `ec2 register-image`. Image Builder has no
   equivalent of "import this raw disk I produced elsewhere."

Image Builder *could* only play a role **after** a Haiku base AMI already exists
— e.g. a customization component layered onto a booted Haiku instance. But Haiku
on EC2 is headless and managed over SSH; there is no in-guest agent/SSM story to
run Image Builder components, and every customization we need
(`openssh`, launch jobs, the desktop bringup, the single-owner-of-port-22 fix)
must happen **at image-assembly time inside `jam`**, not by mutating a booted
instance. So even the "layer a component" option buys nothing here.

The bake is a *build + disk-image import* pipeline, which maps cleanly onto
**CodePipeline + CodeBuild** (build) and a CodeBuild/Lambda control-plane step
(import + register + tag). That is what this app models.

**Honest tradeoff:** choosing CDK/CodePipeline means we own the builder
environment (the arm64 Ubuntu image, the cross-tools cache, the `jam` recipe)
and the import/register orchestration ourselves — Image Builder would have
managed a build instance lifecycle for us. For a cross-built foreign OS that is
the right trade: Image Builder's managed lifecycle is worthless when it can't
perform the actual build step.

---

## Architecture

```
GitHub (fork/branch)            CodeBuild arm64 (Graviton, Ubuntu 24.04)
  graviton branch  ──Source──▶  CrossBuild
                                  configure --build-cross-tools arm64  (S3-cached)
                                  jam @minimum-mmc            (pass 1: stage pkgs)
                                  build-openssh-arm64.sh      (OpenSSH -> hpkg)
                                  cp UserBuildConfig ; jam @minimum-mmc (pass 2)
                                  make-gpt-image.sh           (MBR .mmc -> GPT raw)
                                        │  artifact: haiku-ec2.raw
                                        ▼
                                CodeBuild  Register
                                  s3 cp raw -> import/
                                  ec2 import-snapshot ; wait
                                  ec2 register-image  arm64/uefi/ena/hvm /dev/xvda
                                  tag candidate=true   (canonical NOT set)
                                        │  exports AMI_ID
                                        ▼
                                CodeBuild  Test  (hardware regression gate)
                                  run-instances peer from the canonical AMI (SSM)
                                  run-instances c7g.large from $AMI_ID
                                  wait for sshd (via the peer over SSM)
                                  nettput both directions; assert MTU + floors
                                  stop-instances ; wait 'stopped'  (time it)
                                  start-instances ; assert sshd answers again
                                  terminate candidate + peer from an EXIT trap, always
                                        │
                                        ▼
                                Manual Approval  ◀── human gate for canonical
                                        │
                                        ▼
                                CodeBuild  Promote
                                  graviton/scripts/haiku-canonical promote $AMI_ID
                                  haiku-canonical check  (single-canonical invariant)
```

The **oven** (`HaikuGravitonOvenPipeline`) is this same graph truncated after
`Test` — no Approve, no Promote, no Promote project, and no role able to move the
canonical tag. See ["The oven"](#the-oven-a-test-only-pipeline-that-cannot-promote).

The buildspecs (`buildspecs/*.yml`) are intentionally thin — they invoke the
**existing** vendored recipe rather than reimplementing it:
`graviton/ssh/build-openssh-arm64.sh`, `graviton/ssh/UserBuildConfig`,
`graviton/builder/make-gpt-image.sh`, and `graviton/scripts/haiku-canonical`.

### Files

| Path | Purpose |
|---|---|
| `bin/pipeline.ts` | CDK app entrypoint; loads config, instantiates the trunk, the `{2,3,4}` variants and the test-only oven. |
| `lib/config.ts` | All parameters (account/region/branch/compute/repos), from CDK context with env fallbacks. Nothing hardcoded, no secrets. |
| `lib/haiku-graviton-pipeline-stack.ts` | The pipeline, its CodeBuild projects, least-privilege IAM, the S3 work bucket, and the manual approval gate. `testOnly` builds the oven variant: no Approve/Promote and an explicit IAM Deny on canonical mutation. |
| `buildspecs/cross-build.yml` | Cross-tools + OpenSSH + two-pass `jam @minimum-mmc` + `make-gpt-image.sh`. |
| `buildspecs/register-image.yml` | Invokes the import/register helper; exports `AMI_ID`. |
| `buildspecs/perf-test.yml` | Thin wrapper around `graviton/scripts/haiku-perf-gate`; records the verdict onto the AMI, plus a run-scoped straggler sweep for a container killed mid-run. |
| `buildspecs/promote.yml` | Runs `haiku-canonical promote` + `check`. **Not referenced by the oven.** |
| `scripts/import-and-register.sh` | `import-snapshot` → `register-image` (arm64/uefi/ena) → candidate tags (+ `oven=true` in the oven lane). |
| `scripts/tag-gate-result.sh` | Stamps the perf gate's verdict and measured throughput onto the AMI, on both the pass and fail paths. |

---

## Parameters

Set in `cdk.json` `context`, or override per-invocation with `-c key=value`
(or the matching env var). Required ones have no safe default:

| Context key | Env | Default | Notes |
|---|---|---|---|
| `haiku:account` | `HAIKU_ACCOUNT` | `CDK_DEFAULT_ACCOUNT` | The account your credentials point at. Not written down in this repo — it is public. Not set in `cdk.json`, and must not be added back as an empty string (an empty context value wins over the default). |
| `haiku:region` | `HAIKU_REGION` | `AWS_REGION`, then `AWS_DEFAULT_REGION`, then `us-east-2` (`DEFAULT_REGION`) | Not set in `cdk.json`, so the standard AWS variables reach it. `CDK_DEFAULT_REGION` (the profile's configured region) is deliberately ignored. `us-west-2` stays the naming home (`HOME_REGION`): outside it, account-global IAM names gain a `-<region>` suffix, `DebeosOpsStack` references the state table instead of creating one (a global-table replica; `-c importPackageStateTable=` overrides), and `BuildVpc` takes that region's range from `BUILD_VPC_CIDRS` in `lib/ops-stack.ts`. |
| `haiku:publishBucketName` | `HAIKU_PUBLISH_BUCKET` | SSM `/debeos/repo/bucket` | The package repo (green + blue pools). ONE bucket for every region; unset, `DebeosOpsStack` reads the parameter at deploy time, and a missing parameter fails the deploy. |
| `haiku:repoRegion` | `HAIKU_REPO_REGION` | SSM `/debeos/repo/region` | The repo bucket's region, handed to the publish and promote jobs as `HAIKU_REPO_REGION`. |
| `haiku:ssmOutBucketName` | `HAIKU_GRAVITON_BUCKET` | `haiku-graviton-<account>-<region>` | Bucket the builder's role writes `ssm-run` output to; the Test stage is granted read on it. Derived from the two rows above, so it needs no configuration. Same env var the scripts under `graviton/` honour. |
| `haiku:repoOwner` | `HAIKU_REPO_OWNER` | — **required** | GitHub owner of the DeBeOS repository. |
| `haiku:repoName` | `HAIKU_REPO_NAME` | `haiku` | |
| `haiku:branch` | `HAIKU_BRANCH` | `graviton` | |
| `haiku:connectionArn` | `HAIKU_CONNECTION_ARN` | — **required** | CodeConnections GitHub connection ARN. |
| `haiku:buildComputeType` | `HAIKU_BUILD_COMPUTE` | `BUILD_GENERAL1_2XLARGE` | ~72 vCPU/144 GB arm64, comparable to the `c7g` builder. This is the "instance type" knob for the cross-build. |
| `haiku:registerComputeType` | `HAIKU_REGISTER_COMPUTE` | `BUILD_GENERAL1_LARGE` | Register's compute type. Register does no real CPU work — it uploads the ~20 GiB raw image and polls `import-snapshot` — so this buys **network baseline**, not compute: the upload was capped at ~1.1 Gbps on SMALL, its container's baseline, and s5cmd's parallel multipart did not help (issue #152). ARM has **no MEDIUM** (SMALL/LARGE/XLARGE/2XLARGE only), so LARGE is the smallest bump. Set back to `BUILD_GENERAL1_SMALL` to trade the ~1–2 min upload saving for the lower rate. |
| `haiku:buildImage` | `HAIKU_BUILD_IMAGE` | `public.ecr.aws/ubuntu/ubuntu:24.04` | Must be arm64 Ubuntu 24.04 to match the validated bake host. |
| `haiku:buildtoolsRepo` / `Branch` | | haiku/buildtools | arm64 cross-tools sources. |
| `haiku:haikuOnEc2Repo` / `Branch` | | felipedbene/haiku-on-ec2 | **vestigial.** Nothing reads these any more (see below); left in place because removing them replaces all four CodeBuild projects. |
| `haiku:haikuRevision` | `HAIKU_REVISION` | `hrev59996` | stamped into the build + a tag. |
| `haiku:rootVolumeBytes` | `HAIKU_ROOT_VOLUME_BYTES` | `2147483648` | 2 GiB root volume. |
| `haiku:workBucketName` | (context only, **not** env) | (generated) | **leave empty.** See the warning below. |

> **Do not name the work bucket, and do not set `HAIKU_WORK_BUCKET`.** A bucket
> name is a replacement-triggering CloudFormation property, so changing it — in
> either direction, including setting it to the name the bucket already has —
> destroys and recreates the bucket, and the recreate collides with the retained
> original. This bit once: a deploy from a shell that did not export
> `HAIKU_WORK_BUCKET` renamed the bucket, which orphaned the `vmimport`
> authorization the Register stage depends on (it cannot import a snapshot from a
> bucket `vmimport` cannot read) and stranded the cross-tools cache in the old
> bucket. Nothing was lost — the bucket is `RETAIN` — but the next bake would have
> failed. An always-generated name cannot drift with whoever is deploying.
>
> Consequence: after a *first* deploy, read `WorkBucketName` from the stack
> outputs and authorize `vmimport` against that name, rather than choosing a name
> up front. There is a policy per bucket on the `vmimport` role
> (`vmimport-haiku-work`, `vmimport-haiku-work2`, ...) for exactly this reason.

| `haiku:peerInstanceProfile` | `HAIKU_PEER_INSTANCE_PROFILE` | `AWSSupportPatchwork-SSMRoleForInstances` | Instance profile the Test stage launches its self-provisioned peer/driver with (from the canonical AMI). Must carry `AmazonSSMManagedInstanceCore` so the peer answers SSM. There is no persistent builder any more — the peer is created and torn down each run. |
| `haiku:testSubnetId` / `testSecurityGroupId` | `HAIKU_TEST_SUBNET` / `HAIKU_TEST_SG` | project subnet / `haiku-graviton-test` | where the perf gate boots the candidate. |
| `haiku:testInstanceType` | `HAIKU_TEST_TYPE` | `c7g.large` | **never a t-family type** — burstable CPU throttles once credits run out, which corrupts the CPU-cost-per-byte measurement. |
| `haiku:minReceiveMbps` / `minTransmitMbps` | `HAIKU_MIN_RX_MBPS` / `HAIKU_MIN_TX_MBPS` | `3000` / `2000` | regression floors, well under the measured ~4950/~4490. |

The **only** credential is the CodeConnections ARN — a reference to a connection
you authorize once in the console, not a secret in the tree. The Ed25519
`authorized_keys` handling is untouched: it stays baked in by
`UserBuildConfig`/`build-openssh-arm64.sh` exactly as in the recipe (IMDS merge
at boot, baked key as fallback).

---

## Prerequisites before a deploy would work

1. **CDK bootstrap** the account/region once:
   `cdk bootstrap "aws://$(aws sts get-caller-identity --query Account --output text)/${HAIKU_REGION:-${AWS_REGION:-${AWS_DEFAULT_REGION:-us-east-2}}}"`.
   Run it from outside this directory (or pass `--qualifier`): `cdk.json` sets
   the `debeosops` qualifier, so a bootstrap run here targets `CDKToolkit-DeBeOSOps`
   only when you also pass `--toolkit-stack-name CDKToolkit-DeBeOSOps`.

   **Every region, us-west-2 included,** needs the two `/debeos/repo/{bucket,region}`
   parameters before its next `DebeosOpsStack` deploy: they name the ONE repo
   (`haiku-graviton-hpkg-<account>-us-east-2`, `us-east-2`) wherever the stack
   runs, and a deploy without them fails rather than publishing elsewhere.

   **A second region** additionally needs, before `DebeosOpsStack` deploys there:
   the three `/debeos/onprem/*` parameters; `/debeos/bake/workbucket-arn` (written
   by that region's trunk bake pipeline, or a placeholder until one exists -- the
   trunk stack creates the parameter itself, so delete the placeholder immediately
   before its first deploy, or CloudFormation fails on the existing name);
   `/haiku-graviton/{canonical,builder}-ami-id` and the AMIs behind them; the
   `haiku-uaf-ed25519` key pair and the `haiku-graviton/baron-ssh-key` secret the
   perf gate uses; the `haiku-graviton-<account>-<region>` work bucket with
   `tools/` seeded; and a `debeos-package-state` global-table replica added from
   the writer table in us-east-2 (`aws dynamodb update-table --region us-east-2 --table-name
   debeos-package-state --replica-updates 'Create={RegionName=<region>}'`, after
   enabling a NEW_AND_OLD_IMAGES stream). The stack deploys without the replica
   and the build wave fails at runtime until it exists. Do not carry
   `HAIKU_TEST_SUBNET` / `HAIKU_TEST_SG` over from another region.
2. **CodeConnections GitHub connection** — create in the console, complete the
   GitHub handshake, paste its ARN into `haiku:connectionArn`.
3. **`vmimport` role** — already exists in this account (`arn:aws:iam::<account-id>:role/vmimport`).
   Its policy must allow reading the import objects. After the first synth/deploy
   you get the exact ARN as a stack output (`VmimportPolicyHint`); ensure the
   role's policy includes, for the work bucket:
   ```json
   { "Effect": "Allow",
     "Action": ["s3:GetObject", "s3:GetBucketLocation", "s3:GetBucketAcl"],
     "Resource": ["arn:aws:s3:::<workBucket>", "arn:aws:s3:::<workBucket>/import/*"] }
   ```
   (Do **not** let this app rewrite the shared `vmimport` role — authorize it out of band.)

---

## Deploying (left to the operator)

```sh
cd graviton/pipeline
npm install
npx cdk synth        # safe — no AWS calls, emits CloudFormation
npx cdk diff         # safe — compares against deployed state
# --- everything below creates/changes AWS resources; operator's call ---
npx cdk deploy \
  -c haiku:repoOwner=<you> \
  -c haiku:repoName=<repo> \
  -c haiku:connectionArn=arn:aws:codeconnections:<region>:<account-id>:connection/<uuid>
```

The connection is regional: a pipeline in another region needs its own,
approved in that region's console.

`haiku:account` is not passed: it defaults to `CDK_DEFAULT_ACCOUNT`, which the CDK
CLI sets from the credentials you are already using. The connection ARN and the
builder instance id are not stored in `cdk.json` because both embed identifiers
this repository does not carry; pass them per deploy, or export `HAIKU_*`.
`haiku:repoName` defaults to `haiku`, which is not this fork's name — pass it too.

> **`DebeosOpsStack` reads its on-prem VPN settings from SSM.** The customer
> gateway IP, the VPN's static route and the `BuilderSg` on-prem range come from
> the String parameters `/debeos/onprem/public-ip`, `/debeos/onprem/cidr` and
> `/debeos/onprem/sg-cidr` in the target region, resolved by CloudFormation at
> deploy time (`ONPREM_PARAMS` / `resolveOnPrem` in `lib/ops-stack.ts`). The VPN
> is always synthesized: a missing parameter **fails the deploy** instead of
> silently deleting the VPN, which is what forgetting the old
> `-c onPremPublicIp` flag used to do. `-c onPremPublicIp` / `onPremCidr` /
> `onPremSgCidr` still override the parameters; `-c noVpn=true` is the one
> deliberate way to deploy without a VPN. A wrong public IP still REPLACES the
> customer gateway (new tunnel IPs and PSKs), so change the parameter only to
> match the on-prem router.
>
> **The first deploy after this change shows the customer gateway and the static
> route as "may be replaced"**, because their properties change from literals to
> SSM references. CloudFormation compares resolved values, so with the parameters
> holding the live values nothing is replaced. Confirm that with a change set
> before executing (`cdk deploy DebeosOpsStack --no-execute`, then
> `aws cloudformation describe-change-set` showing no `Replacement: True` on the
> CustomerGateway, VPNConnection or VPNConnectionRoute). See
> [`graviton/docs/remote-desktop-public-endpoint.md`](../docs/remote-desktop-public-endpoint.md)
> → *Context flags are not optional*.

> **Deploy from a `graviton` checkout that is synced with `origin`.** The
> CodeBuild environment this deploy bakes in — the root volume size
> (`rootVolumeBytes`), the image size, whether the perf-gate **Test** stage
> exists — comes from the branch you run `cdk deploy` *on*, independently of the
> branch the pipeline later pulls as its git *source*. Deploying from a stale
> topic branch silently regresses the live pipeline (it can reset
> `rootVolumeBytes` to an old value and delete the Test stage). Before deploying,
> confirm `git rev-parse graviton` equals `origin/graviton` and that `cdk.json`
> shows the intended `rootVolumeBytes`.

A bake run is **manual**: `triggerOnPush` is off (bakes are expensive), so start
executions from the CodePipeline console/CLI. When the pipeline reaches
**Approve**, review the candidate AMI id (surfaced in the approval message as
`#{reg.AMI_ID}`) — boot-test it — then approve to run **Promote**.

### Validating a candidate without the promotion gate

> For *routine* PR validation, use the **oven** pipeline instead — it bakes and
> hardware-tests a candidate and structurally cannot promote, so it needs no care
> taken around the canonical tag. See
> ["The oven"](#the-oven-a-test-only-pipeline-that-cannot-promote). What follows is
> the by-hand path, still the right one when the gate apparatus itself is down.

The **Register** stage tags the new AMI `candidate=true` *before* Test/Approve/
Promote, so a candidate can be validated even when the Test stage cannot run
(e.g. the perf-gate apparatus is unavailable — it self-provisions an ephemeral
peer per run, so an apparatus failure there does not block manual validation):

1. Find it: `aws ec2 describe-images --owners self --filters Name=tag:candidate,Values=true`.
2. Launch an instance from it on the instance type you care about, boot, and run
   a representative workload. For the developer image that means a **parallel**
   `cargo build` of a real project while watching `df` for headroom — the
   [out-of-space post-mortem](../docs/archive/arm64-native-build-out-of-space.md)
   explains why a too-small root partition looks like build corruption.
3. Promote when satisfied — `graviton/scripts/haiku-canonical promote <ami-id>`
   (atomic; preserves the single-canonical invariant) — or approve the pipeline's
   Approve step to run Promote.

### What deploying creates

- 1 **CodePipeline** (V2) with 5 stages.
- 4 **CodeBuild** projects (cross-build 2XLARGE arm64; register LARGE arm64 — bandwidth for the raw-image upload, #152; perf-test + promote SMALL arm64).
- 1 **S3** work bucket (raw image + cross-tools cache; retained on stack delete).
- 3 **CloudWatch Logs** groups (1-month retention).
- **IAM** roles for the pipeline + each CodeBuild project (see below) and the
  CDK-managed artifact bucket + pipeline role.

### Least privilege

- **CrossBuild** role: read/write only the `cache/*` prefix of the work bucket +
  its log group. No EC2/AMI permissions — it only compiles.
- **Register** role: read/write `import/*`; `ec2:ImportSnapshot`,
  `Describe{ImportSnapshotTasks,Snapshots,Images}`, `RegisterImage`, and
  `CreateTags`, all constrained to the stack's own region (us-east-2 for the live
  pipelines) via an `aws:RequestedRegion` condition. (These EC2 actions don't support resource-level scoping, so the
  region condition is the tightest available bound.)
- **PerfTest** role: `RunInstances`/`DescribeInstances`/`DescribeImages`/
  `CreateTags` region-scoped (the gate launches two ephemeral instances — the
  candidate and its self-provisioned peer). The peer is launched from the
  canonical AMI, so the role also has `ssm:GetParameter` on the one canonical-AMI
  parameter and `iam:PassRole` (conditioned `iam:PassedToService=ec2.amazonaws.com`)
  on the peer's instance-profile role. `ssm:SendCommand` is granted in two
  statements: one for the `AWS-RunShellScript` document (region-scoped), and one
  for the peer instance scoped by its launch tags via `ssm:resourceTag/*`
  (`Name=haiku-perf-gate-peer`, `ephemeral=true`, `Project=haiku-graviton`) —
  the peer's id is not known at deploy time, so a tag condition replaces a fixed
  instance ARN. The instance-lifecycle actions are conditioned on
  `ec2:ResourceTag/ephemeral=true` **and** `ec2:ResourceTag/Name`: `Terminate`
  allows both `haiku-perf-gate` and `haiku-perf-gate-peer` (it tears both down),
  while `Stop`/`Start` stay scoped to `haiku-perf-gate` alone (only the candidate
  is cycled). So the gate can only cycle instances it launched itself; without
  the condition an unattended stage would hold the right to stop or terminate any
  instance in the account. Unit tests assert the tag condition on every lifecycle
  grant (including a negative test that fails if a future grant is added without
  it), that `SendCommand` on any instance target is tag-scoped, and that
  `PassRole` is scoped to EC2 and the peer role.
- **Promote** role: only `ec2:DescribeImages` + `CreateTags` + `DeleteTags`,
  region-scoped. This is the sole role allowed to mutate the `canonical` tag.

### Rough cost

Dominated by the cross-build. `BUILD_GENERAL1_2XLARGE` arm64 is ~$0.20/min;
a cold build (cross-tools ~1h + two `jam` passes) is roughly **$25–40** of
CodeBuild, a warm build (cross-tools restored from S3) considerably less. Add
negligible S3 (a couple GB of raw image, expired after 14 days, plus the
cross-tools cache), the EBS snapshot created by the import, and near-zero
CodePipeline/Logs. The registered AMI + its snapshot incur ongoing EBS snapshot
storage (~$0.05/GB-month) until deregistered.

---

## The hardware regression gate (Test stage)

All the logic is in `graviton/scripts/haiku-perf-gate`, which takes an AMI id and
runs standalone — that is how it gets debugged:

```sh
HG_TEST_SG=<the stack's PerfGateTestSecurityGroupId output> AWS_REGION=us-east-2 \
  bash graviton/scripts/haiku-perf-gate <ami-id>
```

Resolve the AMI by its `canonical=true` tag, never by newest creation date.

What it asserts, and how hard:

| Check | On failure | Why |
|---|---|---|
| sshd answers after first boot | **fail** | A candidate that never comes up is a dead image. |
| interface negotiates MTU 9001 | **fail** | Jumbo negotiation has regressed before. |
| receive ≥ 3000 Mbit/s | **fail** | Floor, vs ~4950 measured. |
| transmit ≥ 2000 Mbit/s | **fail** | Floor, vs ~4490 measured. |
| sshd answers again after a stop/start | **fail** | See below. |
| the stop finished inside EC2's ACPI grace period | **warn** | See below. |

Every floor sits far below the measured figure on purpose. This is a *regression*
gate, not a benchmark: a gate that trips on ordinary variance gets switched off by
whoever it wakes up, and then it guards nothing. It exists to catch "the network
is broken" and "we lost a factor of two".

### Why the stop/start case exists

A data-loss bug shipped straight past the throughput-only version of this gate.
The image measured perfectly and then could not survive being stopped: it came
back answering ping in 0.17 ms with nothing listening on `:22`.

The cause was a generic kernel bug. `vm_page_writer.cpp` treated
`BinarySemaphore::Wait()` returning false on **timeout** as "nothing to do" — but
that timeout *is* the periodic flush, so a modified-page queue holding fewer than
256 pages was never written to disk at all. BFS journals the inode but not file
data, so the sshd host key came back with the correct size, mode and mtime and
411 bytes of zeros, and `sshd_boot.sh` only regenerated it `if [ ! -f ]` — a
zeroed file exists. Ping answered because the kernel was healthy; only the disk
had lied. The decisive experiment: the same AMI, given a single `sync` before the
stop, came back with `:22` open in ~15 s.

Throughput is measured on a machine that never went down, so it is structurally
blind to whether writes reached the disk. Cycling the instance is the only thing
that sees it. The gate deliberately runs **no `sync`** of its own — the point is
to test the image as it will ship. Before the fix this failed 100% of the time,
which is what makes it a test rather than a coin toss.

### Why the shutdown timing is only a warning

EC2 asks a guest to shut down by pressing the virtual ACPI power button and
allows roughly 3–4 minutes before cutting power regardless, so the duration of
the stop is a free second signal: tens of seconds means the guest handled the
event (the `pl061_acpi_event` driver did its job), while consuming the whole
grace period means nobody answered and EC2 pulled the plug.

That is reported loudly but **does not fail the build**. `pl061_acpi_event` is
new, and an unclean stop does not by itself produce a bad image — the stop/start
assertion is what protects the data, and it stays a hard failure. Failing on the
timing would let a brand-new driver block every bake, and a gate that blocks
every bake gets switched off, which would cost us the assertion that does matter.
Promote it to a failure once the driver has a few clean bakes behind it.

### Wall clock and the CodeBuild timeout

Measured by hand against the canonical AMI:

| Outcome | Wall clock | Where it goes |
|---|---|---|
| pass | **~2.5 min** | boot ~30 s, measure ~60 s, clean stop 32 s, second boot ~30 s |
| stop/start failure | **~14 min** | the stop burns EC2's full ~4 min grace period, then the sshd wait burns its whole 420 s budget on a node that will never answer |

It was ~90 s before the stop/start check. The power cycle is what costs the extra
minutes and there is no way to shorten it.

Every wait in the script is bounded by an explicit wall-clock budget
(`HG_BOOT_WAIT_SECS` 420, `HG_STOP_WAIT_SECS` 600, `HG_START_WAIT_SECS` 300, plus
a 900 s measurement) rather than an attempt count, so the script has a knowable
ceiling of about **46 minutes**. The CodeBuild timeout is **75 minutes** — it must
sit above the script's own ceiling, because if CodeBuild kills the container first
the `EXIT` trap never runs and the ephemeral instance leaks, which is exactly what
the trap exists to prevent. `buildspecs/perf-test.yml` still sweeps stragglers in
`post_build` as a backstop, now including the `stopping`/`stopped` states the gate
legitimately puts an instance into.

---

## Canonical promotion gating

Canonical is **never** set automatically. Register tags the new AMI
`candidate=true` only. A **ManualApproval** action sits between Register and
Promote; only after a human approves does the Promote stage run
`haiku-canonical promote <AMI_ID>`, which atomically strips `canonical=true`
from every prior holder and sets it on the new AMI, then `haiku-canonical check`
re-asserts the "exactly one canonical" invariant (failing the build if broken).

## Resolving AMIs via SSM Parameter Store

Resolve AMIs by **SSM parameter**, not by sorting `Name=haiku-graviton*` on
`CreationDate` (fragile — a bake in flight or a variant pipeline muddies the
newest-by-date heuristic).

- **Canonical:** `/haiku-graviton/canonical-ami-id`. `haiku-canonical promote`
  writes this alongside the `canonical=true` tag (the tag stays the source of
  truth; the parameter is the convenient pointer):
  `aws ssm get-parameter --name /haiku-graviton/canonical-ami-id`.
  `haiku-canonical check` asserts the two AGREE — they drifted once, leaving the
  parameter pointing at an AMI a candidate prune had already deregistered.
- **Per-pipeline latest candidate:**
  `/haiku-graviton/bake/<pipelineName>/latest-candidate-ami`
  (e.g. `.../haiku-graviton-bake/...`, `.../haiku-graviton2-bake/...`). The
  Register stage should write this on every bake so it never drifts.

## Duplicating the pipeline for parallel / experimental bakes

`bin/pipeline.ts` defines variant stacks `HaikuGravitonBakePipeline{2,3,4}`
(same construct, distinct `amiNamePrefix`, auto-named work bucket, reusing the
one CodeConnections ARN) so an experimental branch can bake **without touching
the trunk `HaikuGravitonBakePipeline` or the canonical path**. Point a variant's
Source at the branch and bake it; deploy ONLY the variant id(s) — never `--all`.

Why they exist: the trunk pipeline and its Source branch pin are ONE shared
resource driven by several agents/sessions from different machines.
`graviton/scripts/haiku-bake-lock` gives them a mutex, but a mutex only
serialises — it cannot make two bakes run at once. A variant is how concurrent
work fans out instead of queueing.

```sh
cd graviton/pipeline
cdk deploy HaikuGravitonBakePipeline2 -c haiku:connectionArn=<arn>   # never --all
```

**`vmimport` authorization is automatic.** The stack grants the account's
`vmimport` role `s3:GetObject` on its own `<workBucket>/import/*` (plus bucket
metadata) via a **bucket policy**, so `Register`'s `import-snapshot` works on a
freshly deployed variant. This used to be a manual per-bucket IAM edit, and it was
the standing footgun: a CDK-auto-named bucket gets a fresh random suffix on every
re-create, so a redeployed variant pointed at an unauthorized bucket and failed
later, inside Register, as an opaque `AccessDenied`. It is a bucket policy rather
than a grant onto the shared role so variants can never conflict over one role's
inline policies, and so it cannot be silently dropped the way a grant onto a
CDK-imported (immutable) role can be.

**One step is still manual — seed the work bucket** before the first bake:

1. `cache/cross-tools-arm64.tar.zst` — skips the ~1h cross-tools build. Copy from
   any existing pipeline's work bucket. For the **trunk** pipeline copy the whole
   `cache/` prefix: `cache/host-tools/` is what `debeos-repo-publish` and
   `debeos-repo-promote-green` fetch through `/debeos/bake/workbucket-arn`, and
   `DebeosOpsStack` must be redeployed after that parameter changes, because its
   read grant on the bucket is resolved at deploy time.
2. The whole `hpkg-pool/` prefix — the build-feature packages
   (`openssl3`/`openssl3_devel`, **`zstd`/`zstd_devel`**, `ca_root_certificates`, …).
   An empty or incomplete pool **silently disables build features**
   (`IsPackageAvailable` → false, `EnableBuildFeatures` skipped) — exactly how the
   openssl-TLS gap and the zstd→ca_root→boot-stall regression happened (a missing
   `zstd_devel` left `ZstdCompressionAlgorithm` a `B_NOT_SUPPORTED` stub, so
   zstd-compressed hpkgs like upstream `ca_root_certificates` failed to
   decompress). **Verify the pool has every `*_devel` a build feature needs** — the
   failure mode is a quietly feature-capped image, not a build error. It must
   also carry the exact `icu74` file `graviton/ssh/UserBuildConfig` force-adds
   (`local icuFileName = ...`); the pool guard in `cross-build.yml` fails the bake
   without it.

```sh
SRC=s3://<existing-pipeline-work-bucket>
DST=s3://<new-variant-work-bucket>
aws s3 cp "$SRC/cache/cross-tools-arm64.tar.zst" "$DST/cache/cross-tools-arm64.tar.zst"
aws s3 sync "$SRC/hpkg-pool/" "$DST/hpkg-pool/"
```

Remaining IaC TODO: declare the SSM parameters in the stack and have the Register
stage write the per-pipeline `latest-candidate-ami`, so a duplicated pipeline is
fully self-provisioning.

---

## The oven: a test-only pipeline that *cannot* promote

`HaikuGravitonOvenPipeline` (`haiku-oven-bake`) is the same stack with one flag,
`testOnly: true`. It runs **Source → CrossBuild → Register → Test and stops**.

Why it exists: bake candidates freely — for PR validation, unattended, in place of
QEMU — without any risk of the `canonical=true` tag moving. The blocker was never
cost, it was that an agent starting bakes could end up touching canonical.

The guarantee is **structural, not procedural**:

| | trunk `haiku-graviton-bake` | oven `haiku-oven-bake` |
|---|---|---|
| Stages | Source, CrossBuild, Register, Test, **Approve, Promote** | Source, CrossBuild, Register, **Test** |
| Approval action | `ManualApprovalAction` | none — no `Approval` category at all |
| Promote project | `haiku-graviton-promote` | **not created** |
| `ec2:DeleteTags` | allowed (promote role) | **no Allow anywhere** |
| `ec2:CreateTags` | allowed | allowed, with an explicit **Deny** when `aws:TagKeys` contains `canonical` |
| `ssm:PutParameter` | allowed on the canonical parameter | **no Allow anywhere**, plus an explicit **Deny** |
| Execution mode | `SUPERSEDED` | **`PARALLEL`** |

"The stage is never approved" is a procedure someone can get wrong. "The project
does not exist and the role is explicitly denied" is a property of the deployed
template. That distinction is not theoretical: an approval token read out of
`get-pipeline-state` once belonged to a **stale parked execution** and promoted a
three-day-old AMI instead of the intended build. A pipeline with no Approve and no
Promote cannot have that failure mode.

Check it on the synthesized template rather than trusting this table:

```sh
cd graviton/pipeline
cdk synth HaikuGravitonOvenPipeline -c haiku:connectionArn=<arn> >/dev/null
T=cdk.out/HaikuGravitonOvenPipeline.template.json
grep -c 'DeleteTags\|PutParameter\|ManualApproval\|promote.yml' "$T"   # expect: only the Deny statements
```

`jest` asserts all of it, and asserts the mirror image for the trunk — a change
that disarmed the real pipeline would be a far worse regression than the oven
failing to be safe.

### Why `PARALLEL`

CodePipeline's default is `SUPERSEDED`: a newer execution **overtakes and discards**
an in-flight older one. For a pipeline whose point is "bake as many candidates as we
want", that means each new bake killing the previous one after it has already burned
~25 minutes of cross-build. `QUEUED` avoids the discard but serialises, and waiting
out a full bake is the exact cost the oven exists to remove. `PARALLEL` requires
pipeline type V2, which both pipelines here already are.

Two consequences were fixed as part of this, because concurrent runs are now routine:

- The perf gate stamps a **`run-id`** tag (the CodeBuild build id) on both instances
  it launches, and the straggler sweep in `perf-test.yml` filters on it. The sweep
  used to match `Name=haiku-perf-gate` + `ephemeral=true` and terminate *everything*
  — it would have killed a sibling run's candidate mid-measurement, and the victim
  would have reported a hardware failure that never happened. With no `run-id` the
  sweep now sweeps **nothing** (fail closed).
- The Register upload key carries a per-run discriminator, so two Register stages
  cannot overwrite each other's 20 GiB raw image. An AMI-name collision is recovered
  from by retrying with a suffix rather than by changing the name shape of every bake.

### The AMI is still a first-class promotion candidate

The oven cannot promote. The image it bakes **can** be promoted, by a human, out of
band — and that is the intended way to move canonical:

```sh
graviton/scripts/haiku-canonical promote ami-0123456789abcdef0
```

`promote` accepts any self-owned AMI and nothing filters on the bake lane. So you
pick the best already-tested oven image and promote it, instead of starting a fresh
bake and waiting an hour for it to reach an approval gate.

Tags are therefore chosen for **selectability, not exclusion**:

| tag | set by | why |
|---|---|---|
| `candidate=true` | both lanes | an oven image *is* a candidate; gating this would hide it from every tool that lists candidates |
| `oven=true` | oven only | provenance, and a targeted reap selector |
| `source-commit`, `source-branch`, `debeos-revision`, `haiku-revision` | both | what it was built from |
| `perf-gate` = `pass` / `pass-with-warnings` / `fail` / `unknown` | Test stage | how it did |
| `perf-rx-mbps`, `perf-tx-mbps`, `perf-mtu`, `perf-gate-at` | Test stage | the numbers, so the choice is data and not a guess |
| `canonical=true` | **only** `haiku-canonical promote` | never set by any bake, in either lane |

The perf tags are written from the same variables the gate's assertions use (a
sidecar file, not scraped stdout), on **both** the pass and fail paths — CodeBuild
logs age out, and a candidate whose test result cannot be read is no better than an
untested one. The build status wins over the sidecar, so a below-floor image cannot
be tagged `pass`.

Pick one:

```sh
aws ec2 describe-images --owners self --region us-east-2 \
  --filters Name=tag:oven,Values=true Name=tag:perf-gate,Values=pass \
  --query 'reverse(sort_by(Images,&CreationDate))[].[CreationDate,ImageId,
            Tags[?Key==`perf-rx-mbps`].Value|[0],Tags[?Key==`source-commit`].Value|[0]]' \
  --output table
```

### Reaping

Oven images carry `candidate=true`, so they share the candidate retention window
(`HG_CANDIDATE_KEEP`, default 3). `prune` therefore takes a selector, so throwaway
oven bakes can be retired without evicting trunk candidates:

```sh
graviton/scripts/haiku-canonical prune --tag oven=true            # dry run
graviton/scripts/haiku-canonical prune --tag oven=true --apply --keep 5
```

The canonical AMI is protected whatever the selector is, and `--tag canonical=...`
is refused outright (it would select only the protected image — a guaranteed no-op
that reads like a working command).

`prune` keeps every image tagged `canonical=true`, even when the invariant is
broken and several are (it warns). It also never retires an image that:

- carries a `rollback-for` tag, or an `auto-delete` value other than `yes`/`true`, on
  the AMI;
- is a hand pin (defined below) on the AMI or any snapshot, including an
  instance-store image whose only protection is a named `pinned-by`;
- has a snapshot with an `auto-delete` value other than `yes`/`true` (`no` included);
- has AMI or snapshot tags that cannot be read.

It lists them as `KEEP <ami> <date> (protected: <reason>)`, and they do not use a
keep slot. Only
`auto-delete=no` also stops SpringClean. Other values (`off`, `never`, a date) stop
`prune` but not SpringClean (see `graviton/pipeline/lib/config.ts`).

`promote` turns the outgoing canonical into the script's pinned rollback
(`rollback-for=<new canonical>`, `auto-delete=no`, `pinned-by=haiku-canonical`, on
the AMI and its snapshots). Once the new canonical is tagged and protected, it
releases the older pin that carries `pinned-by=haiku-canonical`, so one script pin
exists at a time and the released one ages out through normal retention. Any other
pin is a hand pin and is never released, whatever its `rollback-for` says. A hand pin
is an image whose AMI **or any of whose snapshots** carries a `pinned-by` value other
than exactly `haiku-canonical` (`hand`, `Hand`, a name), an `auto-delete` value other
than unset, `no`, `yes` or `true`, or `rollback-for` without
`pinned-by=haiku-canonical`. A script pin that a person later takes over, for example
by setting `auto-delete=never` on the AMI or on one snapshot, is a hand pin too. The
same rule, AMI or any snapshot, applies everywhere: `prune` keeps such an image,
`promote` demotes a canonical that is one as a hand pin and keeps a promoted hand pin
one, and promote re-reads each script pin (AMI and snapshots) before releasing it and
skips it with a warning when it is a hand pin. An image whose tags cannot be read is
treated as a hand pin. A release removes only the exact values the script set
(`auto-delete=no`, `pinned-by=haiku-canonical`, `rollback-for=<canonical>`), so a tag
a person changed in the meantime stays. A canonical that is a hand pin, or whose tags
cannot be read, is demoted as a hand pin: one `create-tags` call sets
`auto-delete=no`, `rollback-for` and its hand marker on the AMI and its snapshots (a
named marker such as `pinned-by=alice` is kept, otherwise `pinned-by=hand`).
Promoting a hand pin keeps it one: the new canonical keeps or gains that marker (and
`auto-delete=no`; a value such as `never` is replaced, as SpringClean spares only
`no`), so when it is demoted later it is a hand pin again. Because a failed read
counts as a hand pin, a transient AWS error while promote reads an image's tags, or
lists the outgoing canonical's snapshots, can leave a permanent `pinned-by=hand` on
an image that was meant to be a script pin (promote warns when it does). Undo it by
releasing that pin by hand as below, or by setting `pinned-by=haiku-canonical` on the
AMI and its snapshots if the next promote should release it. Hand pins are permanent
until a person releases one, by deleting its protection tags from the AMI and its
snapshots (`aws ec2 delete-tags --region us-east-2 --resources <ami> <snap...> --tags
Key=rollback-for Key=auto-delete Key=pinned-by`). After that the image ages out
through normal retention. If a protection tag read or write fails mid-promote
(including dropping `rollback-for` from a target that was a rollback), or the
snapshots of the old or new canonical cannot be listed (the lookup fails, or an
EBS-backed image reports none), promote releases no older pin, skips its closing
prune and says so. Fix the tags on the AMI and its snapshots, then run `prune` (dry
run) and `prune --apply` by hand. When the failed lookup is on a promote back to a
rollback, its snapshots also keep the old `rollback-for` and `pinned-by`: delete
those by hand, or re-run `promote` on the same image once its snapshots list. If only
an older script pin's snapshots cannot be listed, promote leaves that one pin in
place (still protected) and the rest of the promote and its prune go ahead; release
the pin by hand once its snapshots are known, with the same `delete-tags` command.
Offline test: `graviton/scripts/haiku-canonical-selftest`.

### A failing perf gate still fails an oven bake

Deliberately the same as the trunk, not relaxed. The whole value of an oven image is
that it can be promoted later *without re-testing*, and that only holds if a red gate
means the image never becomes selectable. Relaxing it to a warning would produce a
pile of images whose tags say `fail` and which someone promotes anyway at 2am. The
AMI is additionally tagged `perf-gate=fail` so a failed image can never be mistaken
for an untested one.

### Deploying it

```sh
cd graviton/pipeline
cdk deploy HaikuGravitonOvenPipeline -c haiku:connectionArn=<arn>   # never --all
```

Two gotchas, both shared with the variant pipelines above:

- **`HAIKU_CONNECTION_ARN` (or `-c haiku:connectionArn=`) must be in the
  environment.** `bin/pipeline.ts` only instantiates *any* bake pipeline when a
  connection ARN is supplied — without it `cdk deploy HaikuGravitonOvenPipeline`
  fails with "no such stack", which reads like a missing stack rather than a missing
  variable. This bites on a *new* pipeline in particular, because there is no
  previously deployed stack to fall back on.
- **Seed its work bucket** (cross-tools cache + the whole `hpkg-pool/` prefix
  *including every `*_devel*`) exactly as for a variant, or the bake quietly ships a
  feature-capped image.

## Native bake (#1133)

The bake can also run **natively** on a DeBeOS builder launched from
`/haiku-graviton/builder-ami-id`. It is off by default and selected per stack with a
context flag:

```sh
cdk synth HaikuGravitonOvenPipeline -c haiku:nativeBake.HaikuGravitonOvenPipeline=false
```

| Stack | Default | Override |
|---|---|---|
| `HaikuGravitonBakePipeline` (trunk) | **off** | `-c haiku:nativeBake.HaikuGravitonBakePipeline=true` |
| `HaikuGravitonOvenPipeline` (oven) | **on** | `-c haiku:nativeBake.HaikuGravitonOvenPipeline=false` |
| variants 2/3/4, QUIC oven | off | not wired |

A value other than `true` or `false` fails the synth. With the flag off the template
is byte-identical to the one without the feature, and jest pins it against
`test/fixtures/trunk-template.json`.

With the flag on, the stages are:

```
Source → Build { CrossBuild_minimum_mmc ‖ NativeBake_minimum_mmc }
       → Parity { Native_vs_CodeBuild_Parity } → Register → Test [→ Approve → Promote]
```

- **`<prefix>-native-bake`** (`buildspecs/native-bake.yml`) runs
  `scripts/haiku-native-bake-driver bake`. The driver launches one builder
  (`c9g.8xlarge`, falling back through `c8g.8xlarge`, `c8g.4xlarge`,
  `c7g.4xlarge` and `m8g.4xlarge` on capacity, with a 150 GiB gp3 root
  provisioned at 16000 IOPS / 1000 MB/s; the list and the provisioning come from
  the `NATIVE_BUILDER_*` constants in `lib/config.ts`), checks out the exact
  source commit on it over SSM, and detaches
  `scripts/haiku-native-image-bake` with Python's `start_new_session`. It then
  polls a state file every 60 s. The on-box script is the native mirror of
  `cross-build.yml` and uploads the raw to `import/haiku-ec2-native-<stamp>-<run>.raw`.
  The driver exports that key as `#{native.RAW_S3_KEY}`.
- **`<prefix>-native-parity`** (`buildspecs/native-parity.yml`) writes both raws
  into new snapshots with the EBS direct APIs (`scripts/haiku-raw-to-snapshot`):
  - The native raw is read from S3 and the CodeBuild raw from local disk. All-zero
    blocks are skipped, and every block is checksummed.
  - Each snapshot is tagged in its creating `StartSnapshot` call.
  - The driver then attaches both snapshots at launch to a second host, because
    the arm64 NVMe driver only enumerates disks at boot.
  - It mounts both read-only and runs `haiku-image-parity`. A 0 passes; a 1 or
    anything else, including no verdict, fails the pipeline. A 1 counts as a
    verdict only next to the checker's own `FAIL: N difference(s)` report; a
    checker that crashed also exits 1, and that is an error.
  - Besides the file list, package set and hpkg entry names, the checker reads
    every package's bytes (#1254). A package that differs from its `hpkg-pool/`
    copy fails, unless that image's revendor step rewrote it. So does a run of
    1 MiB or more of zero bytes in any package on either image, pool or not
    (`graviton/evidence/1254/zero-runs.md`). An image with no packages is an
    error, not a pass.
  - Packages revendor rewrites (#1274 item 7). Each bake runs revendor with
    `--record`, which lists every hpkg it re-stamped with its sha256 before and
    after. A pool package in an image's record must have entered revendor as
    the pool's bytes and must be on that image exactly as revendor wrote it.
    Any damage to it fails, zeros or not. A re-stamped package outside the pool
    must match the record too. Both records must list the same packages with
    the same "before" digest: that is the only check on revendor's input to a
    package outside the pool, whose damage the re-created, compressed package
    would hide from the zero-run scan.
  - The pool as the bakes saw it (#1274 item 8). Each bake lists the ETag of
    every `hpkg-pool/*.hpkg` right before and right after its sync
    (`scripts/haiku-pool-etags`) and fails if the two lists differ. The
    driver hashes each pool hpkg with `get-object --if-match` on that ETag. A
    pool file replaced between the two bakes' syncs, or after them, fails the
    gate closed. The lists cover the whole prefix, so **do not publish to
    `hpkg-pool/` while a bake runs**: any upload to the pool from the first
    bake's listing to parity fails the run ("rerun the bake"). That includes
    the trunk `HaikuGravitonBakePipeline` CrossBuild, which carries the same
    before/after check.
  - Where the records travel: the native bake uploads `pool.etags` and
    `revendored.sha256` next to its raw, as
    `import/haiku-ec2-native-<stamp>-<run>.pool.etags` and
    `.revendored.sha256`. The CodeBuild bake puts the same two files in the
    `RawImage` artifact beside `haiku-ec2.raw`.
  - What it does not see: a run of zeros shorter than 1 MiB, in a package that
    neither the pool nor a revendor record covers (the packages the bake builds
    itself, such as `haiku`). The #1254 hole was 8 MiB, one aws-cli part.
- **Register** gets `RAW_S3_KEY` and imports that object in place. It tags the AMI
  `bake-path=native` and accepts only `$IMPORT_PREFIX/haiku-ec2-native-*.raw`.
  When `RAW_S3_KEY` is unset, Register is unchanged.

**Why not `ec2 import-snapshot` for parity.** VM Import creates the snapshot
*untagged*. Its `--tag-specifications` land on the import task only, as checked in
us-east-2. Deleting that snapshot would need a free-standing `ec2:CreateTags` on
`snapshot/*`, and that grant can claim any snapshot and then delete it.

With `StartSnapshot`, the parity role's grants are:

| Grant | Resource and conditions |
|---|---|
| `ebs:StartSnapshot` | the parity tags, only those six keys, no parent snapshot |
| `ec2:CreateTags` | only the literal `snapshot/${*}` that `StartSnapshot`'s tags are authorized against; a `create-tags` on a real snapshot is denied |
| `ebs:PutSnapshotBlock`, `ebs:CompleteSnapshot`, `ec2:DeleteSnapshot` | only snapshots that already carry the parity tags |

This was checked with a scratch role in us-east-2, and jest models it.

Outside snapshots, the parity project only reads: `import/haiku-ec2-native-*`
(the native raw and its two records) and `s3:GetObject` on `hpkg-pool/*` for the
pool digests (#1291; before that grant the pool check could not run).

That makes the marker safe only if no other role can write it. Register and the
perf gate both hold broad `ec2:CreateTags`. So whenever the native path is on, every
other IAM role in the stack gets `DenyParityMarkerTagging`: an explicit Deny of
`ec2:CreateTags` and `ec2:DeleteTags` whenever `aws:TagKeys` contains
`parity-reference`. Jest evaluates every role, oven and trunk-with-flag, Allows and
Denies together, and checks that only the parity role can write or strip the marker.

As defence in depth, the stale sweep also requires the description that only the
parity `StartSnapshot` sets: `DeBeOS parity <label> <stamp> (<prefix>) via
StartSnapshot`. A snapshot's description cannot be changed after creation.

**Reaping.** Every instance is tagged `debeos-pipeline=<prefix>`,
`run-id=<CodeBuild build id>`, `ephemeral=true` and `auto-stop=no`. Snapshots get
the first three plus `parity-reference=true`. Nothing is ever tagged `auto-delete`.
Four layers remove them:

1. The driver's `EXIT` trap, which also runs on TERM and INT. It deletes a
   snapshot whose upload failed, too.
2. A user-data watchdog that `cloud_init_lite` starts at first boot. It runs
   `shutdown -q` after every budget from launch, and the instance is launched with
   shutdown behaviour terminate. The bootstrap re-arms a second watchdog and
   reports `USERDATA_WATCHDOG=armed|absent`.
3. The next run sweeps this pipeline's resources once they are older than 4.5 h.
4. SpringClean.

`post_build` also sweeps by `run-id`, but it is not counted as a layer: CodeBuild
does not promise `post_build` for a timed-out or stopped build.

`haiku-native-bake-driver watchdog-probe` launches one small builder and only
watches it. It passes when the box terminates itself.

**Oven-run acceptance.**

1. `watchdog-probe` passes, and the time from launch to `shutting-down` is recorded.
2. `USERDATA_WATCHDOG=armed` on both boxes.
3. `PARITY_SNAPSHOT_SECS` for the two 20 GiB raws is recorded and well inside
   `HG_SNAPSHOT_BUDGET` (3600 s).
4. Every instance and snapshot is reaped.

**Budgets.**

| Item | Budget | Timeout |
|---|---|---|
| Bake | SSM 900 s, bootstrap 900 s, bake 9000 s | `native-bake` project timeout 240 min |
| Bake, `starting` state | 300 s, then fail | |
| Bake, process `dead` | fails at the next poll | |
| Parity snapshots | 3600 s for both, one deadline | `native-parity` project timeout 180 min |
| Parity SSM wait | 900 s | |
| Parity check | 1800 s | |

Jest re-adds the driver's own defaults against each timeout.

**Rollback.** Redeploy with `-c haiku:nativeBake.<stack>=false`, which brings back
the pre-#1133 template.

**Known gap.** The native bake does not archive `haiku_devel` yet. Add that before
the flag is turned on for the trunk.

---

## Limits / what does not cleanly automate

These are inherent to the bake, not to this pipeline — flagged honestly:

- **Cross-tools ~1h build.** Mitigated by the S3 cross-tools cache (build once,
  restore thereafter), but the first run and any toolchain bump pays the ~1h.
- **Two-pass `jam`.** `build-openssh-arm64.sh` reads the `haiku`/`haiku_devel`
  package **staging dirs**, which only exist after `jam` has assembled the base
  packages. So the buildspec runs `jam @minimum-mmc` once to stage, cross-builds
  OpenSSH, injects `UserBuildConfig`, then runs `jam @minimum-mmc` again for the
  final image. The second pass mostly reuses cached objects, but it is real
  extra time and the ordering is load-bearing.
- **Full-package (browser/desktop) builds are NOT in scope here.** Per
  `docs/archive/arm64-package-bootstrap.md`, the HaikuPorts arm64 set must be
  bootstrapped from source and is currently **blocked on a haikuporter
  chroot/permission issue** and needs a **KVM** builder to run haikuporter
  natively — CodeBuild containers have no `/dev/kvm`. This pipeline bakes
  **`@minimum-mmc` + the OpenSSH injection** (the actual shipping profile).
  Native HaikuPorts package builds are handled out of band, on native Graviton
  Haiku EC2 instances driven over SSM (`graviton/scripts/haiku-nativebuild`,
  `graviton/docs/native-ec2-builds.md`), and their `.hpkg` output is vended from
  the DeBeOS CDN repo rather than baked into the image here.
- **Build image assumptions.** The buildspec `apt-get`s the Haiku build deps on
  an arm64 Ubuntu 24.04 image; a curated CodeBuild arm64 image is Amazon Linux,
  so we pin an Ubuntu image from ECR Public to match the validated environment.
- **`import-snapshot` latency is unbounded-ish.** The register step polls for up
  to ~60 min; very large images or busy regions can exceed that and would need
  the poll budget raised.
- **virtio/ENA MSI-X hazard** (`docs/ssh-arm64-desktop-bake.md` gotcha 3) is a
  runtime property of the produced AMI, not something the pipeline can verify —
  boot-test before approving canonical.

## Note on `cdk synth`

If the CDK toolchain is unavailable in a given environment, the code is still
complete and coherent; run `npm install && npx cdk synth` where Node + network
are available. See the repo commit message for whether synth was exercised here.
