# Baking the official AWS CLI v2 into the canonical AMI

The canonical DeBeOS image ships the real `aws` — `/boot/system/bin/aws`,
`cmd:aws` — from the DeBeOS-vendored `aws_cli` hpkg (issue #1190). It replaces
the interim native Go client `debeos-aws`, retired in #1208. Before this, `aws`
reached a box only through `pkgman install aws_cli` from the DeBeOS repo, so a
freshly launched canonical instance had no S3 client until something installed
one.

## What goes on the image

| Package | Source | Why |
|---|---|---|
| `aws_cli-2.44.0-3-arm64.hpkg` | DeBeOS repo (vendor `DeBeOS`) | the CLI itself; `bin/aws` + the bundled dist tree |
| `python3.14-3.14.7-1-arm64.hpkg` | pool | `aws_cli` requires it; `bin/aws` execs the dist tree on the system interpreter |
| `file`, `file_data`, `bzip2`, `libedit`, `libffi`, `xz_utils`, `sqlite`, `readline`, `gettext_libintl`, `libiconv` | pool | the part of the interpreter's closure the arm64 mirror does not serve |
| `expat` | mirror, added by name | `lib:libexpat >= 1.8.10`; `expat-2.5.0_bootstrap-1` meets the floor exactly |

Already on the lean image and reused: `lib:libssl` (the `openssl3` pin),
`lib:libz` (`zlib`), `lib:libzstd` (`zstd`), `lib:libncursesw` and
`lib:libncurses` (the `ncurses6-6.6-1` force-add from issue 784, which `readline`
and `libedit` also need).

## Why the interpreter has to come with it

`aws_cli` is **not** self-contained. Its metadata is literally

```
requires {
	haiku
	python3.14
}
```

and `package/launch-aws` execs `data/aws_cli/dist/aws`, which needs the system
CPython. A lean bake leaves `HG_FATTY` unset, so the developer closure that
carries `python3.14` is not force-added. Baking `aws_cli` alone would therefore
ship an image whose `aws` cannot start at all.

`graviton/ssh/UserBuildConfig` refuses that outcome: if `aws_cli` is in the pool
but any closure entry is missing, the bake **stops** with the missing filenames
rather than producing an image with a broken command.

## How the closure was determined

Read out of the hpkg metadata with `graviton/scripts/hpkg_meta.py`, not out of a
recipe — the same rule the `openssl3` floor follows, because haikuporter stamps
requirements from whatever was installed on the builder that linked the package:

```
$ python3 graviton/scripts/hpkg_meta.py python3.14-3.14.7-1-arm64.hpkg
requires: haiku >= r1~beta6_hrev59996-1, cmd:file, lib:libbz2 >= 1.0.8,
          lib:libedit >= 0.0.72, lib:libexpat >= 1.8.10, lib:libffi >= 8.1.4,
          lib:libintl >= 8.4.6, lib:liblzma, lib:libncursesw, lib:libsqlite3,
          lib:libssl, lib:libz, lib:libzstd
```

Two of those floors decide pool-vs-mirror:

- **`lib:libffi >= 8.1.4`** — the mirror serves `libffi-3.4.6_bootstrap-1`,
  which is below the soname floor. The pool copy `libffi-3.4.6-1` is used, the
  same reason the `HG_FATTY` dev block already pools it.
- **`lib:libexpat >= 1.8.10`** — `expat-2.5.0_bootstrap-1` provides exactly
  1.8.10, so the mirror copy is used and added by name.

Second-order dependencies: `sqlite` requires `lib:libreadline` (hence
`readline`), `gettext_libintl` requires `lib:libiconv` (hence `libiconv`), and
`file` requires `file_data` plus `lib:libz`.

## Where the wiring lives

**`graviton/ssh/UserBuildConfig`** force-adds the files into `system/packages`
with `AddPackageFilesToHaikuImage`, not `AddHaikuImageSystemPackages`. That
distinction is the same one the SSM agent and the CloudWatch daemon depend on:
the lean arm64 image carries no DeBeOS repository as a `HAIKU_REPOSITORIES`
member, so a by-name add resolves through the HaikuPortsLocal companion cache,
whose `package_repo create` validates every package against the HaikuPorts
repo-info vendor (`Haiku Project`) and rejects vendor `DeBeOS` — failing the
bake. Dropping the hpkg in as a file skips the solver and the vendor check while
still keeping it a package, so packagefs activates it on first boot.

`aws_cli` is matched by a version-agnostic `Glob`, like the SSM agent, and the
pool must hold **exactly one** `aws_cli-*`: `Glob` returns readdir order, the
publish is additive (#419), and two revisions in the pool would otherwise bake
whichever came first. The interpreter closure is pinned by **exact filename**
instead, like the `ncurses6`/`icu74` force-adds, because every one of those names
has a bootstrap or mirror sibling a loose glob would happily match.

**`graviton/pipeline/buildspecs/cross-build.yml`** syncs the files into
`$HG_POOL_DIR` and must-have-checks them. The check reads the
`local awsCliGlobPattern = ...` and `local pythonClosureFiles = ... ;` lines out
of `UserBuildConfig` rather than repeating the list, so the buildspec and the jam
config cannot drift apart — the failure mode that left the issue-784 `ncurses6`
pin inert for a whole release, sitting in an `if $(HG_FATTY)` block no buildspec
enters while the sync filter dropped the file anyway.

## Seeding the pool

The hpkg is built natively and published to the DeBeOS repo by the `aws_cli`
pipeline (see `graviton/go-arm64/aws-cli/README.md`); the bake pool is a separate
prefix and does **not** follow the publish automatically. Copy it across,
additively:

```sh
aws s3 cp \
  s3://<repo-bucket>/debeos-repo-green/arm64/packages/aws_cli-<version>-arm64.hpkg \
  s3://<work-bucket>/hpkg-pool/aws_cli-<version>-arm64.hpkg \
  --region us-east-2
```

Then remove the superseded revision from `hpkg-pool/`, because the bake requires
exactly one.

## Verifying on a baked box

```sh
aws --version                 # aws-cli/2.44.0 ... on the system python3.14
aws sts get-caller-identity   # instance role, via the baked SSM agent's profile
aws s3 ls s3://<bucket>/      # CRT transfer client, per the packaged aws-config
```

The packaged default config selects `preferred_transfer_client=crt` (#1203);
`classic` stays available as a documented fallback knob. See
`graviton/go-arm64/aws-cli/README.md` and the evidence under
`graviton/evidence/1190/`.
