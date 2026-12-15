#!/bin/sh
# build-hpkg-golang.sh -- runs ON a DeBeOS/Haiku arm64 box. Builds
# golang-<ver>-<rev>-arm64.hpkg from the pre-assembled packagefs layout in ./root
# (produced by stage-goroot.sh on the Linux cross-host). zlib-compressed: the
# lean image's packagefs has no zstd reader, so a zstd hpkg (Haiku's default)
# lands in system/packages but fails to activate at first boot.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="${ROOT:-$HERE/root}"
# The file name takes the version from the staged .PackageInfo, the one place
# it is declared (it used to hard-code revision 2; #1211).
PKGVER=$(sed -n 's/^version[[:space:]]*//p' "$ROOT/.PackageInfo" | head -1)
case "$PKGVER" in
*-[0-9]*) ;;
*) echo "build-hpkg-golang.sh: no <ver>-<rev> version in $ROOT/.PackageInfo" >&2; exit 1 ;;
esac
OUT="${OUT:-$HERE/golang-${PKGVER}-arm64.hpkg}"
VER="${PKGVER%-*}"

echo "== package create (-z zlib) golang ${VER} =="
rm -f "$OUT"
package create -z zlib -C "$ROOT" -i "$ROOT/.PackageInfo" "$OUT"

echo "== result =="
ls -la "$OUT"
echo "sha256:"
sha256sum "$OUT" 2>/dev/null || shasum -a 256 "$OUT"
package list -i "$OUT" 2>/dev/null | head -30 || true
