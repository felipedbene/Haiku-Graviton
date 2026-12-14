# #1169: `amazon_ssm_agent-3.3.3270.0-8` to green, the bake pools and a candidate AMI

## 1. Publish and pools (2026-12-14)

- **Source check.** The staged `-8` (`s3://haiku-graviton-668984504585-us-east-2/staging/ssm-agent/`,
  sha256 `88f73a5d…09257`) was built from the merged tree. Its `SOURCE-MANIFEST` is byte-identical to
  `hpkg-source-manifest amazon_ssm_agent` run on `origin/graviton` 9b60e470ce, which contains #1171 (3532175):
  digest `sha256:d7e988f0…41c8`. So it was not rebuilt. The file went as-is into the bake pools (and so into the
  image). Green holds the same build re-stamped at publish time, which is expected (`../../docs/packages/packager-restamp.md`):
  36,861,630 bytes, sha256 `767fd1baf063746315202d53d7ae295fcc2f97d802449a5fbbc31230ffe5f507`. The only difference is
  `packager` (`DeBeOS <packages@debene.dev>` in green, `DeBeOS <debeos@debene.dev>` in staging, the pools and the
  box). So compare a box against `88f73a5d…` (the pool) and a green download against `767fd1ba…`.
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
| `AWS:Application` | **27** entries (paginated), CaptureTime 20:49:36Z. That is the same count as `ls /boot/system/packages/*.hpkg` (27). The lean image has no `administrative/activated-packages` file, so that section of `_package-count.log` is empty with "No such file or directory"; the comparison is against the hpkg files. Includes `amazon_ssm_agent 3.3.3270.0 release 8` | `_AWS-Application.json`, `_package-count.log` |

The box was terminated after the test.

## 4. What the nightly AccountGuardian patch window does on DeBeOS (PR #1176 review, blocking point 1)

The `Patch Group` tag also enrols a box in maintenance window `mw-04e63d42bf459f5cb`
(`AccountGuardian-PVREPatchInstances-DO-NOT-DELETE`). It is enabled and runs `cron(0 0 0 * * ?)`, task
`AWS-RunPatchBaseline` with `Operation=Install`, `RebootOption=RebootIfNeeded`, `MaxConcurrency=100`, `MaxErrors=0`.
Its last four runs (12-11 to 12-14) FAILED in orchestration, before dispatch. All of this was read only, and the window
and its role were not changed (`20261214T2105Z_maintenance-window-readonly.log`).

**Measured, agent -8.** A fresh c8g.large `i-03eed198875c257de` from candidate `ami-0883fe98dbcfd649d`, launched with
`haiku-launch --no-patch-group` (so it is outside the window; `_tags.log` has no `Patch Group`, which also exercises the opt-out
live), got the window's exact command once:
`aws ssm send-command --document-name AWS-RunPatchBaseline --parameters Operation=Install,RebootOption=RebootIfNeeded`
(command `194a2e0f-1dce-4eea-9cae-c26f35518a9c`). Prefix `20261214T210136Z_i-03eed198875c257de_runpatchbaseline_`.

| check | result | file |
|---|---|---|
| invocation | **Success** | `_invocation.json`, `_send-command.log` |
| PatchLinux / PatchMacOS / PatchWindows | each `Success`, rc 0, output `Step execution skipped due to unsatisfied preconditions: '"StringEquals": [platformType, <OS>]'` | same |
| packages | before and after are identical: names, sizes and sha256 of all 27 `/boot/system/packages/*.hpkg`, and `pkgman search --installed-only`. The only diff line is the name of ssm-run's temp script | `_before.log`, `_after.log`, `_diff.log` |
| reboot | none. Haiku has no `uptime`, so this uses the agent log: it has exactly one agent start (`Starting Core Agent` 21:01:47, the boot). The command ran at 21:02:08 and the log runs on unbroken to 21:05:31. The EC2 state stayed `running` and SSM stayed Online at +120 s. (The `Welcome to` count of 3 in `_reboot-check.log`'s syslog section includes the boots baked into the image, so it is not a per-instance boot count.) | `_agent-starts.log`, `_reboot-check.log`, `_ssm-after.log` |

The box was terminated.

**Read, not tested: an agent older than -8 (for example `-4`, no #1170 skip).** Such an agent evaluates the Linux
precondition as true, so `PatchLinux` runs. Its script (document version 1,
`20261214T2110Z_AWS-RunPatchBaseline-v1-PatchLinux-prologue.txt`) first probes for `python3`/`python2*` and for
`apt-get`/`yum`/`dnf`/`zypper` with `command -v`:

- If no python is found (the lean canonical image ships none), it exits **13**, "Unable to find python." (lines 53-55).
- If python is present but no supported package manager is (a builder AMI), it exits **16**, "An unsupported package manager and python version combination was found." (lines 162-179).

Both exits come before the payload download, the patch operation and any reboot logic. A reboot is driven only by exit code 194 (`patch-baseline-operations-reboot-194`), so `RebootIfNeeded` never fires. The run is reported Failed.

So on DeBeOS the window is a no-op either way. A long build still opts out (`--no-patch-group`, SOP §13.6). It does not need to report, and it should not take a nightly SSM command mid-build.

## 5. Phase 2: second PVRE monitor `pvre-monitor-2` (left running)

`i-0a953f557a4e3bb42` is a c8g.large launched 2026-12-14T21:08:47Z from canonical `ami-0883fe98dbcfd649d`.
That AMI was promoted by Felipe and `haiku-canonical check` agrees with the SSM parameter. The box uses the same subnet,
security group, key and instance profile as pvre-monitor (`subnet-0df64575553052055`, `sg-005169c338d6cb51b`,
`haiku-graviton`, `ssm-instance-profile`) and requires IMDSv2.

Tags: `Name=pvre-monitor-2`, `Project=haiku-graviton`, `Patch Group=AccountGuardian-PatchGroup-DO-NOT-DELETE`,
`auto-stop=no`, `auto-delete=no`, `purpose=pvre-reporting-monitor`. There is no `ephemeral` tag; this box is meant to last.

**T0 = 2026-12-14T21:09:26Z**, the first `start-associations-once`. Prefix `20261214T210914Z_i-0a953f557a4e3bb42_pvre-monitor-2_`.

| check | result | file |
|---|---|---|
| SSM | Online, AgentVersion 3.3.0.0, Haiku, EC2Instance | `_ssm-online.log` |
| agent package | `amazon_ssm_agent-3.3.3270.0-8` (`pkgman`). The baked hpkg sha256 is `88f73a5d…09257`, the same as the pool file. The source-manifest sha256 is `d7e988f0…41c8`, trunk's digest. The launch job is running | `_box.log` |
| agent binaries | All 8 binaries in `/boot/system/bin` (packagefs) **MATCH** the copies extracted on the box from both the pool hpkg (`88f73a5d…`) and the green hpkg (`767fd1ba…`). The two hpkgs differ only in `packager`. They were streamed over haiku-ssh because the lean image has no S3 client; the scratch dir was removed afterwards | `_binary-compare.log` |
| PVRE association `bdd14515` | **Success** 21:09:53Z, 2/2 plugins; **COMPLIANT** | `_associations.log`, `_compliance.log` |
| `EpoxyChronicleInstallationDocument` `16d79f59` | **Success** 21:09:29Z; **COMPLIANT** | same |
| `AWS:Application` | **27** (paginated), CaptureTime 21:09:27Z, includes `amazon_ssm_agent 3.3.3270.0 release 8` | `_AWS-Application.json` |

Check Mirador at T0 +24 h and +48 h. The nightly AccountGuardian patch window also targets this box; see section 4 for what it does.
