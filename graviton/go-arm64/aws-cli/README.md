# aws_cli hpkg — the official AWS CLI v2, packaged for DeBeOS (#1190)

This directory packages the **official AWS CLI v2** (`github.com/aws/aws-cli`,
tag `2.44.0`, Apache-2.0), built for DeBeOS/Haiku arm64 from pinned port forks,
as an installable Haiku `.hpkg` that provides the `aws` command (`cmd:aws`). It
is part 3 of issue #1190 — replacing the interim `debeos-aws` S3/CloudFront
client with the real CLI. The layout and build mirror the SSM agent package
(`../../ssm-agent/package/`).

## Status — built and proven (#1190 part 3+5)

The hpkg is **built from the pinned forks and proven** on a DeBeOS arm64 box.
Evidence (verb list, publish-path timings, sizes, shas) is in
`graviton/evidence/1190/`.

- `aws_cli-2.44.0-1-arm64.hpkg`, zlib, 34,634,638 bytes, sha256
  `76b786da08cafb74ef9a2feb76f682ae44aefd345355709b6c4d80bdf22ac7fa`, source
  digest `sha256:dc6ef3eb8e4e43ad3927cb32ca6c583da5b41ddbb12c0726e7465e0de46b81e7`.
- Installed `aws --version`:
  `aws-cli/2.44.0 Python/3.14.7 Haiku/R1~beta6+development source/arm64`.
- Done here, resolving the former scaffold TODOs:
  1. `SOURCE` carries real pins — aws-cli fork `haiku/2.44.0` (3c84704),
     aws-crt-python fork `haiku/build` (1ed6acf), aws-c-io sub-fork
     `haiku/event-loop` (cfc0285), upstream aws/aws-cli 2.44.0.
  2. The install tree is produced natively by `build-install-tree.sh` (it clones
     both forks at the pinned commits, builds `awscrt` and the AWS CLI v2 tree on
     the system `python3.14`, and writes `$BINDIR/SOURCE-MANIFEST`).
  3. The `aws_cli` case is wired into `graviton/scripts/hpkg-source-manifest` and
     `graviton/scripts/haiku-hpkg-provenance` (PACKAGES + REBUILD); the provenance
     selftest passes.
  4. Installed size measured (225 MiB staged); see `graviton/evidence/1190/`.
     Nothing is safely prunable at scale — `botocore/data` (130 MiB) is required,
     and `awscli/examples` (29 MiB) holds global help fragments the help system
     reads, so removing it breaks `aws help`. `*.pyc` are kept on purpose
     (packagefs is read-only; shipping them avoids recompiling each run).

Still a separate integration step (not in this PR):

- **Baking into the image** — same pattern as the SSM agent
  (`AddPackageFilesToHaikuImage`, a pool `--include`, `check-pool` in
  `cross-build.yml`).
- **The awscrt CRT transfer client** — unsupported on Haiku today; a `poll()`
  event-loop backend is a separate performance follow-up. The package defaults to
  the classic transfer client in the meantime (see below).

## The package

`aws_cli-2.44.0-1-arm64.hpkg` (zlib-compressed). Package root maps to
`/boot/system`:

```
bin/aws                         # the `aws` command wrapper (launch-aws)
data/aws_cli/dist/...           # AWS CLI v2 install tree (bundled python)  TODO(fork)
data/aws_cli/aws-config         # packaged default config (classic transfer client)
data/aws_cli/source-manifest    # what it was built from (#846)
data/licenses/Apache-2.0        # bundled (not a Haiku system license)
.PackageInfo
```

**`provides`**: `aws_cli = 2.44.0`, `cmd:aws = 2.44.0`.
**`requires`**: `haiku`, `python3.14`. The CLI runs on the system `python3.14`
interpreter (spike: `python3.14.7` installs with `pkgman`). `python3.14` is the
package-name requires; `graviton/scripts/haiku-build-pip-hpkg` uses the
finer-grained `cmd:python3.14>=<x.y.z>` form, so pin to that once the
bundled-vs-system python layout is settled by the fork build. If the install
tree turns out fully self-contained (its own interpreter, not linked against the
system one), drop the `python3.14` requires — `TODO(fork)`.

**zlib is mandatory, not cosmetic.** The lean image's packagefs has no zstd
reader; a zstd hpkg (Haiku's `package create` default) lands in `system/packages`
but fails to activate at first boot. `build-hpkg.sh` uses `package create -z
zlib`, the same constraint that governs the SSM agent and the OpenSSH package.

### The `aws` wrapper (`launch-aws` → `bin/aws`)

Unlike the SSM package's launch job (a `launch_daemon` service), aws-cli is not
a daemon. `bin/aws` is a thin POSIX-sh exec wrapper around
`data/aws_cli/dist/aws`. Its only job beyond `exec` is to apply the Haiku
classic-transfer-client default as a **fallback**, never overriding a config the
caller already chose.

## Classic vs CRT transfer client

`s3 cp`/`s3 sync` pick the **CRT** transfer client when
`preferred_transfer_client` is `auto` (the v2 default). On Haiku the CRT client
fails every transfer with `AWS_IO_SOCKET_NOT_CONNECTED`: awscrt's kqueue event
loop does not drive Haiku sockets (spike 2026-12-14, #1190). The **classic**
(botocore/urllib3) client passes every verb, and is far faster here:

| transfer, 500 files | up | down |
|---|---|---|
| aws-cli v2, `preferred_transfer_client=classic` | **3.46 s** | **3.65 s** |
| interim `debeos-aws` (one object at a time) | 24.6 s | 35.0 s |

So the package ships `data/aws_cli/aws-config` with:

```ini
[default]
s3 =
    preferred_transfer_client = classic
```

`preferred_transfer_client` is a **config-file-only** setting; AWS CLI exposes
no environment-variable equivalent, which is why it ships as a file applied by
the wrapper.

**Override precedence** (`bin/aws` applies this; highest wins):

1. an `AWS_CONFIG_FILE` the caller already exported;
2. the caller's `~/.aws/config`, if it exists;
3. this packaged default (used only when neither of the above is present).

A user's own config is never overridden. On the publish-path boxes `HOME` is
typically empty (no `~/.aws/config`), so the fallback applies there and the
publish flow gets the classic client. A user who **has** a `~/.aws/config` but
has **not** set `preferred_transfer_client` gets the CRT default and must add the
setting themselves until the awscrt Haiku event-loop port lands — that port is
the real fix; the packaged classic default is the interim measure.

## Provenance (#846)

Same mechanism as the SSM agent. `build-hpkg.sh` stamps
`DeBeOS-Source-Digest: sha256:<hex>` into the package description and ships the
manifest as `data/aws_cli/source-manifest`. The digest is the sha256 of
`graviton/scripts/hpkg-source-manifest aws_cli` (the `aws_cli` case is deferred,
item 3 above). The bake's `haiku-hpkg-provenance check-pool` then refuses a pool
package whose digest is not trunk's, or a pool holding other than exactly one
`aws_cli-*`. A source change needs a revision bump in
`package/aws_cli.PackageInfo` and a rebuild; nothing rebuilds this package
automatically.

## Building the hpkg (once the forks are green)

`package create` runs on Haiku, not on a Linux cross-host, so the hpkg is
assembled on a Graviton DeBeOS box:

```sh
# On a DeBeOS/Haiku arm64 instance, from a copy of this package/ directory,
# with the AWS CLI v2 install tree (dist/) in $BINDIR. PKGDIR defaults to the
# directory build-hpkg.sh lives in.
BINDIR=/boot/home/aws-cli/install \
OUTDIR=/boot/home \
    sh ./build-hpkg.sh
# -> /boot/home/aws_cli-<version from .PackageInfo>-arm64.hpkg  (zlib)
```

`build-hpkg.sh` takes the version from `.PackageInfo` (one declaration, so the
file name and the package inside it cannot disagree), verifies `aws --version`
reports the PackageInfo's upstream version when the install tree is present,
bundles Apache-2.0, stages `bin/aws` + `data/aws_cli/{dist,aws-config}`, stamps
the source digest, and runs `package create -z zlib`.

The lean image has no `tar`, `gzip` or `curl`. Stream the install tree onto the
Haiku box over `haiku-ssh` (`haiku-ssh … 'cat > <path>' < <file>`), as the SSM
build does.

## Live-test verb list (run on a canonical DeBeOS box once built)

The spike's verb list, all expected to pass with the classic client; sha256 of
copied objects must match:

```sh
aws --version
aws sts get-caller-identity
aws s3 ls
aws s3 cp <file> s3://<scratch-prefix>/            # and back; compare sha256
aws s3 sync <dir> s3://<scratch-prefix>/ --delete  # 500-file timing vs debeos-aws
aws s3 rm s3://<scratch-prefix>/<obj>
aws cloudfront list-distributions
aws ssm describe-instance-information
```

Then run the real publish path end to end into a scratch repo prefix
(`haiku-repo-add`) and record timing vs `debeos-aws`. Evidence belongs under
`graviton/evidence/1190/`.
