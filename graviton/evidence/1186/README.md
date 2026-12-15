# #1186 evidence: debeos-cloudwatch in its own repo, pinned

Builder `i-0e3850d5a8ccada32` (c8g.xlarge, builder AMI `ami-01c56b0e3cee85419`,
Haiku hrev59996, gcc 13.3.0), 2026-12-14, driven with `graviton/scripts/ssm-run`.

## The shipped package

Both bake pools hold the same `debeos_cloudwatch-0.1.0-1-arm64.hpkg`:

    6f3aa819a68f7d227d4e26b519e2e907682974d237835b5c4be418193b42fe78  haikugravitonbakepipeline-workbucket.../hpkg-pool/
    6f3aa819a68f7d227d4e26b519e2e907682974d237835b5c4be418193b42fe78  haikugravitonovenpipeline-workbucket.../hpkg-pool/

Inside it: `bin/debeos-cloudwatch`, 979984 bytes, sha256
`930a266ea32b0b391260e17a7a03684307dbb416339941c6d4ad4fef3b7c8452`, file dates
Sep 18 23:09, no source digest in the description.

## Reproduction (binary byte-identical)

| built from | sha256 of stripped binary |
|---|---|
| `haiku-mgmt-agent` `b5e48c2` (PR #6 head), its own Makefile, mbedTLS 3.6.2 static | `930a266e…c8452` |
| `debeos-cloudwatch` `9a5248d` (before the 0.1.0 tag), `tools/build-mbedtls.sh` + `make && make strip` | `930a266e…c8452` |
| `debeos-cloudwatch` tag `0.1.0` = `7fe0d18`, via `package/build-hpkg.sh` (the pinned recipe) | `930a266e…c8452` |

`cmp` against the baked binary printed no difference. The `0.1.0` tag differs from
`9a5248d` only by `docs/REPRODUCING.md`.

## The pinned recipe

    == debeos-cloudwatch 0.1.0 from 0.1.0 (7fe0d1817cf04b5d85bcabac8f898849f7df9d26) ==
    source digest: sha256:7531ee729e8efde51918d78a0a509cc5591a8184d76f3c0ffee27b99c815b486
    b7795a204c27df5869cd72876a1bd05eb5ca7e28279b96c1bc6b890b29d9cad7  debeos_cloudwatch-0.1.0-2-arm64.hpkg (427575 bytes)
    binary: 930a266ea32b0b391260e17a7a03684307dbb416339941c6d4ad4fef3b7c8452

## check-pool (run on the builder, this tree)

    ok: debeos_cloudwatch-0.1.0-2-arm64.hpkg was built from this tree's source (sha256:7531ee72…b486)
    check-pool rc=0

The old `0.1.0-1` fails, as it must (no stamp, no legacy record):

    FATAL: debeos_cloudwatch-0.1.0-1-arm64.hpkg (sha256 6f3aa819…fe78) carries no source digest ...
    old rc=1

## Runs, datapoints flow

`pkgman install` of `0.1.0-2` on the builder, `launch_roster` restart:

    debeos_cloudwatch-0.1.0-2-arm64.hpkg        (in /boot/system/packages)
    debeos-cloudwatch 0.1.0
    2026-12-14T22:07:20Z [INFO] debeos-cloudwatch 0.1.0 starting (namespace DeBeOS/Host, interval 60s)

`aws cloudwatch get-metric-statistics` CPUUtilization, InstanceId=i-0e3850d5a8ccada32:

    22:07  21.83
    22:08   0.19
    22:09   0.14

`list-metrics`: CPUUtilization, MemoryUtilization, MemoryUsedBytes,
MemoryAvailableBytes, DiskUtilization, DiskUsedBytes, NetworkInBytes,
NetworkOutBytes, ThreadCount.

`debeos-cloudwatch --help` lists no `--logs`, matching the doc now.

## Pools swapped (SOPs 13.13)

Staged at `s3://haiku-graviton-668984504585-us-east-2/staging/debeos-cloudwatch/`.
Both bake pools then held exactly one file, `debeos_cloudwatch-0.1.0-2-arm64.hpkg`
(sha256 `b7795a20…9cad7`). No bake was running (`haiku-graviton-bake` and
`haiku-oven-bake` last executions Succeeded). `check-pool` against the merged tree:

    pool-bake: ok: debeos_cloudwatch-0.1.0-2-arm64.hpkg was built from this tree's source (sha256:7531ee72…b486)
    pool-oven: ok: debeos_cloudwatch-0.1.0-2-arm64.hpkg was built from this tree's source (sha256:7531ee72…b486)

#1196 merged after that, as `6393d13`.

## Canonical box (Done-when)

`i-089e528f136afa2e9`, c8g.large, canonical `ami-0883fe98dbcfd649d`, launched with
`haiku-launch`. It booted with the baked `0.1.0-1`. `0.1.0-2` was fetched from
staging (via `debeos_aws` from the DeBeOS repo), installed and restarted:

    BEFORE: debeos_cloudwatch-0.1.0-1-arm64.hpkg
    b7795a204c27df5869cd72876a1bd05eb5ca7e28279b96c1bc6b890b29d9cad7  debeos_cloudwatch-0.1.0-2-arm64.hpkg
    AFTER: debeos_cloudwatch-0.1.0-2-arm64.hpkg
    930a266ea32b0b391260e17a7a03684307dbb416339941c6d4ad4fef3b7c8452  /boot/system/bin/debeos-cloudwatch
    source https://github.com/felipedbene/debeos-cloudwatch 0.1.0 7fe0d1817cf04b5d85bcabac8f898849f7df9d26
    2026-12-14T22:33:02Z [INFO] debeos-cloudwatch 0.1.0 starting (namespace DeBeOS/Host, interval 60s)

CPUUtilization, InstanceId=i-089e528f136afa2e9:

    22:34  0.31
    22:35  0.22

`list-metrics`: 9 metrics. SSM stayed `Online`. Both test instances were terminated
afterwards. The next canonical bake picks `0.1.0-2` up from the pools.
