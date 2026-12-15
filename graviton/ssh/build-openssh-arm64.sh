#!/bin/bash
# build-openssh-arm64.sh -- cross-build OpenSSH for Haiku/arm64 and wrap it in
# an hpkg, on the c7g.metal builder.
#
# Why this exists: HaikuPorts publishes NO arm64 package repository at all
# (https://eu.hpkg.haiku-os.org/haikuports/master/ lists only riscv64, x86_64
# and x86_gcc2), so there is no prebuilt openssh hpkg to drop in. Everything
# below is a cross-build against the Haiku arm64 tree that the builder already
# has.
#
# It is deliberately independent of jam: it only *reads* the already-built
# haiku/haiku_devel package staging directories. It does not run jam, so it is
# safe to run while someone else is building an image (jam and this script must
# not both write generated.arm64, but this script never writes there).
#
# It runs on both bake hosts (issue #1136): the Linux cross host (CodeBuild,
# cross-tools-arm64) and a native DeBeOS builder (the box's own gcc, host
# objects under objects/haiku_host, LIBRARY_PATH, no sudo). The host-dependent
# paths come from graviton/scripts/haiku-bake-host-tools.
#
# Usage:  ./build-openssh-arm64.sh
#         BUILD_OPENSSH_CHECK_ONLY=1 ./build-openssh-arm64.sh   (resolve the host
#         layout, run the sanity checks and stage the sysroot, then stop -- used
#         by graviton/scripts/haiku-bake-host-tools-selftest)
# Output: $OUT/$PKG_NAME-$OSSH_VERSION-$PKG_REVISION-arm64.hpkg
#         $OUT/image/{sshd_config,ssh_config,launch-sshd,services,authorized_keys}
set -euo pipefail

HAIKU_TOP=${HAIKU_TOP:-/opt/haiku/haiku}
GEN=${GEN:-$HAIKU_TOP/generated.arm64}
OUT=${OUT:-/opt/haiku/ssh}
SYSROOT=${SYSROOT:-/opt/haiku/sysroot-arm64}
OSSH_VERSION=${OSSH_VERSION:-10.4p1}
ZLIB_VERSION=${ZLIB_VERSION:-1.3.1}
# The Haiku patchset for OSSH_VERSION comes from haikuports, pinned to the commit
# that introduced it: master only carries the patchset for its current version,
# so an upstream version bump 404s every bake (haikuports a1fcf91857, 10.6p1,
# 2026-10-09). Bump both together.
HAIKUPORTS_REV=${HAIKUPORTS_REV:-abfcb50d4e6782a1d97bd3fabb72c036c4942c14}
# The package is NOT named "openssh" (issue 986). The DeBeOS repo carries the
# HaikuPorts recipe build of openssh, linked against openssl3, under that name.
# Same name and version would make the two builds one package identity with two
# different contents: pkgman would treat a box as already having the repo build,
# and the first repo revision above this one would replace this sshd on the next
# `pkgman update`. That replacement removes sshd_boot.sh, which the launch job
# runs, and the repo build's privsep path, key types and post-install differ
# from this one's. Under a distinct name the repo build is never an update
# candidate for this package (libsolv's policy_findupdatepackages() takes a
# different name only if it "replaces" this one, which the recipe does not), and
# the CONFLICTS below make installing the repo build a solver problem that has
# to be answered, not a silent swap.
PKG_NAME=openssh_debeos
PKG_REVISION=1
SRCDIR="$(cd "$(dirname "$0")" && pwd)"

CT=$GEN/cross-tools-arm64
PB=$GEN/objects/haiku/arm64/packaging/packages_build/minimum
DEVPKG=$PB/hpkg_-haiku_devel.hpkg/contents
RTPKG=$PB/hpkg_-haiku.hpkg/contents

# Host layout: linux (cross) or haiku_host (native). Sets HG_HOST_PLATFORM,
# HG_PACKAGE_TOOL, HG_SUDO, HG_TARGET_HOST, HG_LIBPATH_VAR (LD_LIBRARY_PATH or
# LIBRARY_PATH) and HG_LOADER_PATH (host build lib dirs + its current value).
HOST_TOOLS=${HG_BAKE_HOST_TOOLS:-$SRCDIR/../scripts/haiku-bake-host-tools}
HOST_ENV=$("$HOST_TOOLS" env --gen "$GEN") || {
	echo "haiku-bake-host-tools env failed for GEN=$GEN" >&2; exit 1; }
eval "$HOST_ENV"
PACKAGE_TOOL=$HG_PACKAGE_TOOL
SUDO=$HG_SUDO
HOST=$HG_TARGET_HOST
if [ "$HG_HOST_PLATFORM" = haiku_host ]; then
	# Native: the target compiler IS the host compiler (configure ran without
	# --build-cross-tools; BuildConfig has HAIKU_CC_arm64 = gcc).
	TCC=gcc TAR=ar TRANLIB=ranlib
else
	export PATH="$CT/bin:$PATH"
	TCC=$HOST-gcc TAR=$HOST-ar TRANLIB=$HOST-ranlib
fi
echo "host platform: $HG_HOST_PLATFORM  target: $HOST  cc: $TCC  package: $PACKAGE_TOOL"

echo "== sanity checks =="
if [ "$HG_HOST_PLATFORM" = haiku_host ]; then
	command -v gcc >/dev/null || { echo "no native gcc on PATH" >&2; exit 1; }
	case "$HOST" in
		aarch64-*-haiku) ;;
		*) echo "native gcc targets $HOST, not aarch64-*-haiku" >&2; exit 1 ;;
	esac
else
	[ -x "$CT/bin/$HOST-gcc" ] || { echo "no arm64 cross gcc at $CT/bin" >&2; exit 1; }
fi
[ -n "$PACKAGE_TOOL" ] || { echo "host 'package' tool not built" >&2; exit 1; }
[ -d "$DEVPKG/develop/headers/posix" ] || {
	echo "haiku_devel staging dir missing: $DEVPKG" >&2
	echo "(a jam image build recreates it; wait for jam to finish and retry)" >&2
	exit 1
}
# ---------------------------------------------------------------------------
# 1. A stable sysroot (cross host only).
#
# The cross-tools' own sysroot ships empty: Haiku's jam passes header and
# library paths explicitly, so nothing populates it. gcc *is* configured to look
# in <sysroot>/boot/system/develop/{headers,lib} (it just prunes the paths when
# they do not exist), so filling those two directories makes the toolchain work
# for ordinary autoconf packages.
#
# The files are COPIED, not symlinked into generated.arm64: jam recreates the
# package staging directories during an image build, and symlinks into them
# vanish mid-compile -- which shows up as bizarre configure results such as
# "checking for sys/mman.h... no".
#
# Natively there is no cross sysroot to fill: the box's gcc already searches the
# installed /boot/system/develop/{headers,lib} (haiku_devel), which is what the
# #1133 spike built and booted with. The sys/mman.h canary below still guards it.
# CAVEAT: natively OpenSSH is therefore built against the BUILDER's installed
# haiku_devel, not this tree's $DEVPKG. The builder AMI's haiku must match the
# revision being baked (both hrev59996 today); a warning below flags a mismatch.
# ---------------------------------------------------------------------------
if [ "$HG_HOST_PLATFORM" != haiku_host ]; then
	echo "== staging sysroot at $SYSROOT =="
	SR=$SYSROOT/boot/system
	$SUDO mkdir -p "$SR/develop/lib"
	$SUDO rsync -aL --delete "$DEVPKG/develop/headers/" "$SR/develop/headers/"
	$SUDO rsync -a --delete --exclude '*.so' "$DEVPKG/develop/lib/" "$SR/develop/lib/"
	# develop/lib's .so entries are symlinks to ../../lib, which only resolve on an
	# installed system; take the real shared libraries from the haiku package.
	for f in "$DEVPKG"/develop/lib/*.so; do
		b=$(basename "$f")
		[ -e "$RTPKG/lib/$b" ] && $SUDO cp -f "$RTPKG/lib/$b" "$SR/develop/lib/$b"
	done
	$SUDO rm -rf "$CT/sysroot"
	$SUDO mkdir -p "$CT/sysroot/boot/system/develop"
	$SUDO ln -sfn "$SR/develop/headers" "$CT/sysroot/boot/system/develop/headers"
	$SUDO ln -sfn "$SR/develop/lib" "$CT/sysroot/boot/system/develop/lib"
else
	echo "== native host: using the installed /boot/system/develop (no cross sysroot) =="
	treeRev=$(sed -n 's/^version[[:space:]]*\([^[:space:]]*\).*/\1/p' "$DEVPKG/../haiku_devel-package-info" 2>/dev/null | head -1 || true)
	boxRev=$(ls /boot/system/packages/ 2>/dev/null | sed -n 's/^haiku_devel-\(.*\)-[a-z0-9_]*\.hpkg$/\1/p' | head -1 || true)
	echo "haiku_devel: tree ${treeRev:-?}, installed ${boxRev:-?}"
	if [ -n "$treeRev" ] && [ -n "$boxRev" ] && [ "$treeRev" != "$boxRev" ]; then
		echo "WARNING: installed haiku_devel ($boxRev) differs from the tree's ($treeRev);" >&2
		echo "  sshd is compiled against the installed headers/libs" >&2
	fi
fi
if [ -n "${BUILD_OPENSSH_CHECK_ONLY:-}" ]; then
	echo "check-only: host layout resolved, sanity checks and sysroot done"
	exit 0
fi

mkdir -p "$OUT"
cd "$OUT"

# ---------------------------------------------------------------------------
# 2. zlib, static.
#
# OpenSSH 10 has no --without-zlib. A zlib hpkg does exist for arm64 (the
# bootstrap one), but linking it statically keeps sshd's only dependencies
# libroot/libnetwork/libbsd, all of which are in the base haiku package -- so
# sshd cannot be broken by a package dependency problem.
# ---------------------------------------------------------------------------
echo "== zlib $ZLIB_VERSION (static) =="
[ -f "zlib-$ZLIB_VERSION.tar.gz" ] || curl -sSLf -o "zlib-$ZLIB_VERSION.tar.gz" \
	"https://github.com/madler/zlib/releases/download/v$ZLIB_VERSION/zlib-$ZLIB_VERSION.tar.gz"
rm -rf "zlib-$ZLIB_VERSION"
tar xf "zlib-$ZLIB_VERSION.tar.gz"
(
	cd "zlib-$ZLIB_VERSION"
	CHOST=$HOST CC=$TCC AR=$TAR RANLIB=$TRANLIB \
		./configure --static --prefix="$OUT/deps" >/dev/null
	make -j"$(nproc)" libz.a >/dev/null
	mkdir -p "$OUT/deps/lib" "$OUT/deps/include"
	cp libz.a "$OUT/deps/lib/"
	cp zlib.h zconf.h "$OUT/deps/include/"
)

# ---------------------------------------------------------------------------
# 3. OpenSSH.
#
# --without-openssl: no OpenSSL is packaged for Haiku/arm64 either, and porting
# it is a much bigger job. The cost is that only Ed25519 keys and the internal
# cipher/KEX set are available -- notably NO RSA and NO ECDSA, for host keys or
# for user keys. See docs/gap-analysis.md.
# ---------------------------------------------------------------------------
echo "== openssh $OSSH_VERSION =="
[ -f "openssh-$OSSH_VERSION.tar.gz" ] || curl -sSLf -o "openssh-$OSSH_VERSION.tar.gz" \
	"https://cdn.openbsd.org/pub/OpenBSD/OpenSSH/portable/openssh-$OSSH_VERSION.tar.gz"
[ -f "openssh-$OSSH_VERSION.patchset" ] || curl -sSLf -o "openssh-$OSSH_VERSION.patchset" \
	"https://raw.githubusercontent.com/haikuports/haikuports/$HAIKUPORTS_REV/net-misc/openssh/patches/openssh-$OSSH_VERSION.patchset"
rm -rf "openssh-$OSSH_VERSION"
tar xf "openssh-$OSSH_VERSION.tar.gz"
cd "openssh-$OSSH_VERSION"
# HaikuPorts' own patchset: Haiku paths (~/config/settings/ssh instead of
# ~/.ssh), a gcc2 build fix, and rename-instead-of-hardlink fixes.
patch -p1 -s < "../openssh-$OSSH_VERSION.patchset"

DEFPATH="/boot/home/config/non-packaged/bin:/boot/home/config/bin"
DEFPATH+=":/boot/system/non-packaged/bin:/boot/system/bin"
DEFPATH+=":/boot/system/apps:/boot/system/preferences"

./configure --host=$HOST --build="$(gcc -dumpmachine)" \
	--prefix=/boot/system \
	--bindir=/boot/system/bin --sbindir=/boot/system/bin \
	--sysconfdir=/boot/system/settings/ssh \
	--libexecdir=/boot/system/lib/openssh \
	--mandir=/boot/system/documentation/man \
	--with-privsep-path=/boot/system/var/empty \
	--with-privsep-user=sshd \
	--with-pid-dir=/boot/system/var \
	--with-default-path="$DEFPATH" \
	--with-zlib="$OUT/deps" \
	--without-openssl --disable-utmpx \
	LIBS="-lnetwork -lbsd"

# Canary: if the sysroot is incomplete, configure silently decides half the
# system headers are missing and the build fails much later in confusing ways.
grep -q '^#define HAVE_SYS_MMAN_H' config.h || {
	echo "sys/mman.h was not found -- the sysroot is incomplete (was jam" >&2
	echo "rebuilding the package staging dirs while this ran?)" >&2
	exit 1
}
# On a DeBeOS builder only (issue 1185): parallelism is capped at 16 (SOP 13.6:
# Haiku arm64 has an ECHILD reaping race under many short-lived children, #262)
# and a failed parallel make is re-run once serially. The oven's openssh step
# failed once with rc 2 and passed unchanged on the stage retry. The serial run
# is a cheap retry of a racy failure, and a real failure is reported again
# with its error last in the log. On the oven's 16-vCPU builder the cap
# changes nothing, so there only the retry is in effect. The first failure
# stays visible: the OPENSSH-MAKE-RETRY line makes the native bake ship its log
# and list the error lines even when the retry passes. The Linux CodeBuild
# cross-build has no such race and keeps plain -j$(nproc).
if [ "$(uname -s)" = Haiku ]; then
	J="$(nproc)"; [ "$J" -le 16 ] || J=16
	make_rc=0
	make -j"$J" || make_rc=$?
	if [ "$make_rc" -ne 0 ]; then
		echo "OPENSSH-MAKE-RETRY: make -j$J failed rc=$make_rc; re-running serially (make -j1)" >&2
		make -j1
	fi
else
	make -j"$(nproc)"
fi

rm -rf "$OUT/pkgroot"
make install-nokeys DESTDIR="$OUT/pkgroot"
cd "$OUT"

# ---------------------------------------------------------------------------
# 4. Wrap it in an hpkg.
#
# Package contents are rooted at /boot/system. settings/ssh is dropped from the
# package: /boot/system/settings is a shine-through (real BFS) directory, and we
# install our own sshd_config there through the image instead.
# ---------------------------------------------------------------------------
echo "== hpkg =="
STAGE=$OUT/pkgstage
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp -a "$OUT/pkgroot/boot/system/." "$STAGE/"
rm -rf "$STAGE/settings"
install -m 755 "$SRCDIR/files/sshd_boot.sh" "$STAGE/bin/sshd_boot.sh"
mkdir -p "$STAGE/data/licenses"
cp "openssh-$OSSH_VERSION/LICENCE" "$STAGE/data/licenses/OpenSSH"
mkdir -p "$STAGE/var/empty"

cat > "$STAGE/.PackageInfo" <<EOF
name			$PKG_NAME
version			$OSSH_VERSION-$PKG_REVISION
architecture		arm64
summary			"Secure Shell client and server (remote login program)"
description		"OpenSSH cross-built for Haiku/arm64 for the AWS Graviton port.
Configured --without-openssl because no OpenSSL package exists for arm64, so
only Ed25519 keys and OpenSSH's internal ciphers are supported. Statically
linked against zlib; the only shared library dependencies are libroot,
libnetwork and libbsd, all part of the base haiku package."
packager		"haiku-graviton port <felipe@localhost>"
# vendor "DeBeOS": this DeBeOS-built package is baked straight into
# system/packages, so it must report the same vendor as the DeBeOS repo -- else
# a later "pkgman install"/refresh that supersedes it would force an "allow
# vendor change" (the gcc/cc1 breakage of issue #39). Set at build time (no
# metadata repack needed for a package we build ourselves).
vendor			"DeBeOS"
licenses {
	"OpenSSH"
}
copyrights {
	"2005-2025 Tatu Ylonen et al."
}
provides {
	$PKG_NAME = $OSSH_VERSION
	cmd:scp = $OSSH_VERSION
	cmd:sftp = $OSSH_VERSION
	cmd:ssh = $OSSH_VERSION
	cmd:ssh_add = $OSSH_VERSION
	cmd:ssh_agent = $OSSH_VERSION
	cmd:ssh_keygen = $OSSH_VERSION
	cmd:ssh_keyscan = $OSSH_VERSION
	cmd:sshd = $OSSH_VERSION
}
requires {
	haiku
}
# Both packages ship the same paths (bin/sshd, bin/ssh, lib/openssh/...), so they
# can never be active together. Naming the conflict turns "pkgman install
# openssh" into a question that names this package, instead of packagefs
# refusing the second activation ("Name in use") after the fact.
conflicts {
	openssh
}
urls {
	"https://www.openssh.com/"
}
EOF

HPKG=$OUT/$PKG_NAME-$OSSH_VERSION-$PKG_REVISION-arm64.hpkg
rm -f "$HPKG"
# The host 'package' tool links the *_build.so from the build's host objects,
# which are not on the default loader search path -- point LD_LIBRARY_PATH
# (Linux) / LIBRARY_PATH (Haiku) at them.
export "$HG_LIBPATH_VAR=$HG_LOADER_PATH"
(cd "$STAGE" && "$PACKAGE_TOOL" create -q "$HPKG")
"$PACKAGE_TOOL" list -i "$HPKG" | head -12
ls -l "$HPKG"

# ---------------------------------------------------------------------------
# 5. Image-level files consumed by UserBuildConfig.
# ---------------------------------------------------------------------------
echo "== image files =="
mkdir -p "$OUT/image"
cp "$SRCDIR/files/sshd_config"     "$OUT/image/sshd_config"
cp "$SRCDIR/files/launch-sshd"     "$OUT/image/launch-sshd"
cp "$SRCDIR/files/services"        "$OUT/image/services"
cp "$SRCDIR/files/authorized_keys" "$OUT/image/authorized_keys"
# The rest of what UserBuildConfig injects (cloud_init_lite launch job, the
# browser remote-desktop session, and its TARGET_SCREEN setup) must be staged
# here too, or the injecting image build fails on the missing source files.
cp "$SRCDIR/files/launch-cloud-init"     "$OUT/image/launch-cloud-init"
cp "$SRCDIR/files/launch-remote-desktop" "$OUT/image/launch-remote-desktop"
cp "$SRCDIR/files/remote-desktop.sh"     "$OUT/image/remote-desktop.sh"
cp "$SRCDIR/files/UserSetupEnvironment"  "$OUT/image/UserSetupEnvironment"
cp "$OUT/pkgroot/boot/system/settings/ssh/ssh_config" "$OUT/image/ssh_config"
ls -l "$OUT/image"

echo
echo "OK. Now install the jam hook and build the image:"
echo "  cp $SRCDIR/UserBuildConfig $GEN/UserBuildConfig"
echo "  cd $GEN && HAIKU_REVISION=hrev59996 jam -q -j\$(nproc) @minimum-mmc"
