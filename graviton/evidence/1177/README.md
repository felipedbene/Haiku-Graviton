# #1177 evidence: the agent port moves to a fork, `amazon_ssm_agent-3.3.3270.0-9`

Date: 2026-12-14. Account 668984504585, us-east-2. This evidence covers building
and staging only. `-9` was not deployed and not published to any pool.

## Fork

- Repo: <https://github.com/felipedbene/amazon-ssm-agent> (public fork of aws/amazon-ssm-agent)
- Branch `haiku/3.3.3270.0`, off upstream tag `3.3.3270.0` (`09d1697b44e2858f7f0a417835cff87af5a38d1d`)
- Tag `3.3.3270.0-haiku.1` → `3cd613708a5f05b43c6894b0d71edfcd18f4e171`
- 11 commits: 9 port commits split by concern, then the version commit `11c7fe3`, then `HAIKU.md` `3cd6137`

**Tree equivalence.** A fresh clone of upstream `3.3.3270.0`, plus `git apply
--whitespace=error-all` of the deleted `amazon-ssm-agent-haiku-arm64.patch`
(sha256 `d2616c64…`), gives `git diff --cached --stat ff3e556` with empty
output. So the fork just before the version commit (`ff3e556`) is
byte-identical to what `-8` was built from. `git diff --stat ff3e556
3.3.3270.0-haiku.1` lists only `HAIKU.md`, `VERSION` and
`agent/version/version.go`.

## Binaries: -9 vs -8

Toolchain: korli/go `go1.26.1-haiku1` + `patches/0001..0005`, with the same
flags as `-8`.

- **Built from fork `ff3e556`:** all 8 binaries are byte-identical to the `-8`
  binaries.
- **Built from tag `3.3.3270.0-haiku.1` by `cross-build.sh`:** the build was
  run twice, and both runs gave byte-identical binaries.

What differs between `-8` and `-9`:

- **The version string.** `3.3.0.0` occurs 3/2/1/2/2/2/1/2 times in `-8`
  (amazon-ssm-agent, ssm-agent-worker, ssm-cli, ssm-document-worker,
  ssm-session-logger, ssm-session-worker, ssm-setup-cli, updater) and never in
  `-9`. `3.3.3270.0` has exactly those counts in `-9` and never occurs in `-8`.
  On the box, `amazon-ssm-agent -version` prints `SSM Agent version: 3.3.3270.0`
  (it was `3.3.0.0`).
- **File sizes.** They are unchanged.
- **Other bytes.** All of them follow from the longer const:
  - the Go and GNU build IDs;
  - `.rodata` layout and the `.text` and `.gopclntab` references into it;
  - in `ssm-document-worker`, section offsets that are 0x20 later from
    `.rela` on.

  Per-section counts are in `equivalence-sections-8-vs-9.txt`, and per-binary
  totals in `equivalence-bytes-8-vs-9.txt`. The only compiled source change is
  `const Version` in `agent/version/version.go`.

## Build and guards on Haiku

There were two builds. Both were done on throwaway boxes that I launched and then terminated.

**First build: superseded.** This was the review round 1 head `68f7376`, built on
`i-0c3902f4ca4b18c7a` (c7g.large, hrev59996). It produced sha256 `c9c00e4a…`
with digest `4785006e…`. The logs are
`20261214T2054Z_i-0c3902f4ca4b18c7a_build-hpkg-9-and-negative.log` and
`20261214T2055Z_i-0c3902f4ca4b18c7a_fork-tests.log`. From that box:
- `build-hpkg.sh` printed `agent version: 3.3.3270.0`.
- The negative test (the `-9` PackageInfo over the `-8` binaries) returned
  rc=1 and wrote no hpkg: `reports version '3.3.0.0', but .PackageInfo is
  3.3.3270.0-9`.
- The fork's tests all PASS on Haiku. They were cross-compiled with
  `GOOS=haiku` from the tag:
  - `application`, with its testdata;
  - `runpluginutil`, including the `platformType` precondition tests;
  - `controlchannel`.

**Second build: current.** Round 2 hardened `cross-build.sh`, which is a
manifest input, so the digest changed and the hpkg was rebuilt. The binaries
are byte-identical to the first build. Only the `cross-build.sh` line of
`SOURCE-MANIFEST` differs. The rebuild ran on the live box
`i-0f7652dcdbb001ce8` (below):
- `build-hpkg.sh` printed `agent version: 3.3.3270.0`.
- It produced `amazon_ssm_agent-3.3.3270.0-9-arm64.hpkg`:
  - 36,861,884 bytes;
  - sha256 `39060002169a38b7a4f5f6dc199821bfd8393972a2067428642a2e66ea2f8888`;
  - `DeBeOS-Source-Digest: sha256:632817262b4f8d3912c3dbb757d517f7a49374c540c053c0ee690340fe23eec8`.

## Provenance and staging

- `haiku-hpkg-provenance check-pool` on a pool holding only the current hpkg
  printed `ok: … built from this tree's source (sha256:63281726…)`.
- Staged to `s3://haiku-graviton-668984504585-us-east-2/staging/ssm-agent/` as
  `amazon_ssm_agent-3.3.3270.0-9-arm64.hpkg` and
  `amazon_ssm_agent-3.3.3270.0-9.SOURCE-MANIFEST` (the manifest is also in this
  directory). Read back from S3, the sha256 matches.
- This replaced the first build, which had itself replaced #1179's patch-based
  `-9` (sha256 `608781f3…`).
- **Bake pools (merge order).** The staged `-8` checked against this tree fails
  with `FATAL: … built from source digest sha256:d7e988f0…, but this tree's … is
  sha256:63281726…`. The hint now points at SOPs 13.12 "Merge order"
  (`check-pool-8-against-this-tree.txt`). This is the failure every bake would
  hit if the PR merged before the pools were swapped. The pools and green were
  not touched.

## Live Done-when (#1177): throwaway box, not pvre-monitor

The box was `i-0f7652dcdbb001ce8`: c8g.large, launched from canonical
`ami-0883fe98dbcfd649d` (`haiku-oven-1797280645`, hrev59996). I tagged it
`Patch Group=AccountGuardian-PatchGroup-DO-NOT-DELETE` by hand. It has been
terminated. Files are prefixed `20261214T2118Z_i-0f7652dcdbb001ce8_`.

| step | time (UTC) | result |
|---|---|---|
| before | 21:15:28 (last ping) | AMI's `-8`, **AgentVersion 3.3.0.0**, Online, PlatformType Linux, PlatformName Haiku (`before-aws.log`) |
| install | 21:17:17 | Ran `pkgman install -y` of the staged `-9` (sha256 `39060002…`, the same as S3): `upgrade package amazon_ssm_agent-3.3.3270.0-8 to 3.3.3270.0-9`. Then ran `launch_roster stop/start x-vnd.debeos-amazon-ssm-agent`. The installed `amazon-ssm-agent` and `ssm-agent-worker` hashes match the build, and `-version` prints `3.3.3270.0` (`install.log`) |
| T0 | 21:17:35 | `start-associations-once` for PVRE `bdd14515-575f-463a-b45a-aa74ce828157` and Chronicle `16d79f59-3367-4c02-b920-45405a8608d7` |
| AgentVersion | 21:17:51, 21:21:20 | `describe-instance-information` shows **AgentVersion 3.3.3270.0**, PingStatus **Online** (`after-aws.log`) |
| Run Command | 21:17:3x | `AWS-RunShellScript` `a08c6387-d1db-43da-ac29-9f5691c80b6a` returned **Success**, rc 0. Output: the Haiku uname, `SSM Agent version: 3.3.3270.0`, and `ok-1177` (`runcommand.log`) |
| Chronicle | 21:17:37 | association **Success** (Linux and Windows steps skipped by the #1170 preconditions) |
| PVRE | 21:17:50 | association **Success**. `AWS:Application` = 27 entries, CaptureTime 21:17:36Z |
| compliance | 21:20:36 | both items **COMPLIANT**. The resource summary is `Association` **COMPLIANT** (2 C / 0 NC) |

The PVRE run's `collectCustomInventoryItems` step writes `curl: command not
found` to stderr. That script calls curl, which the lean image lacks. The same
line already appears in the #870/#871 evidence. The association is still
Success/COMPLIANT, and this has nothing to do with `-9`.

## Offline tests (Linux)

- `graviton/scripts/haiku-ssm-agent-version-selftest`: PASS. With `--mutate`
  the mutation is detected.
- `graviton/scripts/haiku-hpkg-provenance-selftest`: PASS, including the PR
  #555/#848 history replay. With `--mutate` the mutation is detected.

## After the merge: bake pools, green, fork branch (2026-12-14)

The steps were done in the order in SOPs 13.12 "Merge order", after #1182 merged as `84352fe3b040728dfa03ab4c241ccdb1e5c800c7`. Before (c), the oven bake `8e0005df-a145-45a7-8910-176575c5b2d2` finished with Succeeded and produced candidate `ami-03511b1e5ba7b8cac`. No bake was running in either pipeline during (c).

- **Source check.** `hpkg-source-manifest amazon_ssm_agent` regenerated from `84352fe3b0` is byte-identical to the staged `-9` `SOURCE-MANIFEST`: digest `sha256:632817262b4f…eec8`. So the staged `-9` (sha256 `39060002…8888`) was not rebuilt (`20261214T2150Z_manifest-check.log`).
- **(c) Bake pools.** In the trunk (`haikugravitonbakepipeline-workbucket…`) and oven (`haikugravitonovenpipeline-workbucket…`) `hpkg-pool/`, `-8` was replaced by `-9`: `-9` was copied in and `-8` removed. Each pool now holds exactly one `amazon_ssm_agent`.
  - A copy of `-8` stays at `staging/ssm-agent/amazon_ssm_agent-3.3.3270.0-8-arm64.hpkg`. It is sha256 `88f73a5d…09257`, identical to the pool files it replaced.
  - `haiku-hpkg-provenance check-pool` against `84352fe3b0` gives `ok … sha256:63281726…` and rc 0 for both pools.
  - Logs: `20261214T2151Z_pool-swap.log`, `20261214T2151Z_check-pool.log`.
- **(d) Green.** `haiku-repo-publish-ephemeral` was run from `84352fe3b0` on publisher `i-03045b96b69a364a1`, which is now terminated.
  - Result: `PUBLISHED 1 new package(s); skipped 0; repo now has 3298 (was 3298)`. `-9` superseded `-8`.
  - Coherence gate: `OK` (3 known-broken, all baselined).
  - Invalidations: beta `E531VGN7VDNBL` (by the publisher) and prod `EZBGMRSQZAMKW` `/arm64/repo*` (`I3RWSPTZRTHUYUIOY9CDBY3SGD`), both Completed.
  - `repo.sha256` on S3, on packages.debene.dev and on beta.repository.debene.dev is `942a011b8a5f097c796a005fb303e539fbfb29df3e0168cb87182ba7eb5ce1c1` (it was `fb842640…`).
  - The served index lists `amazon_ssm_agent 3.3.3270.0` revision 9.
  - The served hpkg is the publish-time re-stamp (packager only): sha256 `353c5e39…f6e2`. Its stamped digest still passes `check-pool` against `84352fe3b0`.
  - An earlier attempt (publisher `i-0377c31cbb89e1f89`) lost its driver process during bootstrap, before the publish lock. It published nothing, and I terminated it by hand.
  - Log: `20261214T2158Z_green-publish.log`.
- **(e) Fork.** `felipedbene/amazon-ssm-agent` branch `haiku/3.3.3270.0` was fast-forwarded to the docs-only `93ccf6c` (`HAIKU.md` rebase recipe). Tag `3.3.3270.0-haiku.1` is unchanged at `3cd613708a5f05b43c6894b0d71edfcd18f4e171`.

Not done here: a canonical box baked with `-9` (needed for #1177 Done-when), and AMI promotion.
