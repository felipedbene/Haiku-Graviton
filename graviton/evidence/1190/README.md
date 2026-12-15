# Evidence — #1190 part 3+5: official AWS CLI v2 hpkg, built and proven

The `aws_cli` hpkg (official AWS CLI v2) was built natively on a DeBeOS/Haiku
arm64 box from pinned forks and proven against the spike verb list and the
publish path. This directory is the record.

## Build host

- Instance `i-0a7e91b267a41bb27` (c7g.large, `ami-0883fe98dbcfd649d`, us-east-2,
  tags `Name=aws-cli-port-1190 ephemeral=true`), reached over SSM. Left running.
- `python3.14.7`, system OpenSSL 3, gcc 13.3.0. Toolchain:
  `pkgman install -y python3.14 gcc gcc_syslibs_devel binutils make cmake git haiku_devel openssl3_devel`.

## Pinned sources (what it was built from)

| component | repo | ref | commit |
|---|---|---|---|
| AWS CLI v2 (upstream) | aws/aws-cli | tag 2.44.0 | 488e702dc590657c4b4c61a00c76f35148cb7b74 |
| aws-cli fork | felipedbene/aws-cli | branch haiku/2.44.0 | 3c84704e8028d6ec622d8827913f8fbeaae950e5 |
| aws-crt-python fork | felipedbene/aws-crt-python | branch haiku/build | 1ed6acf06a1f92aace3215f970c64e624e959e75 |
| aws-c-io sub-fork | felipedbene/aws-c-io | branch haiku/event-loop | cfc028578616bed2280b62de0435f4b8a73bd8ed |

The aws-cli fork branch is upstream 2.44.0 plus a single HAIKU.md (not packaged),
so the CLI is built unmodified. `awscrt` is built from the aws-crt-python fork
with its `crt/aws-c-io` submodule repointed to the aws-c-io sub-fork; every other
CRT submodule stays at its upstream pin. `source-manifest.txt` is the machine
manifest; its sha256 is stamped into the hpkg description as the
`DeBeOS-Source-Digest`.

## The package

| field | value |
|---|---|
| file | `aws_cli-2.44.0-1-arm64.hpkg` |
| sha256 | `76b786da08cafb74ef9a2feb76f682ae44aefd345355709b6c4d80bdf22ac7fa` |
| bytes | 34,634,638 (zlib — the lean image packagefs has no zstd reader) |
| source digest | `sha256:dc6ef3eb8e4e43ad3927cb32ca6c583da5b41ddbb12c0726e7465e0de46b81e7` |
| provides | `aws_cli = 2.44.0`, `cmd:aws = 2.44.0` |
| requires | `haiku`, `python3.14` |
| installed `aws --version` | `aws-cli/2.44.0 Python/3.14.7 Haiku/R1~beta6+development source/arm64` |

The CLI runs on the system `python3.14` (it is not PyInstaller-frozen):
`data/aws_cli/dist/lib` is the bundled site-packages, `data/aws_cli/dist/aws` is
a POSIX-sh launcher that runs `python3.14 -m awscli`. `bin/aws` (the packaged
`launch-aws` wrapper) applies `preferred_transfer_client=classic` as a fallback.

## Part 5 — verb list (installed `aws` from the hpkg)

Full output in `verb-results.txt`. Every verb exited 0.

| verb | result |
|---|---|
| `aws --version` | aws-cli/2.44.0 … source/arm64 |
| `aws sts get-caller-identity` | ok (instance role `ssm-instance-profile`) |
| `aws s3 ls` | ok (lists account buckets) |
| `aws s3 cp` up + down | ok; **sha256 round-trip MATCH** |
| `aws s3 sync` | ok |
| `aws s3 sync --delete` | ok |
| `aws s3 rm` | ok |
| `aws cloudfront list-distributions` | ok |
| `aws ssm describe-instance-information` | ok |
| `aws help`, `aws s3 cp help` | ok (rc=0) |

Credentials are the box's SSM instance role; S3 writes went to a scratch prefix
under `s3://haiku-graviton-668984504585-us-east-2/scratch/1190-awscli-proof/`,
created and removed by the proof run. No published pool object was touched.

## Part 5 — publish path, classic vs debeos-aws

500 files, 2.0 MiB total, same set (`sync-timings.txt`). The classic transfer
client (the hpkg default on Haiku) vs the interim `debeos-aws 0.2.1`:

| operation (500 files) | aws v2 (classic) | debeos-aws |
|---|---|---|
| `s3 sync` up | **4.82 s** | 36.78 s |
| `s3 sync` down | **5.02 s** | 34.08 s |
| `s3 sync --delete` | 2.44 s | — |

`aws` is ~7× faster than the one-object-at-a-time `debeos-aws`, consistent with
the spike (3.46 s / 3.65 s). The CRT transfer client is unsupported on Haiku
today (its kqueue event loop never surfaces socket write-readiness), which is
why the package defaults to classic; see the aws-c-io fork `HAIKU.md`.

## Part 6 — installed size

- Staged install tree (uncompressed): **225 MiB**; hpkg (zlib): 34,634,638 bytes.
- Largest components: `awscli/botocore/data` 130 MiB (service models — required),
  `awscli/examples` 29 MiB, `_awscrt.abi3.so` 5.6 MiB, `docutils` 4.9 MiB,
  `prompt_toolkit` 4.3 MiB; `*.pyc` 1,120 files / 15 MiB.
- **Safe prune: none at meaningful scale.** `botocore/data` is the service model
  set and cannot be trimmed without breaking services. `awscli/examples` looks
  prunable but is NOT: the help system reads global fragments from it
  (`examples/global_synopsis.rst`, `global_options.rst`), so removing the
  directory breaks `aws help` and `aws <cmd> help` (verified: exit 255). `*.pyc`
  are kept deliberately — packagefs is read-only, so shipping them avoids
  recompiling on every invocation. Only bundled unit-test trees (e.g.
  `colorama/tests`, a few KiB) are dead weight, not worth diverging the shipped
  package from what `build-install-tree.sh` reproduces.

## Reproduce

On a DeBeOS arm64 box, from a checkout of this tree:

```sh
sh graviton/go-arm64/aws-cli/build-install-tree.sh /boot/home/awscli-final
cd graviton/go-arm64/aws-cli
BINDIR=/boot/home/awscli-final OUTDIR=/boot/home sh package/build-hpkg.sh
```

Note: run the big `git clone` steps as their own shell command when driving the
box over SSM AWS-RunShellScript — a very large checkout in the same script makes
the SSM plugin end the script early (reported Success) before later steps run.
