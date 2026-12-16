# Candidate canonical AMI with `amazon_ssm_agent-3.3.3270.0-11` (2026-12-16)

Oven bake from trunk `bc3ed45726` carrying the #1260 SSM agent (`-11`, PR #1261). The AMI is a
candidate only. It has **not** been promoted; the maintainer promotes with
`graviton/scripts/haiku-canonical promote <ami-id>`. The opt-in CloudWatch agent
(`amazon_cloudwatch_agent`) is not in the bake, by design (SOP §13.14).

## 1. Pre-checks (2026-12-16T18:28Z)

- No bake running: the last `haiku-oven-bake` and `haiku-graviton-bake` executions had all finished, and
  `haiku-bake-lock status -p haiku-oven-bake` said `UNLOCKED`.
- No open issue labelled `type:blocker`.
- The staged `-11` (`s3://haiku-graviton-668984504585-us-east-2/staging/ssm-agent/`) `SOURCE-MANIFEST` is
  byte-identical (`cmp`) to `hpkg-source-manifest amazon_ssm_agent` run on trunk `bc3ed45726`: digest
  `sha256:065d4a6ee8263f0a6229e39adaf6f876e164acba65fb48c02b3a9385c53b8491`. So it was not rebuilt.

## 2. Bake pools (SOP §13.12 (c))

In both bake pools, trunk (`haikugravitonbakepipeline-workbucket…`) and oven
(`haikugravitonovenpipeline-workbucket…`) `hpkg-pool/`, `-10` was replaced by `-11` (sha256
`425b6e420c8fac2e27e2d1ff68ad626fa01ff56e3ba547f0a091c2c5c44a6a6b`). A copy of `-10` was kept at
`staging/ssm-agent/amazon_ssm_agent-3.3.3270.0-10-arm64.hpkg`.

`haiku-hpkg-provenance check-pool` against trunk `bc3ed45726` (`20261216T1830Z_check-pool.log`):

| package | trunk pool | oven pool |
|---|---|---|
| `amazon_ssm_agent` (checked by the bake) | ok, `-11` | ok, `-11` |
| `debeos_cloudwatch` (checked by the bake) | ok, `0.1.0-2` | ok, `0.1.0-2` |
| `amazon_cloudwatch_agent` | not in pool (opt-in, §13.14) | not in pool |
| `golang` | not in pool | not in pool |
| `aws_cli` | not in pool | **FATAL: `aws_cli-2.44.0-3` predates trunk's source (trunk is `2.44.0-5`)** |

The bake checks only `amazon_ssm_agent` and `debeos_cloudwatch` (`cross-build.yml`,
`haiku-native-image-bake`), and the image carries no `aws_cli` (section 4), so the stale oven-pool
`aws_cli` did not affect this bake. It was left in place. See incidental observations.

## 3. Green (SOP §13.12 (d))

`haiku-repo-publish-ephemeral` (publisher `i-0bc9e78e420e73bd8`, terminated):
`PUBLISHED 1 new package(s); skipped 0; repo now has 3299 (was 3299)`, coherence gate passed. Green held
`-9` before and holds `-11` only after. Green's copy is re-stamped at publish, so its sha256 is
`3ca5f5227752d4296fa4a7d1e84e8a3577130e6d2eeac042746fc56e54a568b8`. Compare a box with the pool sha256,
not this one. `repo.sha256` in S3 equals what packages.debene.dev serves (`4bbafd26…f2e8`).
Log: `20261216T1842Z_green-publish.log`.

## 4. Oven bake

`haiku-oven-bake` execution `9fb21d5a-9e0b-4096-8122-75f11acd64cb`, source `bc3ed45726`, all stages
Succeeded: CrossBuild, NativeBake, Parity, Register, Hardware_Perf_Gate
(`20261216T1831Z_oven-9fb21d5a_pipeline-execution.log`). It produced **`ami-0301c8dd88ca14cbf`**
(`haiku-oven-1797447477`, `bake-path=native`, `candidate=true`, `oven=true`,
`debeos-revision=debeos-r70959-gbc3ed45726`).

**Perf gate: `pass`**, RX 4920.8 Mbps, TX 4961.3 Mbps, MTU 9001, at 2026-12-16T19:10:00Z
(`20261216T1910Z_ami-0301c8dd88ca14cbf_tags.json`).

## 5. Test box from the candidate

`i-0cf8c1f8a1badbe38`, c9g.large (Graviton5, Nitro), `ssm-instance-profile`, launched with
`haiku-launch --ami ami-0301c8dd88ca14cbf --type c9g.large --wait`. Prefix
`20261216T1911Z_i-0cf8c1f8a1badbe38_c9g.large_`.

| check | result | file |
|---|---|---|
| tags | `Patch Group=AccountGuardian-PatchGroup-DO-NOT-DELETE` (set by `haiku-launch`), `auto-stop=no`, `ephemeral=true`, `Project` | `_tags.json` |
| boot, sshd | `haiku-launch` saw sshd answer through EICE on probe 2; `sshd -D` running | `_launch.log`, `_box.log` |
| SSM | Online 30 s after launch, AgentVersion 3.3.3270.0, Haiku | `_ssm-online.log` |
| baked agent | `/boot/system/packages/amazon_ssm_agent-3.3.3270.0-11-arm64.hpkg`; `pkgman` lists it | `_box.log` |
| **#1254 hole check** | the agent hpkg on the image hashes to `425b6e42…6a6b`, the pool sha256. **MATCH**, so this image has no hole. Every other pooled hpkg on the image also matches the oven pool. `gcc_syslibs` (bootstrap) differs from the pool file, as expected: `graviton/ssh/UserBuildConfig` (comment above `poolPkgs`) keeps `gcc_syslibs` out of the pooled image packages, so the image's copy comes from the build, not the pool. The `_bootstrap` packages, haiku, loader and openssh are built by the bake and are not in the pool | `_box.log`, `_hpkg-vs-pool.log` |
| PVRE association `bdd14515` | **Success** 19:13:30Z, 2/2 plugins; **COMPLIANT** | `_associations.log`, `_compliance.log` |
| `EpoxyChronicleInstallationDocument` `16d79f59` | **Success** 19:13:23Z; **COMPLIANT** | same |
| compliance summary | Association COMPLIANT 2 / NON_COMPLIANT 0 | `_compliance.log` |
| `AWS:Application` | **27** entries (paginated), the same count as the 27 hpkgs in `/boot/system/packages`; includes `amazon_ssm_agent 3.3.3270.0 release 11` | `_AWS-Application.json` |
| `AmazonCloudWatch-ManageAgent action=status` | the Linux step **ran** the ctl (#1260): `ControlCloudWatchAgentLinux` rc 1, "CloudWatch Agent not installed". That is expected, because the agent is opt-in and not baked. Windows and MacOS steps were skipped on their preconditions | `_manageagent-status.log` |

The box was terminated (`_terminated.log`).

## Incidental observations

- The oven pool holds `aws_cli-2.44.0-3-arm64.hpkg` (uploaded 2026-12-15 18:39Z, during the #1190
  force-add test that #1254 traces). Trunk's `aws_cli` is `2.44.0-5`, so `check-pool --package aws_cli`
  fails on it. No bake stages or checks it today, and the trunk pool has none. This was not run down
  further.
- The trunk and oven pools also hold a `gcc_syslibs` bootstrap file that the image does not take (see
  section 5). Whether the build uses it elsewhere was not checked.
