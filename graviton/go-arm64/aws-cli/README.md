# aws_cli hpkg — the official AWS CLI v2, packaged for DeBeOS (#1190)

This directory packages the **official AWS CLI v2** (`github.com/aws/aws-cli`,
tag `2.44.0`, Apache-2.0), built for DeBeOS/Haiku arm64 from pinned port forks,
as an installable Haiku `.hpkg` that provides the `aws` command (`cmd:aws`). It
is part 3 of issue #1190 — replacing the interim `debeos-aws` S3/CloudFront
client with the real CLI. The layout and build mirror the SSM agent package
(`../../ssm-agent/package/`).

## Status — built, proven and published on the CRT transfer client (#1190 part 3+5+7, #1203)

The hpkg is **built from the pinned forks, proven, and published to the green
repo pool** on a DeBeOS arm64 box, with the **CRT transfer client as the
default** — the aws-c-io `poll()` event-loop backend (#1203) makes CRT work on
Haiku, and the `-3` revision removes its download POLLOUT busy-spin. Evidence
for `-2` (verb list, `--debug` CRT-active proof, CRT-vs-classic benchmark incl.
multipart, sizes, shas) is in `graviton/evidence/1190/`; the `-3` pin, build,
poll()-count, verb and publish evidence is in
`graviton/evidence/1203/wakeups-pin-v3/`.

- `aws_cli-2.44.0-3-arm64.hpkg`, zlib, 34,623,917 bytes (as built), sha256
  `30a90c4532cfd83ded565608893c2561cbaee341a1f6dda55397b4b1e20898a0`, source digest `sha256:c6a5a34ede54f125518b541cd94d330f070ed114c080614717f95045d46c0417`.
  Published to the green pool as `debeos-repo-green/arm64/packages/aws_cli-2.44.0-3-arm64.hpkg`
  (34,623,915 bytes after the single-packager re-stamp; contents and source
  digest unchanged). Resolves via `pkgman install aws_cli` from
  `packages.debene.dev`.
- Installed `aws --version`:
  `aws-cli/2.44.0 Python/3.14.7 Haiku/R1~beta6+development source/arm64`.
- **`-6` fixes the CRT client on many-CPU boxes (#1301).** Through `-5`, every
  `aws s3 cp`/`sync` on a 192-CPU c9g.metal-48xl failed with
  `AWS_ERROR_SYS_CALL_FAILURE` before sending a request: the CRT client sized
  its event-loop groups at half the CPUs (96 + 96 + 8 = 200 loops), each
  Haiku `poll()` loop holds a 2-fd wakeup pipe, and the default soft
  `RLIMIT_NOFILE` is 256. `-6` pins the aws-c-io fork's default-loop cap
  (16 per group on Haiku, so at most 40 loops; tag `v1.1.4-haiku.1`, through
  aws-crt-python tag `v0.38.3-haiku.1`), and the `aws` wrapper raises the
  soft fd limit to `min(hard, 1024)` before it runs the CLI, raise-only and
  never fatal (see "The `aws` wrapper" below). Boxes with 33 CPUs or fewer
  run the same loop count as before (half the CPUs is at most 16 there).
  - The cap applies only to groups created with the *default* count
    (`loop_count == 0`). The CLI's bootstrap group is one (`EventLoopGroup(None)`);
    the S3 body-streaming and file-I/O groups are not: aws-c-s3 passes them an
    explicit count copied from the bootstrap group (`s3_client.c`, same size
    and `min(8, n)`), so they follow the cap only through the bootstrap. A
    caller that passed an explicit bootstrap count would bypass the cap.
  - On a builder with 33 CPUs or fewer, the aws-c-io test that fails without
    the cap is `event_loop_group_static_default_loop_count` (it checks the
    default count for 34, 64, 192 and 448 CPUs directly).
    `event_loop_group_default_loop_count` builds a real group, so it only
    tells the fix apart on a box with 34 or more CPUs; the metal acceptance
    (40 `Starting event-loop thread` in `--debug`) covers that end to end.
- **`-5` adds the `aws help` dependencies.** `-4` declared only `haiku` and
  `python3.14`, so a fresh install had no roff formatter and `aws help` exited
  silently with no output. The command renders a generated man page rather than
  printing text. `-5` requires `cmd:groff` (from `groff`) and `cmd:man` (from
  `mandoc`), as capabilities rather than package names. Measured on a canonical
  box: `aws s3 ls` worked on `-4` while `aws help` produced nothing until
  `groff` and `mandoc` were installed by hand.
- **`-3` is broken for interactive use and is superseded by `-4`.** Its
  `launch-aws` wrapper resolved the package root with a logical `cd`/`pwd`.
  Haiku's `/bin` is a rootfs symlink to `/boot/system/bin`, so a bare `aws` from
  a login shell made `$0` `/bin/aws`, `/bin/..` collapsed to `/`, and the
  wrapper reported
  `aws: the AWS CLI v2 install tree is not present at //data/aws_cli/dist/aws`
  on a correctly installed package. `-4` resolves with `cd -P` / `pwd -P`, which
  walks the symlink first. Nothing else changes; the dist tree and the pins are
  identical. Rebuild and republish, then supersede `-3` in the repo.
  Every automated check passed on `-3` because each invokes the absolute
  `/boot/system/bin/aws`, where logical and physical resolution agree, so the
  verb list and the S3 round trip must be re-run through a bare `aws` from a
  login shell as well.
- Pins: see `SOURCE` (aws-cli fork, aws-crt-python fork, aws-c-io sub-fork,
  upstream aws/aws-cli 2.44.0). `-6` moved the aws-crt-python and aws-c-io
  pins for the loop cap (#1301). Through `-5` the pins were aws-cli fork
  `haiku/2.44.0` (3c84704), aws-crt-python fork `haiku/build-poll-wakeups`
  (7560d35), aws-c-io sub-fork `haiku/poll-reduce-wakeups` (be485e4). The `-3`
  revision advances the aws-c-io pin from `haiku/poll-event-loop` (c7ad2fe) to
  `haiku/poll-reduce-wakeups` (be485e4): the posix socket drops idle
  `POLLOUT`/`WRITABLE` interest on the level-triggered poll() backend, so a 2 GiB
  download's poll() calls fall from ~5.6M to ~12k and system CPU from ~55 s to
  ~3 s. The `-2` revision (aws-crt-python `haiku/build-poll` b782d30, aws-c-io
  c7ad2fe) was the CRT-default rebuild of the `-1` classic build. Each revision
  moved because the aws-c-io backend binary changed.
- The install tree is produced natively by `build-install-tree.sh` (it clones
  both forks at the pinned commits, builds `awscrt` with the poll backend and
  the AWS CLI v2 tree on the system `python3.14`, and writes
  `$BINDIR/SOURCE-MANIFEST`).
- The `aws_cli` case is wired into `graviton/scripts/hpkg-source-manifest` and
  `graviton/scripts/haiku-hpkg-provenance` (PACKAGES + REBUILD); the provenance
  selftest passes.
- Installed size measured; see `graviton/evidence/1190/`. `botocore/data`
  (~130 MiB) is required, and `awscli/examples` (~29 MiB) holds global help
  fragments the help system reads, so removing it breaks `aws help`. `*.pyc` are
  kept on purpose (packagefs is read-only; shipping them avoids recompiling each
  run).

Still a separate integration step (not in this PR):

- **Baking into the image** — same pattern as the SSM agent
  (`AddPackageFilesToHaikuImage`, a pool `--include`, `check-pool` in
  `cross-build.yml`).

## The package

`aws_cli-2.44.0-3-arm64.hpkg` (zlib-compressed). Package root maps to
`/boot/system`:

```
bin/aws                         # the `aws` command wrapper (launch-aws)
data/aws_cli/dist/...           # AWS CLI v2 install tree (bundled python)
data/aws_cli/aws-config         # packaged default config (CRT transfer client)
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
CRT-transfer-client default as a **fallback**, never overriding a config the
caller already chose, and (from `-6`, #1301) to raise the soft open-file limit:

- to `min(hard, 1024)`, only if the current soft limit is lower; a caller
  already above it keeps its limit;
- 1024 is `FD_SETSIZE`, so no fd the CLI or a child gets is out of range for
  `select()`; a non-root caller can do this, since raising soft up to hard
  needs no privilege;
- never fatal: if the limit cannot be read or set, the CLI runs anyway.

The CRT client needs one socket per connection on top of its event-loop pipes,
and connections scale with `target_bandwidth`/`max_concurrent_requests`, so the
loop cap alone does not bound it under the 256 default. Offline test:
`graviton/scripts/launch-aws-selftest` (`--mutate` proves each case can fail).

## CRT vs classic transfer client

`s3 cp`/`s3 sync` pick the **CRT** transfer client when
`preferred_transfer_client` is `auto` (the v2 default). The CRT client is
multi-part and multi-connection and is normally the faster path. On Haiku it now
works: the aws-c-io `poll()` event-loop backend (`felipedbene/aws-c-io` branch
`haiku/poll-reduce-wakeups`, pinned via `SOURCE`, #1203) makes the CRT client
connect (~0.013 s, vs the earlier kqueue 5 s `AWS_IO_SOCKET_NOT_CONNECTED`
timeout) and transfer, and (from `-3`) withdraws idle `POLLOUT` interest so a
download no longer busy-spins the loop. CRT passes the full verb list and the
publish path, and measured faster than classic for the small-file publish set:

| transfer, 500 × 128 KiB | up | down |
|---|---|---|
| aws-cli v2, `preferred_transfer_client=crt` (default) | **3.87 s** | **4.43 s** |
| aws-cli v2, `preferred_transfer_client=classic` | 5.12 s | 5.20 s |
| interim `debeos-aws`, retired #1208 (one object at a time) | 24.6 s | 35.0 s |

CRT's win is concentrated in the many-small-files shape. At a single ~34 MiB
hpkg (the publish unit) the two clients are a wash; for large single objects
(512 MiB and up) classic is markedly faster on Haiku (2 GiB upload: classic
~24 s vs CRT ~85 s). Full table, including multipart, in
`graviton/evidence/1190/benchmark-crt-vs-classic.md`. CRT is the default because
the publish path is hpkgs plus many small index files; classic stays a one-line
fallback for large-object workloads.

So the package ships `data/aws_cli/aws-config` with:

```ini
[default]
s3 =
    preferred_transfer_client = crt
```

`preferred_transfer_client` is a **config-file-only** setting; AWS CLI exposes
no environment-variable equivalent, which is why it ships as a file applied by
the wrapper. **classic** (botocore/urllib3) also passes every verb and remains
the documented fallback knob — set `preferred_transfer_client = classic` in your
own `~/.aws/config` to switch back.

**Override precedence** (`bin/aws` applies this; highest wins):

1. an `AWS_CONFIG_FILE` the caller already exported;
2. the caller's `~/.aws/config`, if it exists;
3. this packaged default (used only when neither of the above is present).

A user's own config is never overridden. On the publish-path boxes `HOME` is
typically empty (no `~/.aws/config`), so the fallback applies there and the
publish flow gets the CRT client. A user who **has** a `~/.aws/config` but has
**not** set `preferred_transfer_client` gets the AWS CLI default (`auto`, which
picks CRT for `s3 cp`/`sync`); they can pin either client explicitly.

## Provenance (#846)

Same mechanism as the SSM agent. `build-hpkg.sh` stamps
`DeBeOS-Source-Digest: sha256:<hex>` into the package description and ships the
manifest as `data/aws_cli/source-manifest`. The digest is the sha256 of
`graviton/scripts/hpkg-source-manifest aws_cli` (the `aws_cli` case is wired in).
The bake's `haiku-hpkg-provenance check-pool` then refuses a pool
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

## Live-test verb list (run on canonical DeBeOS boxes)

The spike's verb list was run on canonical DeBeOS boxes with the CRT client
active (confirmed with `--debug` that CRT, not classic, drives the transfer) and
every verb passed; sha256 round-trips matched:

```sh
aws --version
aws sts get-caller-identity
aws s3 ls
aws s3 cp <file> s3://<scratch-prefix>/            # and back; sha256 round-trip MATCH
aws s3 sync <dir> s3://<scratch-prefix>/ --delete  # 500 files; timings in evidence/1190/sync-timings.txt
aws s3 rm s3://<scratch-prefix>/<obj>
aws cloudfront list-distributions
aws ssm describe-instance-information
```

The real publish path was run end to end into a scratch repo prefix
(`haiku-repo-add`), then the package was published to the green pool. The verb
results, the CRT-active proof, the publish-path trace and the CRT-vs-classic
timings (where `aws` is ~7× faster than the retired one-object-at-a-time
`debeos-aws`) are recorded under [`graviton/evidence/1190/`](../../evidence/1190/);
the `-3` CRT publish, poll()-count and verb evidence is under
[`graviton/evidence/1203/wakeups-pin-v3/`](../../evidence/1203/wakeups-pin-v3/).
