#!/bin/sh
# build-hpkg.sh [SRC] -- build debeos_cloudwatch-<ver>-<rev>-arm64.hpkg natively
# on a DeBeOS (Haiku) arm64 box with gcc, make, git, curl and `package`.
#
# Source (#1186). The daemon lives in its own repo, pinned in ../SOURCE by repo,
# tag and commit. Without SRC this fetches `repo` at `tag` into a fresh
# directory and deletes it afterwards. With SRC (an existing checkout, e.g.
# offline), SRC must be a git checkout whose HEAD is that commit. Either way it
# refuses to build unless `repo` is the one below, the tag resolves to the
# pinned commit, the checkout has no modified, untracked or ignored files, and
# the tag is the upstream version the .PackageInfo declares
# (`0.1.0-2` -> tag 0.1.0).
#
# It then builds mbedTLS and the daemon with the repo's own tools/build-mbedtls.sh
# and Makefile, checks the built binary reports the version, and packages it.
# Tag 0.1.0 builds the same binary as debeos_cloudwatch-0.1.0-1 (the source's
# docs/REPRODUCING.md).
#
# Inputs: OUTDIR (default /boot/home), STAGING (default /boot/home/debeos-cloudwatch-pkg/root).
#
# CRITICAL: -z zlib. The lean image's packagefs has no zstd reader, so a zstd
# hpkg lands in system/packages but fails to activate.
set -eu

PKGDIR="$(cd "$(dirname "$0")" && pwd)"
HERE="$(cd "$PKGDIR/.." && pwd)"
TOP="${TOP:-$(cd "$PKGDIR/../../../.." && pwd)}"
PIN="$HERE/SOURCE"
PKGINFO="$PKGDIR/debeos_cloudwatch.PackageInfo"
MANIFEST_GEN="$TOP/graviton/scripts/hpkg-source-manifest"
OUTDIR="${OUTDIR:-/boot/home}"
STAGING="${STAGING:-/boot/home/debeos-cloudwatch-pkg/root}"

TMPSRC=""; WORK=""
cleanup() { [ -z "$TMPSRC" ] || rm -rf "$TMPSRC"; [ -z "$WORK" ] || rm -rf "$WORK"; }
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
die() { echo "build-hpkg.sh: $*" >&2; exit 1; }
[ $# -le 1 ] || { echo "usage: build-hpkg.sh [SRC]" >&2; exit 2; }
[ -r "$PKGINFO" ] || die "cannot read $PKGINFO"
[ -f "$MANIFEST_GEN" ] || die "no $MANIFEST_GEN (run from a checkout of the repo)"
command -v package >/dev/null 2>&1 || die "no 'package' tool on this host"

VERSION="$(sed -n 's/^version[[:space:]]*//p' "$PKGINFO" | head -1 | tr -d '\r"[:space:]')"
printf '%s\n' "$VERSION" | grep -Eqx '[0-9]+(\.[0-9]+)*-[0-9]+' \
	|| die "malformed version '$VERSION' in $PKGINFO (want <ver>-<rev>)"
TAG="${VERSION%-*}"

pin() { sed -n "s/^$1[[:space:]]\{1,\}//p" "$PIN" | head -1; }
REPO="$(pin repo)"; PIN_TAG="$(pin tag)"; COMMIT="$(pin commit)"
[ -n "$REPO" ] && [ -n "$PIN_TAG" ] && [ -n "$COMMIT" ] || die "$PIN needs repo, tag and commit lines"
ALLOWED=https://github.com/felipedbene/debeos-cloudwatch
[ "$REPO" = "$ALLOWED" ] || die "$PIN names repo '$REPO'; only $ALLOWED is allowed"
[ "$PIN_TAG" = "$TAG" ] || die "$PIN pins tag $PIN_TAG, but .PackageInfo $VERSION wants tag $TAG"

if [ $# -eq 1 ]; then
	SRC="$(cd "$1" && pwd)"
else
	SRC="$(mktemp -d "${TMPDIR:-/tmp}/debeos-cloudwatch-src.XXXXXX")"
	TMPSRC="$SRC"
	echo "== fetching $REPO at $PIN_TAG into $SRC =="
	git clone -q --depth 1 --branch "$PIN_TAG" "$REPO" "$SRC"
fi
HEAD="$(git -C "$SRC" rev-parse HEAD)" || die "$SRC is not a git checkout"
[ "$HEAD" = "$COMMIT" ] || die "$SRC is at $HEAD, but $PIN pins $PIN_TAG = $COMMIT"
TAGGED="$(git -C "$SRC" rev-parse -q --verify "refs/tags/$PIN_TAG^{commit}" || true)"
[ "$TAGGED" = "$COMMIT" ] || die "tag $PIN_TAG in $SRC is '${TAGGED:-missing}', not the pinned $COMMIT"
DIRTY="$(git -C "$SRC" status --porcelain --untracked-files=all --ignored)"
[ -z "$DIRTY" ] || die "$SRC has modified, untracked or ignored files: $(printf '%s' "$DIRTY" | head -5 | tr '\n' ' ')"
GOT="$(sed -n 's/.*kVersion = "\(.*\)".*/\1/p' "$SRC/src/cw_metrics_main.cpp")"
[ "$GOT" = "$TAG" ] || die "src/cw_metrics_main.cpp in $PIN_TAG says '$GOT', expected $TAG"
echo "== debeos-cloudwatch $TAG from $PIN_TAG ($COMMIT) =="

WORK="$(mktemp -d "${TMPDIR:-/tmp}/debeos-cloudwatch-build.XXXXXX")"
PREFIX="$WORK/mbedtls" sh "$SRC/tools/build-mbedtls.sh"
BUILD="$WORK/src"
mkdir -p "$BUILD"
cp -R "$SRC/." "$BUILD/"
rm -rf "$BUILD/.git"
(cd "$BUILD" && make MBEDTLS="$WORK/mbedtls" && make strip)
BIN="$BUILD/build/debeos-cloudwatch"
[ "$("$BIN" --version)" = "debeos-cloudwatch $TAG" ] || die "built binary reports '$("$BIN" --version)'"

rm -rf "$STAGING"
mkdir -p "$STAGING/bin" "$STAGING/data/launch" "$STAGING/data/licenses" "$STAGING/data/debeos_cloudwatch"
cp "$BIN" "$STAGING/bin/debeos-cloudwatch"
chmod 755 "$STAGING/bin/debeos-cloudwatch"
cp "$PKGDIR/launch-debeos_cloudwatch" "$STAGING/data/launch/debeos_cloudwatch"
cp "$SRC/LICENSE" "$STAGING/data/licenses/MIT"

# Provenance (#846): the manifest names every input. Its digest goes into the
# description (`package list -i` shows it) and the manifest ships in the package.
MANIFEST="$(sh "$MANIFEST_GEN" --top "$TOP" debeos_cloudwatch)"
printf '%s\n' "$MANIFEST" > "$STAGING/data/debeos_cloudwatch/source-manifest"
{ gcc --version | head -1; echo "binary sha256 $(sha256sum "$BIN" | sed 's/ .*//')"; } \
	> "$STAGING/data/debeos_cloudwatch/toolchain"
DIGEST="$(sh "$MANIFEST_GEN" --top "$TOP" --digest debeos_cloudwatch)"
sed "s/^\(description[[:space:]]*\".*\)\"[[:space:]]*\$/\1 DeBeOS-Source-Digest: $DIGEST\"/" \
	"$PKGINFO" > "$STAGING/.PackageInfo"
grep -q "DeBeOS-Source-Digest: $DIGEST\"" "$STAGING/.PackageInfo" \
	|| die "could not stamp the source digest into the description line"
echo "source digest: $DIGEST"

OUT="$OUTDIR/debeos_cloudwatch-${VERSION}-arm64.hpkg"
echo "== package create (-z zlib) =="
rm -f "$OUT"
package create -z zlib -C "$STAGING" -i "$STAGING/.PackageInfo" "$OUT"
ls -la "$OUT"
sha256sum "$OUT"
echo "binary: $(sha256sum "$STAGING/bin/debeos-cloudwatch")"
