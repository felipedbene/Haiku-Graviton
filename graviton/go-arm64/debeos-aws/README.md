# debeos-aws — a native AWS client for DeBeOS on Haiku arm64

`debeos-aws` is a minimal, CGO-free AWS client that runs natively on Haiku
arm64 (AWS Graviton). It exists to retire the ephemeral Linux publish peer
(DeBeOS #120): the package-repo publish path needs **bulk S3** plus a
**CloudFront invalidation**, and until now a headless Haiku box could not do
either — the baked `debeos-ssm-agent` only does single-file `s3 cp`, and there
is no native `aws` CLI.

This tool covers exactly the verbs the publish flow calls (`graviton/scripts/haiku-repo-add`):

| publish-path call                                  | debeos-aws                          |
| -------------------------------------------------- | ----------------------------------- |
| `aws s3 sync <repo>/packages/ <local>/` (~1900 objs) | `debeos-aws s3 sync <s3> <dir>`     |
| `aws s3 sync <local>/packages/ <repo>/ --delete`   | `debeos-aws s3 sync <dir> <s3> --delete` |
| `aws s3 cp <local>/repo <repo>/repo`               | `debeos-aws s3 cp <local> <s3>`     |
| `aws s3 rm <incoming>/<pkg>`                        | `debeos-aws s3 rm <s3>`             |
| `aws cloudfront create-invalidation ...`           | `debeos-aws cloudfront create-invalidation ...` |

`package_repo` (the other half of the publish path) is already a Haiku host
tool, so once bulk S3 is native the ephemeral Linux publish peer is no longer
required.

## Verbs

```
debeos-aws s3 ls   [s3://bucket[/prefix]]
debeos-aws s3 cp   <src> <dst>            # local<->s3 or s3<->s3, one object; "-" = stdin/stdout
debeos-aws s3 sync <src> <dst> [--delete] [--exclude GLOB] [--include GLOB]
debeos-aws s3 rm   <s3://bucket/key>
debeos-aws cloudfront create-invalidation --distribution-id ID --paths /a /b ...
debeos-aws version
```

Credentials come from the default AWS chain — on a headless Graviton box that
is the **EC2 instance-role provider over IMDS**. Region: `--region`,
`AWS_REGION`/`AWS_DEFAULT_REGION`, or IMDS placement (defaults to `us-east-2`).

Every transfer is checked end to end (issue 1137). An upload is reported only
after a `HeadObject` shows the object at exactly the local size; a download is
written to a temp file beside the destination and renamed into place only when
its byte count matches the object's `ContentLength`, so an interrupted or short
transfer fails instead of leaving a plausible-looking file. A download then
recomputes the object's ETag from the written file (MD5 for a single PUT,
md5-of-part-MD5s `-N` for multipart; valid for SSE-S3, which every bucket here
uses) and fails on a mismatch. `DEBEOS_AWS_VERIFY=full` runs the same content
pass after an upload (it costs a full re-read: 208 s -> 673 s for 20 GB);
`DEBEOS_AWS_VERIFY=0` skips it on downloads.

A download preallocates the whole file (`ftruncate`) before the concurrent ranged
writes. Without that, BFS loses data: an extending write zero-fills the gap below
its offset after dropping the inode lock (`Inode::WriteAt` -> `FillGapWithZeros`,
`src/add-ons/kernel/file_systems/bfs/Inode.cpp:1640-1664`), clobbering parts other
goroutines already wrote there. Measured on a c8g.2xlarge: a 20,401,094,656-byte
download came back the right size with 268,104 bytes wrong; with preallocation and
the ETag check it is byte-identical. Files go up as
multipart uploads in 64 MiB parts, 8 at a time (`DEBEOS_AWS_PART_SIZE_MB`,
`DEBEOS_AWS_CONCURRENCY`); the part size is raised automatically so no file needs
more than S3's 10000 parts, which covers the ~20 GB raw OS image of a native bake
in ~300 parts.

`sync` uses the awscli default comparator (copy if the destination is missing,
the size differs, or the source is newer) and supports ordered
`--include`/`--exclude` glob rules (last match wins). Only `local<->s3` sync is
implemented, which is all the publish path uses.

## Who uses it

- `graviton/scripts/ssm-run`: the remote wrapper resolves `/boot/system/bin/debeos-aws`
  (then `aws`) to fetch a > 64 KiB script from S3 and to upload the script's own
  stdout/stderr, because the DeBeOS SSM agent never writes `OutputS3`. With no S3
  copy and an inline copy at SSM's 24000-character cap, `ssm-run` exits 3.
- `graviton/scripts/haiku-aws` (the publish path), `pipeline/ops-lambdas/run_ssm.py`
  (build waves), `haiku-nativebuild`, `haiku-builder-s3-client check`.
- A native bake's image upload: `debeos-aws s3 cp haiku-mmc.image s3://...` with
  the builder instance role, no presigned URL.

On a DeBeOS box: `pkgman install debeos_aws` (published to the green pool).

## Tests

`go test ./...` runs the transfer paths (single PUT, multipart, ranged GET,
stdin/stdout, sync with filters and `--delete`) against an in-process fake S3,
plus the short-upload and short-download failure cases. It needs only the module
cache; on DeBeOS: `pkgman install golang`, then
`GOPATH=/boot/home/go GOCACHE=/boot/home/.cache/go-build GOFLAGS=-mod=readonly go test ./...`.

## Why Go, not Python (aws-cli v2)

aws-cli v2 is Python with C extensions (`cryptography` → OpenSSL/Rust). A native
Python + C-extension stack on Haiku arm64 is a large, uncertain port. The Go
path is far more tractable and reuses proven ground:

- **The Go toolchain already works on Haiku arm64** (the korli-go fork extended
  to arm64; see `graviton/docs/archive/go-arm64-bringup-scope.md`). HTTPS + the
  concurrent netpoller are hardware-proven on Graviton (M2).
- **aws-sdk-go-v2 is pure-Go and CGO_ENABLED=0-friendly**, with pure-Go
  `crypto/tls` — the exact properties that made the SSM-agent bring-up work.
- **An S3 client needs no `fork`+`exec`**, so it dodges the one open toolchain
  blocker (B1) that stalls the full amazon-ssm-agent port.

## Build

Cross-built from an amd64 Linux host with the korli-go toolchain (the toolchain
binary is amd64-hosted; the module proxy must be reachable, so this is done on a
throwaway builder EC2, not the corp workstation whose proxy is DNS-sinkholed):

```
GOROOT_HAIKU=/opt/korli-go ./build.sh
# -> debeos-aws: ELF 64-bit AArch64 Haiku, interpreter /system/runtime_loader, CGO-free
```

`go.mod`/`go.sum` pin aws-sdk-go-v2 (S3 + CloudFront + s3/manager + config).

## Native build and package (issue 867)

`package/build-hpkg.sh` builds this module **on** a DeBeOS arm64 box with the
DeBeOS `golang` package (`GOFLAGS=-mod=readonly`, so only what `go.mod`/`go.sum`
pin can be fetched) and packages it as `debeos_aws`, which installs the binary at
`/boot/system/bin/debeos-aws`, the first S3 client the build-wave wrapper
(`pipeline/ops-lambdas/run_ssm.py`), `haiku-nativebuild` and the provisioner
resolve. `graviton/scripts/haiku-builder-s3-client install <iid>` stages the
inputs and runs it; `haiku-bake-builder` does that on every builder bake and then
refuses to create an AMI unless `haiku-builder-s3-client check` round-trips a
nonce through the client to the work bucket. The package description carries
`DeBeOS-Source-Digest` from `graviton/scripts/hpkg-source-manifest debeos_aws`.

## Proven (2026-09-18, Graviton c7g.large, canonical ami-04493ac7c3fe0d304)

Running natively on Haiku (hrev59996), authenticating **only** via the EC2
instance role over IMDS — no static keys:

```
### s3 ls (instance role via IMDS)
2026-09-18 21:45:41    9896204 awscli120/debeos-aws
2026-09-18 21:42:57       5879 awscli120/debeos-aws-src.tgz
...
### s3 cp DOWN
download: s3://.../go.sum -> /boot/home/gosum.txt (5296 bytes)
### s3 cp UP
upload: /boot/home/proof.txt -> s3://.../proof/proof.txt
### sync UP round-trip
sync up: 2 copied, 0 deleted
### sync DOWN into fresh dir
sync down: 2 copied, 0 deleted    (content verified)
```

The seed step (getting this binary onto the box) reused the existing native
single-file GET: `debeos-ssm-agent s3 cp s3://.../debeos-aws /boot/home/debeos-aws`.

## Status / not-yet-covered

- **`s3 rm` / `sync --delete`**: implemented and correct — surfaced a clean
  `AccessDenied` when the test box's role lacked `s3:DeleteObject` on the scratch
  bucket. The real publish target (the repo/hpkg bucket) grants delete, and the
  build-fleet role already carries `GetObject`/`PutObject`/`ListBucket`/
  `DeleteObject` + `cloudfront:CreateInvalidation` there. The `DeleteObjects`
  batch path checks the per-key `Errors` array (a false "deleted" was fixed).
- **`cloudfront create-invalidation`**: implemented and linked, but **not fired
  against the live CDN distribution** in this pass (that would touch the green
  pool). It should be validated as the last step of a real publish.
- **`s3<->s3` sync** and multi-source globbing beyond the publish path are not
  implemented (unneeded).

## Peer retired (#68)

`haiku-repo-add` now routes its `aws s3`/`aws cloudfront` calls through
`graviton/scripts/haiku-aws`, which prefers `debeos-aws` on a Haiku box (and
falls back to the stock `aws` on a Linux builder). The whole publish therefore
runs natively on a Haiku Graviton box -- `package`/`package_repo` (native host
tools) build the index, `debeos-aws` (via the EC2 instance role over IMDS) does
the bulk S3 + CloudFront -- driven by `graviton/scripts/haiku-repo-publish-native`.
No Ubuntu peer.

Proven natively (Graviton c7g.large, Haiku hrev59996, instance role only): a
from-empty publish of two hpkgs to a scratch prefix -- index rebuilt with
`package_repo create`, packages + `repo`/`repo.info`/`repo.sha256` uploaded via
`debeos-aws s3 sync`/`cp`, incoming pruned with `s3 rm`, and a
`cloudfront create-invalidation` -- all on the Haiku box, then verified against
S3. The legacy `haiku-repo-publish-ephemeral` (Ubuntu peer) is kept only as the
Linux fallback.
