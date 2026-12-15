# aws_cli-2.44.0-3: POLLOUT-wakeup fix pinned, built, published (#1203, #1190)

The `poll()` wakeup-reduction fix (`felipedbene/aws-c-io@be485e4`,
`haiku/poll-reduce-wakeups`) is pinned into the shipped `aws_cli` hpkg and
published to the DeBeOS green repo pool. This directory records the evidence for
the `-3` revision; the earlier `-2` evidence under `graviton/evidence/1190/` and
the measurement comments on #1203 are unchanged.

## What changed from -2

- `aws-crt-python` fork: new branch `haiku/build-poll-wakeups`
  (`7560d35af3f89493357996c78dc1bc0edf49578e`), which is `haiku/build-poll`
  (`b782d30`) with the `crt/aws-c-io` submodule advanced from
  `haiku/poll-event-loop` (`c7ad2fe`) to `haiku/poll-reduce-wakeups`
  (`be485e4`). `haiku/build-poll` is left in place; the shipped `-2` still pins
  it.
- `graviton/go-arm64/aws-cli/SOURCE`: `crt_commit`, `crt_tag`, `crt_io_commit`,
  `crt_io_tag` repointed to the above. `preferred_transfer_client = crt` kept.
- `graviton/go-arm64/aws-cli/package/aws_cli.PackageInfo`: `2.44.0-2` -> `2.44.0-3`.

## The built package

| field | value |
|---|---|
| file | `aws_cli-2.44.0-3-arm64.hpkg` |
| sha256 (as built) | `30a90c4532cfd83ded565608893c2561cbaee341a1f6dda55397b4b1e20898a0` |
| size (as built) | 34,623,917 bytes |
| source digest | `sha256:c6a5a34ede54f125518b541cd94d330f070ed114c080614717f95045d46c0417` |
| staged | `s3://haiku-graviton-668984504585-us-east-2/staging/aws-cli/aws_cli-2.44.0-3-arm64.hpkg` |
| activated `aws --version` | `aws-cli/2.44.0 Python/3.14.7 Haiku/R1~beta6+development source/arm64` |

Built natively on DeBeOS arm64 box `i-0be4ce58b13aebf1b` (c7g.large, us-east-2):
awscrt wheel rebuilt clean from the pinned clone (crt-python `7560d35`,
`crt/aws-c-io` `be485e4`), awscli wheel from `felipedbene/aws-cli@3c84704`
(`haiku/2.44.0`), install tree assembled on the system `python3.14`, hpkg via
`package create -z zlib`. The build's `SOURCE-MANIFEST` digest equals the digest
computed from trunk (`source-manifest.txt`), so the package is provenance-clean.

The pool copy is 2 bytes smaller (34,623,915) than the as-built file because
`haiku-repo-add` re-stamps the single-vendor/single-packager metadata
(`DeBeOS <debeos@debene.dev>` -> `DeBeOS <packages@debene.dev>`); the package
contents and the stamped source digest are unchanged.

## The fix is in the shipped binary (poll-count.txt)

poll() interposer (`LD_PRELOAD`) against the **installed** `-3` on a 2 GiB
download, CRT transfer client:

| run | poll() calls | max_nfds |
|---|---:|---:|
| baseline `c7ad2fe` (ab.txt) | 5,624,534 | 11 |
| fixed `be485e4` same-launcher A/B (ab.txt) | 13,216 | 11 |
| **installed -3 package (this run)** | **11,914** | 26 |

11,914 is ~472x below the baseline and in line with the fixed figure, so the
POLLOUT-wakeup fix is genuinely in the packaged `.so`, not a stale build. The
2 GiB download byte-matched (sha256 `59a3c5a7...`).

## Verb list + CRT active (verb-results.txt, crt-active-proof.txt)

All verbs pass against the installed `-3`, and `--debug` shows the CRT S3
transfer client driving the transfer over the level-triggered poll() event-loop
(not classic). `~/.aws/config` is absent, so the packaged `crt` default applies.

## Published to the green pool (publish.txt)

`haiku-repo-add` (via `haiku-repo-publish-ephemeral`, a throwaway Ubuntu peer)
added `aws_cli-2.44.0-3-arm64.hpkg` to
`s3://haiku-graviton-hpkg-668984504585-us-east-2/debeos-repo-green/arm64/`,
rebuilt the index over 3299 packages (was 3298), and invalidated the prod
CloudFront dist. `pkgman refresh && pkgman search aws_cli` on a DeBeOS box
resolves `aws_cli-2.44.0-3` from `packages.debene.dev`. This is the gate for
PR #1208 (strip `debeos-aws`): `aws_cli` is now installable from the repo.
