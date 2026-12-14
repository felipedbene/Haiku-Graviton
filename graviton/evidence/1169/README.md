# #1169: `amazon_ssm_agent-3.3.3270.0-8` to green, the bake pools and a candidate AMI

## 1. Publish and pools (2026-12-14)

- **Source check.** The staged `-8` (`s3://haiku-graviton-668984504585-us-east-2/staging/ssm-agent/`,
  sha256 `88f73a5d…09257`) was built from the merged tree. Its `SOURCE-MANIFEST` is byte-identical to
  `hpkg-source-manifest amazon_ssm_agent` run on `origin/graviton` 9b60e470ce, which contains #1171 (3532175):
  digest `sha256:d7e988f0…41c8`. So it was published as is, not rebuilt.
- **Green.** `haiku-repo-publish-ephemeral` (publisher `i-028986d0323616f52`, now terminated):
  `PUBLISHED 1 new package(s); skipped 0; repo now has 3298 (was 3297)`, coherence gate passed. Green held no
  earlier `amazon_ssm_agent`. Prod (`EZBGMRSQZAMKW`, OriginPath `/debeos-repo-green`) serves the new
  `repo.sha256` after invalidation. Log: `20261214T195500Z_green-publish.log`.
- **Bake pools.** Only two exist in us-east-2: the trunk (`haikugravitonbakepipeline-workbucket…`) and oven
  (`haikugravitonovenpipeline-workbucket…`) `hpkg-pool/`. In both, `-4` was replaced by `-8`. A copy of `-4`
  was kept at `staging/ssm-agent/amazon_ssm_agent-3.3.3270.0-4-arm64.hpkg`. `haiku-hpkg-provenance check-pool`
  against trunk 9b60e470ce exits 0 for both pools (`20261214T195500Z_check-pool.log`).

## 2. Candidate AMI

`haiku-oven-bake` execution `c21eb783-bb6a-47ee-ba04-ae7c0f8c9834` on trunk 9b60e470ce: Source, Build
(CrossBuild + NativeBake), Parity, Register and Test all Succeeded, producing **`ami-0883fe98dbcfd649d`**
(`haiku-oven-1797280645`, `bake-path=native`, `candidate=true`, `oven=true`). It has **not** been promoted.
The first NativeBake attempt failed in the `openssh` step (rc 2; the 200-line tail shows no error).
The stage retry passed that step, with no change made.

## 3. Test box from the candidate

`i-026a1325e84399e8b`, c8g.large, `ssm-instance-profile`. It was launched with this branch's `haiku-launch`, so the
`Patch Group` tag came from the PR and was not set by hand. Prefix `20261214T204913Z_i-026a1325e84399e8b_`.

| check | result | file |
|---|---|---|
| tags | `Patch Group=AccountGuardian-PatchGroup-DO-NOT-DELETE`, `auto-stop=no`, `ephemeral=true`, `Project` | `_tags.log` |
| SSM | Online at launch+18 s, AgentVersion 3.3.0.0, Haiku, EC2Instance | `_ssm-online.log` |
| baked agent | `/boot/system/packages/amazon_ssm_agent-3.3.3270.0-8-arm64.hpkg`, sha256 `88f73a5d…09257` (the pool file); `pkgman` shows `3.3.3270.0-8`; source-manifest sha256 `d7e988f0…41c8`; launch job running | `_box.log` |
| PVRE association `bdd14515` | **Success** 20:49:51Z, 2/2 plugins; **COMPLIANT** | `_associations.log`, `_compliance.log` |
| `EpoxyChronicleInstallationDocument` `16d79f59` | **Success** 20:49:44Z; **COMPLIANT** | same |
| compliance summary | Association COMPLIANT 2 / NON_COMPLIANT 0 | `_compliance.log` |
| `AWS:Application` | **27** entries (paginated), CaptureTime 20:49:36Z, the same count as the 27 hpkgs in `/boot/system/packages`; includes `amazon_ssm_agent 3.3.3270.0 release 8` | `_AWS-Application.json`, `_package-count.log` |

The box was terminated after the test.
