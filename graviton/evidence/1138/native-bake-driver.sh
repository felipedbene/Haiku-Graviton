#!/bin/bash
# Native bake of f1118aac on a DeBeOS box, reproducing the #1133 spike recipe
# (cross-build.yml at f1118aac) with the spike's shims. Throwaway, for #1138's
# parity run only.
set -euo pipefail
W=/boot/home/nb
cd $W
stamp() { echo "=== $(date -u +%H:%M:%S) $*"; }
feed() { i=0; while [ $i -lt 60 ]; do echo 1; i=$((i+1)); done; echo yes; }
NPROC=16
COMMIT=f1118aacf4a6f8dd808a8a98667e246117bfcb59
export HAIKU_REVISION=hrev59996

if [ ! -f $W/.provisioned ]; then
stamp provision
pkgman refresh || true
for p in git gcc binutils make cmake diffutils patch gawk wget haiku_devel pkgconf nasm perl zlib_devel zstd_devel bison flex tar gzip rsync; do
	feed | pkgman install "$p" > $W/pkg-$p.out 2>&1 || echo "pkgman $p rc $?"
done
for c in nasm perl bison flex rsync wget tar gzip; do command -v $c >/dev/null || { echo "MISSING $c"; exit 1; }; done
# needs #1134: the builder AMI's bison-3.8.2_bootstrap-1 fails under jam (rc 16,
# "Unhandled pheader type 0x6474e553"); install the repo build explicitly.
curl -sSLf -o $W/bison-3.8.2-1-arm64.hpkg https://packages.debene.dev/arm64/packages/bison-3.8.2-1-arm64.hpkg
feed | pkgman install $W/bison-3.8.2-1-arm64.hpkg > $W/pkg-bison-repo.out 2>&1
ls /system/packages | grep -x bison-3.8.2-1-arm64.hpkg
touch $W/.provisioned
fi

stamp pool
mkdir -p $W/pool
while read f u; do
	[ -s $W/pool/$f ] || curl -sSLf -o $W/pool/$f "$u"
done < $W/urls.txt
ls $W/pool | wc -l

if [ ! -d $W/haiku/.git ]; then
stamp clone
git clone --depth 1 -b graviton https://github.com/felipedbene/Haiku-Graviton.git $W/haiku
fi
cd $W/haiku
git fetch --depth 1 origin $COMMIT
git checkout -q $COMMIT
git rev-parse HEAD
export HAIKU_TOP=$W/haiku
export GEN=$HAIKU_TOP/generated.arm64

if ! command -v jam >/dev/null; then
stamp jam
[ -d $W/buildtools ] || git clone --depth 1 -b master https://github.com/felipedbene/buildtools.git $W/buildtools
git -C $W/buildtools rev-parse HEAD
(cd $W/buildtools/jam && make && ./jam0 install)
command -v jam
fi

stamp configure
mkdir -p $GEN; cd $GEN
"$HAIKU_TOP/configure" --use-gcc-pipe -j$NPROC
grep -E "HOST_PLATFORM|HAIKU_CC_arm64" build/BuildConfig | head

stamp stage-local-packages
export HG_POOL_DIR=$W/pool
rc=0; ( cd "$HAIKU_TOP" && ./graviton/scripts/haiku-stage-local-packages "$GEN" "$HG_POOL_DIR" ) || rc=$?
echo "stage rc $rc"; [ $rc -lt 2 ]

stamp pass0
jam -q -j$NPROC -sHAIKU_REVISION=hrev59996 haiku-extract-build-features
stamp pass1
jam -q -j$NPROC -sHAIKU_REVISION=hrev59996 @minimum-mmc

stamp shims
# spike shims: cross-tools names -> native toolchain; host tools under objects/linux; sudo
CT=$GEN/cross-tools-arm64/bin; mkdir -p $CT
for t in gcc g++ cc c++ ar ranlib ld nm strip objcopy objdump as readelf cpp; do
	src=$(command -v $t || true); [ -n "$src" ] && ln -sf "$src" $CT/aarch64-unknown-haiku-$t
done
mkdir -p $GEN/objects/linux
cp -a $GEN/objects/haiku_host/. $GEN/objects/linux/
mkdir -p $W/shim; printf '#!/bin/sh\nexec "$@"\n' > $W/shim/sudo; chmod +x $W/shim/sudo
export PATH=$W/shim:$PATH
LIBDIRS=$(find "$GEN/objects/linux" -name '*_build.so' -type f -exec dirname {} \; | sort -u | tr '\n' ':')
export LIBRARY_PATH="${LIBDIRS}${LIBRARY_PATH:-}"
export LD_LIBRARY_PATH="${LIBDIRS}${LD_LIBRARY_PATH:-}"

stamp openssh
export HG_SSH_DIR=$W/ssh; mkdir -p $HG_SSH_DIR
SYSROOT=$W/sysroot HAIKU_TOP="$HAIKU_TOP" GEN="$GEN" OUT="$HG_SSH_DIR" bash "$HAIKU_TOP/graviton/ssh/build-openssh-arm64.sh"
for f in launch-cloud-init remote-desktop.sh launch-remote-desktop UserSetupEnvironment cargo-config.toml launch-partition-grow partition-grow.sh; do
	cp "$HAIKU_TOP/graviton/ssh/files/$f" "$HG_SSH_DIR/image/$f"
done

stamp revendor
PKG_BIN="$(find "$GEN/objects/linux" -path '*/release/tools/package/package' -type f | head -1)"
test -x "$PKG_BIN"
export HAIKU_BUILD_SYSTEM_DATA_DIRECTORY="$HAIKU_TOP/data/system/data"
EXCL_ARGS=""
LOCAL_LIST="$HAIKU_TOP/build/jam/repositories/HaikuPortsLocal/arm64"
for spec in $(sed -e 's/#.*//' "$LOCAL_LIST" | grep -Ev '^[[:space:]]*(LocalPackageRepository|:|;|$)' | tr -d '[:blank:]' | grep -E '^[A-Za-z0-9_]+-'); do
	name="$(printf '%s\n' "$spec" | sed -E 's/-[0-9].*$//')"
	[ -n "$name" ] && EXCL_ARGS="$EXCL_ARGS --exclude $name"
done
"$HAIKU_TOP/graviton/scripts/haiku-repo-publish" revendor --dir "$GEN/download" --package-tool "$PKG_BIN" $EXCL_ARGS

stamp pass2
cp "$HAIKU_TOP/graviton/ssh/UserBuildConfig" "$GEN/UserBuildConfig"
HG_POOL_DIR="$HG_POOL_DIR" HG_SSH_DIR="$HG_SSH_DIR" jam -q -j$NPROC -sHAIKU_REVISION=hrev59996 -sHAIKU_IMAGE_SIZE=19000 @minimum-mmc
ls -l $GEN/haiku-mmc.image
stamp NATIVE_BAKE_DONE
