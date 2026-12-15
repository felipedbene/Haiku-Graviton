# debeos_cloudwatch hpkg: the CloudWatch host-metrics daemon (#1186)

`debeos-cloudwatch` publishes host metrics to CloudWatch namespace `DeBeOS/Host`.
What it does, IAM and the bake: `graviton/docs/cloudwatch-metrics-bake.md`.

## Where the code is

The daemon lives in its own repo, <https://github.com/felipedbene/debeos-cloudwatch>.
History up to 0.1.0 was imported from `felipedbene/haiku-mgmt-agent`, keeping only
the files the daemon uses (SigV4, TLS/HTTP, JSON, metrics, timesync). This repo
holds only:

| file | job |
|---|---|
| `SOURCE` | the pin: repo, tag, commit |
| `package/debeos_cloudwatch.PackageInfo` | version `<tag>-<revision>` |
| `package/launch-debeos_cloudwatch` | the `launch_daemon` job |
| `package/build-hpkg.sh` | the recipe |

## Build

On a DeBeOS arm64 box with gcc, make, git and curl (a builder from
`/haiku-graviton/builder-ami-id`), from a checkout of this tree:

    sh graviton/go-arm64/debeos-cloudwatch/package/build-hpkg.sh

It fetches the repo at the pinned tag and refuses to build unless the tag is the
pinned commit, the checkout is clean, the tag matches the PackageInfo version and
the source's `kVersion` matches the tag. It builds the pinned mbedTLS 3.6.2
(sha256-checked) and the daemon with the repo's own scripts, checks
`debeos-cloudwatch --version`, stamps the source digest into the description and
writes `debeos_cloudwatch-<ver>-<rev>-arm64.hpkg` (zlib).

The bake's `haiku-hpkg-provenance check-pool --package debeos_cloudwatch` refuses
a pool file whose stamp is not this tree's digest
(`graviton/scripts/hpkg-source-manifest debeos_cloudwatch`).

## Releases

| hpkg | source | binary sha256 |
|---|---|---|
| `0.1.0-1` | `haiku-mgmt-agent` `b5e48c2` (unmerged PR #6), no stamp | `930a266e…c8452` |
| `0.1.0-2` | `debeos-cloudwatch` tag `0.1.0` = `7fe0d18` | `930a266e…c8452` (same bytes) |

`0.1.0-2` is the same binary as `0.1.0-1`. It differs in the packager field, the
stamped digest and the shipped `data/debeos_cloudwatch/source-manifest`. Proof:
`docs/REPRODUCING.md` in the repo and `graviton/evidence/1186/`.

## Changing the daemon

1. PR in `felipedbene/debeos-cloudwatch`. Commit message says why and links the
   issue here.
2. After merge, annotated tag `X.Y.Z` on the tip. `kVersion` in
   `src/cw_metrics_main.cpp` must say `X.Y.Z`.
3. Here: move `tag` and `commit` in `SOURCE`, set the PackageInfo version to
   `X.Y.Z-1` (or bump the revision for a repackage), run `build-hpkg.sh`, stage,
   then replace the pool file in every bake pool in the order of
   `graviton/ops/SOPs.md` 13.13.

`--logs` (CloudWatch Logs) is in no tag. See `docs/LOGS.md` in the repo.
