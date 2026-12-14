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

The box was `i-0c3902f4ca4b18c7a`: c7g.large, AMI `ami-079d827ec4e1989ea`,
hrev59996. It was launched for this and has been terminated.

- `build-hpkg.sh` with the fork binaries printed `agent version: 3.3.3270.0` and
  built `amazon_ssm_agent-3.3.3270.0-9-arm64.hpkg`:
  - 36,861,875 bytes;
  - sha256 `c9c00e4a38d4ef47037e1ae5b9a875ecab27eba20ed85a30192d044c4458ca10`;
  - `DeBeOS-Source-Digest: sha256:4785006eab19b534be9669ce52cbf17c19ddbe6ef977a5e2d9ebaa2019d8d215`.
- **Negative check.** The same `-9` PackageInfo over the `-8` binaries gave rc=1
  and no hpkg: `reports version '3.3.0.0', but .PackageInfo is 3.3.3270.0-9`.
- The fork's tests, cross-compiled `GOOS=haiku` from the tag, all PASS on the
  box:
  - `agent/plugins/inventory/gatherers/application`, with its testdata;
  - `agent/framework/runpluginutil`, including the `platformType` precondition
    tests;
  - `agent/session/controlchannel`.
- Logs:
  - `20261214T2054Z_i-0c3902f4ca4b18c7a_build-hpkg-9-and-negative.log`
  - `20261214T2055Z_i-0c3902f4ca4b18c7a_fork-tests.log`

## Provenance and staging

- `haiku-hpkg-provenance check-pool` on a pool holding only that hpkg printed
  `ok: … built from this tree's source (sha256:4785006e…)`.
- Staged to `s3://haiku-graviton-668984504585-us-east-2/staging/ssm-agent/` as
  `amazon_ssm_agent-3.3.3270.0-9-arm64.hpkg` and
  `amazon_ssm_agent-3.3.3270.0-9.SOURCE-MANIFEST` (the manifest is also in this
  directory). Read back from S3, the sha256 matches.
- These objects replaced a superseded `-9` (sha256 `608781f3…`) from the
  patch-only attempt, PR #1179.

## Offline tests (Linux)

- `graviton/scripts/haiku-ssm-agent-version-selftest`: PASS. With `--mutate`
  the mutation is detected.
- `graviton/scripts/haiku-hpkg-provenance-selftest`: PASS, including the PR
  #555/#848 history replay. With `--mutate` the mutation is detected.
