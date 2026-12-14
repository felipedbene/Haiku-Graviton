#!/bin/sh
# build-hpkg.sh -- assemble aws_cli-<ver>-<rev>-arm64.hpkg on a DeBeOS (Haiku)
# arm64 box, using the native `package` tool. Modeled on the SSM agent's
# ../../ssm-agent/package/build-hpkg.sh (issue #1190).
#
# SCAFFOLD STATUS: the pinned forks (felipedbene/aws-cli, felipedbene/aws-crt-
# python; ../SOURCE) do not build yet -- the awscrt Haiku port is in flight.
# Every spot that consumes a fork build artifact is marked `TODO(fork)`. Do not
# expect this to produce an hpkg until the install tree in $BINDIR exists.
#
# Runs ON a Haiku arm64 instance (the `package` tool is not available when
# cross-compiling from Linux). Inputs:
#   BINDIR   the AWS CLI v2 install tree produced by the fork build -- the
#            directory that contains `dist/aws` (and `dist/aws_completer`), i.e.
#            the layout `aws-cli`'s own installer stages. TODO(fork): the port
#            team's build/cross-build.sh writes this; default is a placeholder.
#            (default /boot/home/aws-cli/install)
#   PKGDIR   dir holding this script's siblings (aws_cli.PackageInfo, launch-aws,
#            aws-config, Apache-2.0) -- default: the directory this script is in
#   OUTDIR   where to write the hpkg (default /boot/home)
#   STAGING  packagefs staging root (default /boot/home/aws-cli-pkg/root)
#
# CRITICAL: -z zlib. The lean image's packagefs has no zstd reader, so a
# zstd-compressed hpkg (Haiku's `package create` default) lands in
# system/packages but FAILS to activate at first boot. zlib activates in both
# the lean image and the full system. Same constraint as the SSM agent and the
# OpenSSH package.
set -eu

BINDIR="${BINDIR:-/boot/home/aws-cli/install}"
PKGDIR="${PKGDIR:-$(cd "$(dirname "$0")" && pwd)}"

# The version comes from .PackageInfo, the only place it is declared, so the
# file name and the package inside it cannot disagree (the bake pools and
# UserBuildConfig select by FILE NAME). A VERSION override is accepted only if
# it matches. Parse defensively: first `version` line only, drop a CR (CRLF
# checkout), a trailing `#` comment, surrounding whitespace and optional quotes,
# then insist on <ver>[~<pre>]-<rev>, the shape the file name needs. This is the
# exact awk/grep the SSM build-hpkg.sh enforces.
PKGINFO="$PKGDIR/aws_cli.PackageInfo"
if [ ! -r "$PKGINFO" ]; then
	echo "build-hpkg.sh: cannot read $PKGINFO" >&2
	exit 1
fi
PKGINFO_VERSION="$(awk '
	{ sub(/\r$/, "") }
	/^[ \t]*version([ \t]|$)/ {
		sub(/^[ \t]*version/, "")
		sub(/#.*$/, "")
		gsub(/^[ \t]+|[ \t]+$/, "")
		if ($0 ~ /^".*"$/)
			$0 = substr($0, 2, length($0) - 2)
		print
		exit
	}' "$PKGINFO")"
if [ -z "$PKGINFO_VERSION" ]; then
	echo "build-hpkg.sh: no version in $PKGINFO" >&2
	exit 1
fi
if ! printf '%s\n' "$PKGINFO_VERSION" | grep -Eqx \
		'[0-9A-Za-z_]+(\.[0-9A-Za-z_]+)*(~[0-9A-Za-z_.]+)?-[0-9]+'; then
	echo "build-hpkg.sh: malformed version '$PKGINFO_VERSION' in $PKGINFO" \
		"(want <ver>[~<pre>]-<rev>, e.g. 2.44.0-1)" >&2
	exit 1
fi
if [ -n "${VERSION:-}" ] && [ "$VERSION" != "$PKGINFO_VERSION" ]; then
	echo "build-hpkg.sh: VERSION=$VERSION disagrees with .PackageInfo" \
		"($PKGINFO_VERSION); bump the PackageInfo instead" >&2
	exit 1
fi
VERSION="$PKGINFO_VERSION"
OUTDIR="${OUTDIR:-/boot/home}"
STAGING="${STAGING:-/boot/home/aws-cli-pkg/root}"
OUT="$OUTDIR/aws_cli-${VERSION}-arm64.hpkg"

# Upstream tag the revision packages (version without its -rev).
CLI_TAG="${VERSION%-*}"

AWS_DIST="$BINDIR/dist/aws"

# Version self-check: `aws --version` must report the PackageInfo's upstream
# version, so a build cannot ship a dist tree whose version disagrees with the
# package name. TODO(fork): this needs the real install tree. Until the forks
# build, $BINDIR/dist/aws is absent and the check is skipped with a loud notice
# rather than failing, so the scaffold is reviewable; once the dist exists the
# check is enforced.
if [ -x "$AWS_DIST" ]; then
	CLI_SAYS="$("$AWS_DIST" --version 2>&1)" || {
		echo "build-hpkg.sh: '$AWS_DIST --version' failed: $CLI_SAYS" >&2
		exit 1
	}
	# aws-cli v2 prints e.g. "aws-cli/2.44.0 Python/3.14.7 haiku/... ..."
	CLI_VER="$(printf '%s\n' "$CLI_SAYS" | tr -d '\r' | sed -n 's#^aws-cli/\([^ ]*\).*#\1#p' | head -1)"
	if [ "$CLI_VER" != "$CLI_TAG" ]; then
		echo "build-hpkg.sh: $AWS_DIST reports version '$CLI_VER', but .PackageInfo" \
			"is $VERSION (upstream $CLI_TAG). Rebuild from the pinned fork tag." >&2
		exit 1
	fi
	echo "aws-cli version: $CLI_VER"
else
	echo "build-hpkg.sh: NOTICE: no install tree at $AWS_DIST -- scaffold mode." >&2
	echo "build-hpkg.sh: TODO(fork): point BINDIR at the AWS CLI v2 install tree" >&2
	echo "build-hpkg.sh: built from ../SOURCE once the port forks are green." >&2
fi

echo "== assembling packagefs layout in $STAGING =="
rm -rf "$STAGING"
mkdir -p "$STAGING/bin" "$STAGING/data/aws_cli" "$STAGING/data/licenses"

# Apache-2.0 is not a Haiku system license, so `package create` requires it to
# be bundled (data/licenses/<name>) or it fails validation with "License
# 'Apache-2.0' isn't contained in package!".
cp "$PKGDIR/Apache-2.0" "$STAGING/data/licenses/Apache-2.0"

# The `aws` command wrapper (applies the classic-transfer-client default).
cp "$PKGDIR/launch-aws" "$STAGING/bin/aws"
chmod 555 "$STAGING/bin/aws"

# The packaged default config the wrapper falls back to.
cp "$PKGDIR/aws-config" "$STAGING/data/aws_cli/aws-config"

# TODO(fork): stage the AWS CLI v2 install tree (the bundled python runtime
# layout the fork build produces) under data/aws_cli/dist. The wrapper execs
# data/aws_cli/dist/aws. Until the forks build, $BINDIR/dist is absent; the
# scaffold writes an empty dist/ so the layout is reviewable, and the wrapper
# prints the "scaffold, not built" notice (exit 127) at runtime.
if [ -d "$BINDIR/dist" ]; then
	mkdir -p "$STAGING/data/aws_cli/dist"
	cp -R "$BINDIR/dist/." "$STAGING/data/aws_cli/dist/"
	chmod 555 "$STAGING/data/aws_cli/dist/aws" 2>/dev/null || true
	[ -e "$STAGING/data/aws_cli/dist/aws_completer" ] && \
		chmod 555 "$STAGING/data/aws_cli/dist/aws_completer" 2>/dev/null || true
else
	mkdir -p "$STAGING/data/aws_cli/dist"
	echo "build-hpkg.sh: WARNING: staged an EMPTY data/aws_cli/dist (no $BINDIR/dist)." >&2
fi

# Provenance (#846): stamp the digest of the source manifest into the package
# description, which is where the bake's check-pool reads it. Same mechanism as
# the SSM agent. $BINDIR/SOURCE-MANIFEST is written next to the install tree on
# the build host (what it was BUILT from); the tree's copy is computed here
# (what this checkout says it SHOULD be built from). If both are present they
# must agree.
#
# TODO(scripts-owner): graviton/scripts/hpkg-source-manifest does not yet have
# an `aws_cli` case, and graviton/scripts/haiku-hpkg-provenance does not yet
# list aws_cli in PACKAGES/REBUILD. Those two shared scripts are outside this
# package's file ownership (#1190 part 3), so adding the aws_cli case is a
# deferred wiring item. Until it lands, the generator exits non-zero for
# aws_cli, TREE_MANIFEST is empty, and -- with no $BINDIR/SOURCE-MANIFEST -- the
# build stops here with the instruction below, exactly as the SSM build does
# when it can find no manifest. The aws_cli case must read ../SOURCE (both fork
# pins) and this package's launch-aws + aws-config inputs.
MANIFEST_GEN="${MANIFEST_GEN:-$PKGDIR/../../../scripts/hpkg-source-manifest}"
TREE_MANIFEST=""
BIN_MANIFEST=""
if [ -f "$MANIFEST_GEN" ]; then
	TREE_MANIFEST="$(sh "$MANIFEST_GEN" aws_cli 2>/dev/null || true)"
fi
[ -f "$BINDIR/SOURCE-MANIFEST" ] && BIN_MANIFEST="$(cat "$BINDIR/SOURCE-MANIFEST")"
if [ -n "$TREE_MANIFEST" ] && [ -n "$BIN_MANIFEST" ]; then
	if [ "$TREE_MANIFEST" != "$BIN_MANIFEST" ]; then
		echo "build-hpkg.sh: the install tree in $BINDIR was built from different source than this tree" >&2
		printf '%s\n' "$BIN_MANIFEST" > "$STAGING.bin-manifest"
		printf '%s\n' "$TREE_MANIFEST" > "$STAGING.tree-manifest"
		diff "$STAGING.bin-manifest" "$STAGING.tree-manifest" >&2 || true
		echo "Rebuild from this tree, or package from the tree it came from." >&2
		exit 1
	fi
	MANIFEST="$TREE_MANIFEST"
elif [ -n "$TREE_MANIFEST" ]; then
	echo "build-hpkg.sh: WARNING: no $BINDIR/SOURCE-MANIFEST; stamping this tree's manifest," \
		"which asserts the install tree was built from it" >&2
	MANIFEST="$TREE_MANIFEST"
elif [ -n "$BIN_MANIFEST" ]; then
	MANIFEST="$BIN_MANIFEST"
else
	echo "build-hpkg.sh: no source manifest: neither '$MANIFEST_GEN aws_cli' nor $BINDIR/SOURCE-MANIFEST" >&2
	echo "TODO(scripts-owner): add the aws_cli case to graviton/scripts/hpkg-source-manifest" >&2
	echo "(and aws_cli to graviton/scripts/haiku-hpkg-provenance PACKAGES/REBUILD), or ship" >&2
	echo "SOURCE-MANIFEST next to the install tree. See the note above and README.md." >&2
	exit 1
fi
mkdir -p "$STAGING/data/aws_cli"
printf '%s\n' "$MANIFEST" > "$STAGING/data/aws_cli/source-manifest"
DIGEST="$(sha256sum "$STAGING/data/aws_cli/source-manifest" 2>/dev/null \
	|| shasum -a 256 "$STAGING/data/aws_cli/source-manifest")"
DIGEST="${DIGEST%% *}"
sed "s/^\(description[[:space:]]*\".*\)\"[[:space:]]*\$/\1 DeBeOS-Source-Digest: sha256:$DIGEST\"/" \
	"$PKGDIR/aws_cli.PackageInfo" > "$STAGING/.PackageInfo"
grep -q "DeBeOS-Source-Digest: sha256:$DIGEST\"" "$STAGING/.PackageInfo" || {
	echo "build-hpkg.sh: could not stamp the source digest into the description line" >&2
	exit 1
}
echo "source digest: sha256:$DIGEST"

echo "== package create (-z zlib) =="
rm -f "$OUT"
package create -z zlib -C "$STAGING" -i "$STAGING/.PackageInfo" "$OUT"

echo "== result =="
ls -la "$OUT"
package list "$OUT" | head -40 || true
echo "sha256:"
sha256sum "$OUT" 2>/dev/null || shasum -a 256 "$OUT"
