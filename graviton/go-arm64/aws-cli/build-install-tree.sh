#!/bin/sh
# build-install-tree.sh BINDIR
#
# Build the official AWS CLI v2 install tree for DeBeOS/Haiku arm64 from the
# forks pinned in ./SOURCE, and write BINDIR/SOURCE-MANIFEST next to it, ready
# for package/build-hpkg.sh. Issue #1190.
#
# Runs ON a DeBeOS (Haiku) arm64 box: awscrt is a native C extension and the CLI
# runs on the system python3.14, so this is a native build, not a cross-build.
# The box needs a toolchain that is NOT in the canonical AMI:
#
#   pkgman install -y python3.14 gcc gcc_syslibs_devel binutils make cmake git \
#       haiku_devel openssl3_devel
#
# binutils is the easy miss (without it gcc dies "cannot execute 'as'").
#
# Output under BINDIR:
#   dist/lib/            bundled site-packages (awscli + vendored botocore/s3transfer,
#                        awscrt, and the pure-python runtime deps)
#   dist/aws             POSIX-sh launcher: python3.14 -m awscli
#   dist/aws_completer   POSIX-sh launcher: python3.14 -m awscli.completer
#   SOURCE-MANIFEST      graviton/scripts/hpkg-source-manifest aws_cli
#
# It refuses to build unless each fork HEAD is the pinned commit in ./SOURCE and
# the aws-crt-python submodule crt/aws-c-io is the pinned aws-c-io commit.
set -eu

[ $# -eq 1 ] || { echo "usage: build-install-tree.sh BINDIR" >&2; exit 2; }
mkdir -p "$1"; BINDIR="$(cd "$1" && pwd)"
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/SOURCE"
MANIFEST_GEN="$HERE/../../scripts/hpkg-source-manifest"

die() { echo "build-install-tree.sh: $*" >&2; exit 1; }
pin() { sed -n "s/^$1[[:space:]]\{1,\}//p" "$SRC" | head -1; }

CLI_REPO="$(pin repo)"; CLI_TAG="$(pin tag)"; CLI_COMMIT="$(pin commit)"
CRT_REPO="$(pin crt_repo)"; CRT_TAG="$(pin crt_tag)"; CRT_COMMIT="$(pin crt_commit)"
IO_COMMIT="$(pin crt_io_commit)"
UP_TAG="$(pin upstream_tag)"
[ -n "$CLI_REPO$CLI_COMMIT$CRT_REPO$CRT_COMMIT$IO_COMMIT" ] || die "SOURCE missing pins"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/awscli-build.XXXXXX")"
export CC=gcc CXX=g++ AWS_CRT_BUILD_USE_SYSTEM_LIBCRYPTO=1

echo "== clone aws-crt-python $CRT_TAG ($CRT_COMMIT) + submodules =="
git clone --branch "$CRT_TAG" --recurse-submodules "$CRT_REPO" "$WORK/aws-crt-python"
GOT="$(git -C "$WORK/aws-crt-python" rev-parse HEAD)"
[ "$GOT" = "$CRT_COMMIT" ] || die "aws-crt-python at $GOT, SOURCE pins $CRT_COMMIT"
GOT_IO="$(git -C "$WORK/aws-crt-python/crt/aws-c-io" rev-parse HEAD)"
[ "$GOT_IO" = "$IO_COMMIT" ] || die "crt/aws-c-io at $GOT_IO, SOURCE pins $IO_COMMIT"

echo "== clone aws-cli $CLI_TAG ($CLI_COMMIT) =="
git clone --branch "$CLI_TAG" "$CLI_REPO" "$WORK/aws-cli"
GOT="$(git -C "$WORK/aws-cli" rev-parse HEAD)"
[ "$GOT" = "$CLI_COMMIT" ] || die "aws-cli at $GOT, SOURCE pins $CLI_COMMIT"

echo "== build venv =="
python3.14 -m venv "$WORK/venv"
. "$WORK/venv/bin/activate"
python -m ensurepip --upgrade
python -m pip install -U pip setuptools wheel flit_core

echo "== build awscrt wheel =="
python -m pip wheel --no-build-isolation "$WORK/aws-crt-python" -w "$WORK/wheels"

# Runtime deps (pyproject [project].dependencies minus awscrt, which is pinned to
# the fork wheel above). Installed into the venv so the aws-cli pep517 backend
# (which imports awscli -> botocore -> jmespath to build its autocomplete index)
# can import them, then again into the install tree.
DEPS="colorama>=0.2.5,<0.4.7 docutils>=0.10,<0.20 ruamel.yaml>=0.15.0,<=0.19.1 ruamel.yaml.clib>=0.2.0,<=0.2.15 prompt-toolkit>=3.0.24,<3.0.52 distro>=1.5.0,<1.9.0 python-dateutil>=2.1,<=2.9.0 jmespath>=0.7.1,<1.1.0 urllib3>=1.25.4,<=2.6.3 wcwidth<0.3.0"

echo "== build awscli wheel =="
python -m pip install $DEPS "$WORK"/wheels/awscrt-*.whl
python -m pip wheel --no-build-isolation --no-deps "$WORK/aws-cli" -w "$WORK/wheels"

echo "== assemble install tree =="
LIB="$BINDIR/dist/lib"
rm -rf "$BINDIR/dist"
mkdir -p "$LIB"
# awscli pins awscrt==0.38.1; we ship the Haiku fork wheel (reports 1.0.0.dev0).
# Install awscli with --no-deps so pip does not reject the fork wheel, and bring
# every other dep in explicitly. The classic transfer client (the only one that
# works on Haiku) exercises none of the CRT API surface that differs.
python -m pip install --target "$LIB" $DEPS "$WORK"/wheels/awscrt-*.whl
python -m pip install --target "$LIB" --no-deps "$WORK"/wheels/awscli-*.whl

cat > "$BINDIR/dist/aws" <<'LAUNCH'
#!/bin/sh
# AWS CLI v2 launcher (DeBeOS #1190): run bundled awscli on the system python3.14.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
PYTHONPATH="$HERE/lib${PYTHONPATH:+:$PYTHONPATH}"
export PYTHONPATH
exec /boot/system/bin/python3.14 -s -m awscli "$@"
LAUNCH
chmod 555 "$BINDIR/dist/aws"
cat > "$BINDIR/dist/aws_completer" <<'LAUNCH'
#!/bin/sh
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
PYTHONPATH="$HERE/lib${PYTHONPATH:+:$PYTHONPATH}"
export PYTHONPATH
exec /boot/system/bin/python3.14 -s -m awscli.completer "$@"
LAUNCH
chmod 555 "$BINDIR/dist/aws_completer"

echo "== version self-check =="
V="$("$BINDIR/dist/aws" --version 2>&1)"
echo "$V"
case "$V" in
*"aws-cli/$UP_TAG"*) ;;
*) die "aws --version does not report aws-cli/$UP_TAG: $V" ;;
esac

echo "== write SOURCE-MANIFEST =="
sh "$MANIFEST_GEN" aws_cli > "$BINDIR/SOURCE-MANIFEST"
cat "$BINDIR/SOURCE-MANIFEST"

rm -rf "$WORK"
echo "== install tree ready in $BINDIR =="
