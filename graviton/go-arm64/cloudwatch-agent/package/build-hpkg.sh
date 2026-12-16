#!/bin/sh
# build-hpkg.sh [SRC] -- build amazon_cloudwatch_agent-<ver>-<rev>-arm64.hpkg
# natively on a DeBeOS (Haiku) arm64 box with golang, git, network access to
# github.com and the Go module proxy, and the `package` tool (a builder from
# /haiku-graviton/builder-ami-id, after `pkgman install golang`).
#
# Source (#1205). The port lives in its own repo, a fork of
# aws/amazon-cloudwatch-agent pinned in ../SOURCE by repo, tag and commit.
# Without SRC this clones `repo` at `tag` into a fresh directory and deletes it
# afterwards. With SRC (an existing checkout), SRC must be a git checkout whose
# HEAD is that commit and that has the tag. Either way it refuses to build
# unless `repo` is the fork below, the tag resolves to the pinned commit, the
# checkout has no modified, untracked or ignored files (before AND after the
# build), and the tag is `v<upstream>-haiku.<N>` for the upstream version the
# .PackageInfo declares (`1.300075.0-1` -> v1.300075.0-haiku.N).
#
# It then runs the fork's own haiku/build.sh (module overlay, -modfile; go.mod
# and go.sum stay upstream's, every other module is checked against go.sum),
# checks that the agent reports the fork tag as its version, and packages:
#
#   data/amazon_cloudwatch_agent/bin/   amazon-cloudwatch-agent, config-translator,
#                                       config-downloader, CWAGENT_VERSION (read
#                                       next to the binary), and this directory's
#                                       ctl, run and setup scripts
#   bin/amazon-cloudwatch-agent-ctl     symlink to the ctl, so it is on PATH
#   data/launch/amazon_cloudwatch_agent the setup job and the opt-in service
#   data/amazon_cloudwatch_agent/common-config.toml  upstream's template; the
#                                       setup script copies it into etc/ once
#   data/amazon_cloudwatch_agent/{source-manifest,toolchain,NOTICE,THIRD-PARTY}
#   data/licenses/MIT                   the fork's LICENSE
#   data/licenses/Amazon Software License  amazon-software-license.txt: the
#                                       ctl is derived from upstream's darwin
#                                       ctl, which is under the ASL
#
# Inputs: OUTDIR (default /boot/home), STAGING (default
# /boot/home/amazon-cloudwatch-agent-pkg/root), GOPATH (default /boot/home/go;
# the module cache, about 2 GB, is kept there between builds).
#
# CRITICAL: -z zlib. The lean image's packagefs has no zstd reader, so a zstd
# hpkg lands in system/packages but fails to activate.
set -eu

PKGDIR="$(cd "$(dirname "$0")" && pwd)"
HERE="$(cd "$PKGDIR/.." && pwd)"
TOP="${TOP:-$(cd "$PKGDIR/../../../.." && pwd)}"
PIN="$HERE/SOURCE"
PKGINFO="$PKGDIR/amazon_cloudwatch_agent.PackageInfo"
MANIFEST_GEN="$TOP/graviton/scripts/hpkg-source-manifest"
OUTDIR="${OUTDIR:-/boot/home}"
STAGING="${STAGING:-/boot/home/amazon-cloudwatch-agent-pkg/root}"
PKG_DATA=data/amazon_cloudwatch_agent
SCRIPTS="amazon-cloudwatch-agent-ctl amazon-cloudwatch-agent-run amazon-cloudwatch-agent-setup"
BINARIES="amazon-cloudwatch-agent config-translator config-downloader"

TMPSRC=""; WORK=""
cleanup() { [ -z "$TMPSRC" ] || rm -rf "$TMPSRC"; [ -z "$WORK" ] || rm -rf "$WORK"; }
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
die() { echo "build-hpkg.sh: $*" >&2; exit 1; }
[ $# -le 1 ] || { echo "usage: build-hpkg.sh [SRC]" >&2; exit 2; }
[ -r "$PKGINFO" ] || die "cannot read $PKGINFO"
[ -f "$MANIFEST_GEN" ] || die "no $MANIFEST_GEN (run from a checkout of the repo)"

# The pin and version checks come first: they need no Haiku tools, so
# haiku-hpkg-provenance-selftest runs them anywhere (CWA_CHECK_PIN_ONLY=1).
VERSION="$(sed -n 's/^version[[:space:]]*//p' "$PKGINFO" | head -1 | tr -d '\r"[:space:]')"
printf '%s\n' "$VERSION" | grep -Eqx '[0-9]+(\.[0-9]+)*-[0-9]+' \
	|| die "malformed version '$VERSION' in $PKGINFO (want <upstream>-<rev>)"
UPSTREAM="${VERSION%-*}"

pin() { sed -n "s/^$1[[:space:]]\{1,\}//p" "$PIN" | head -1; }
REPO="$(pin repo)"; FORK_TAG="$(pin tag)"; COMMIT="$(pin commit)"
[ -n "$REPO" ] && [ -n "$FORK_TAG" ] && [ -n "$COMMIT" ] || die "$PIN needs repo, tag and commit lines"
FORK_REPO=https://github.com/felipedbene/amazon-cloudwatch-agent
[ "$REPO" = "$FORK_REPO" ] || die "$PIN names repo '$REPO'; only $FORK_REPO is allowed"
printf '%s\n' "$COMMIT" | grep -Eqx '[0-9a-f]{40}' || die "$PIN commit '$COMMIT' is not a full sha"
case "$FORK_TAG" in
v"$UPSTREAM"-haiku.[0-9]*) ;;
*) die "fork tag $FORK_TAG is not for upstream v$UPSTREAM (.PackageInfo $VERSION)" ;;
esac
[ "${CWA_CHECK_PIN_ONLY:-0}" = 1 ] && { echo "pin ok: $FORK_TAG = $COMMIT for $VERSION"; exit 0; }

command -v package >/dev/null 2>&1 || die "no 'package' tool on this host (build on DeBeOS)"
command -v go >/dev/null 2>&1 || die "no go on PATH (pkgman install golang)"
[ "$(go env GOOS)/$(go env GOARCH)" = haiku/arm64 ] || die "go targets $(go env GOOS)/$(go env GOARCH), not haiku/arm64"
export GOPATH="${GOPATH:-/boot/home/go}"

if [ $# -eq 1 ]; then
	SRC="$(cd "$1" && pwd)"
else
	SRC="$(mktemp -d "${TMPDIR:-/tmp}/amazon-cloudwatch-agent-src.XXXXXX")"
	TMPSRC="$SRC"
	echo "== cloning $REPO at $FORK_TAG into $SRC =="
	git clone -q --depth 1 --branch "$FORK_TAG" "$REPO" "$SRC"
fi
HEAD="$(git -C "$SRC" rev-parse HEAD)" || die "$SRC is not a git checkout"
[ "$HEAD" = "$COMMIT" ] || die "$SRC is at $HEAD, but $PIN pins $FORK_TAG = $COMMIT"
TAGGED="$(git -C "$SRC" rev-parse -q --verify "refs/tags/$FORK_TAG^{commit}" || true)"
[ "$TAGGED" = "$COMMIT" ] || die "tag $FORK_TAG in $SRC is '${TAGGED:-missing}', not the pinned $COMMIT"
dirty() { git -C "$SRC" status --porcelain --untracked-files=all --ignored; }
DIRTY="$(dirty)"
[ -z "$DIRTY" ] || die "$SRC has modified, untracked or ignored files: $(printf '%s' "$DIRTY" | head -5 | tr '\n' ' ')"
[ -f "$SRC/haiku/build.sh" ] || die "$FORK_TAG has no haiku/build.sh"
echo "== amazon-cloudwatch-agent $UPSTREAM from $FORK_TAG ($COMMIT) =="

# haiku/build.sh copies the modules it overlays out of the module cache, so they
# have to be there already: on a fresh builder (empty GOPATH) it stops with
# "module ... has no directory (run go mod download)" (#1205). go mod download
# fills the cache under GOPATH, every module checked against go.sum, and writes
# nothing in SRC (the dirty check after the build would catch it if it did).
echo "== go mod download =="
(cd "$SRC" && GOTOOLCHAIN=local go mod download) || die "go mod download failed in $SRC"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/amazon-cloudwatch-agent-build.XXXXXX")"
OUT="$WORK/out"
VERSION="$FORK_TAG" sh "$SRC/haiku/build.sh" "$OUT"
DIRTY="$(dirty)"
[ -z "$DIRTY" ] || die "the build changed $SRC: $(printf '%s' "$DIRTY" | head -5 | tr '\n' ' ')"
for b in $BINARIES CWAGENT_VERSION; do
	[ -f "$OUT/$b" ] || die "haiku/build.sh at $FORK_TAG did not produce $b"
done
WANT="${FORK_TAG#v}"
[ "$(tr -d ' \r\n' < "$OUT/CWAGENT_VERSION")" = "$WANT" ] \
	|| die "CWAGENT_VERSION says '$(cat "$OUT/CWAGENT_VERSION")', expected $WANT"

rm -rf "$STAGING"
mkdir -p "$STAGING/bin" "$STAGING/$PKG_DATA/bin" "$STAGING/data/launch" "$STAGING/data/licenses"
for b in $BINARIES; do
	cp "$OUT/$b" "$STAGING/$PKG_DATA/bin/$b"
	chmod 555 "$STAGING/$PKG_DATA/bin/$b"
done
cp "$OUT/CWAGENT_VERSION" "$STAGING/$PKG_DATA/bin/CWAGENT_VERSION"
for s in $SCRIPTS; do
	cp "$PKGDIR/$s" "$STAGING/$PKG_DATA/bin/$s"
	chmod 555 "$STAGING/$PKG_DATA/bin/$s"
done
ln -s "../$PKG_DATA/bin/amazon-cloudwatch-agent-ctl" "$STAGING/bin/amazon-cloudwatch-agent-ctl"
cp "$PKGDIR/launch-amazon_cloudwatch_agent" "$STAGING/data/launch/amazon_cloudwatch_agent"
cp "$SRC/LICENSE" "$STAGING/data/licenses/MIT"
cp "$PKGDIR/amazon-software-license.txt" "$STAGING/data/licenses/Amazon Software License"
cp "$SRC/cfg/commonconfig/common-config.toml" "$STAGING/$PKG_DATA/common-config.toml"
cp "$SRC/NOTICE" "$STAGING/$PKG_DATA/NOTICE"
cp "$SRC/THIRD-PARTY" "$STAGING/$PKG_DATA/THIRD-PARTY"

# The packaged agent must report the fork tag (internal/version reads
# CWAGENT_VERSION next to the binary): "CWAgent/1.300075.0-haiku.N (go...; haiku; arm64)".
SAYS="$("$STAGING/$PKG_DATA/bin/amazon-cloudwatch-agent" -version 2>&1 | tr -d '\r' | head -1)"
case "$SAYS" in
"CWAgent/$WANT ("*"; haiku; arm64)") echo "agent version: $SAYS" ;;
*) die "packaged agent reports '$SAYS', expected CWAgent/$WANT (...; haiku; arm64)" ;;
esac

# Provenance (#846): the manifest names every input. Its digest goes into the
# description (`package list -i` shows it), and the manifest ships in the
# package. haiku-hpkg-provenance check-pool --package amazon_cloudwatch_agent
# compares it with the tree.
MANIFEST="$(sh "$MANIFEST_GEN" --top "$TOP" amazon_cloudwatch_agent)"
printf '%s\n' "$MANIFEST" > "$STAGING/$PKG_DATA/source-manifest"
{
	go version
	for b in $BINARIES; do echo "$b sha256 $(sha256sum "$OUT/$b" | sed 's/ .*//')"; done
} > "$STAGING/$PKG_DATA/toolchain"
DIGEST="$(sh "$MANIFEST_GEN" --top "$TOP" --digest amazon_cloudwatch_agent)"
sed "s/^\(description[[:space:]]*\".*\)\"[[:space:]]*\$/\1 DeBeOS-Source-Digest: $DIGEST\"/" \
	"$PKGINFO" > "$STAGING/.PackageInfo"
grep -q "DeBeOS-Source-Digest: $DIGEST\"" "$STAGING/.PackageInfo" \
	|| die "could not stamp the source digest into the description line"
echo "source digest: $DIGEST"

PKG_OUT="$OUTDIR/amazon_cloudwatch_agent-${VERSION}-arm64.hpkg"
echo "== package create (-z zlib) =="
rm -f "$PKG_OUT"
package create -z zlib -C "$STAGING" -i "$STAGING/.PackageInfo" "$PKG_OUT"
ls -la "$PKG_OUT"
sha256sum "$PKG_OUT"
cat "$STAGING/$PKG_DATA/toolchain"
