#!/bin/sh
#
# fatmkdir1283.sh -- reproducer for issue #1283: mkdir() of a name that already
# exists in a FAT directory panics the kernel with
#   PANIC: put_vnode(<volume>, <id>): not found!   from dosfs_mkdir()
# when the existing entry's vnode is not currently known to the VFS (for
# example on a freshly (re)mounted volume, before anything has looked the
# entry up). The panicking put_vnode() is the "already exists" one in
# dosfs_mkdir() (kernel_interface.cpp:2476; dosfs_mkdir+0x42c in the stock
# canonical fat add-on), not the one after publish_vnode().
#
# Run as root on a DeBeOS box (over SSM or SSH). The panicking cases drop the
# box into KDL, so run one of them per boot. Markers go to /dev/dprintf so the
# serial console (aws ec2 get-console-output) shows which step was running.
#
# usage: fatmkdir1283.sh <case> [fatbits 12|16|32|auto] [size MiB]
#   minimal   mkdir t; remount; mkdir t                      -> PANIC (minimal reproducer)
#   new       mkdir t right after mount (fresh name)         -> ok
#   twice     mkdir t; mkdir t, same mount                   -> ok (EEXIST)
#   lookup    mkdir t; remount; stat t; mkdir t              -> ok (EEXIST)
#   newname   mkdir t; remount; mkdir u                      -> ok
#   file      touch f; remount; mkdir f                      -> PANIC
#   sub       mkdir t t/u; remount; mkdir t/u                -> PANIC
#   evict     mkdir t; no remount: walk /boot/system (about 8.6k entries) with
#             find -ls, then mkdir t. The VFS frees idle vnodes only in a
#             low-resource state (unused_vnodes.h), so this did not drop t's
#             vnode on c9g.large                             -> ok (observed)
#   pressure  mkdir t; no remount: write PRESSURE_MIB (default 6144) MiB to a
#             BFS file, then mkdir t. Also did not drop t's vnode on
#             c9g.large                                      -> ok (observed)
#
# Defaults: mkdos's choice (FAT16 for 16 MiB..2 GiB), 512 MiB. mkdos needs
# < 16 MiB for FAT12 (e.g. 8) and > 260 MiB for FAT32.

set -u
CASE=${1:-minimal}
FATBITS=${2:-auto}
SIZE=${3:-512}
WORK=${WORK:-/boot/home/fat1283}
MNT=/fat1283

m() {
	echo "HUNT1283: $*" > /dev/dprintf 2>/dev/null
	echo "$(date -u +%T) $*"
	sync
}

mkdir -p "$WORK" && cd "$WORK" || exit 1
# A fresh file name per run: diskimage register on a path that is still
# registered hands back the old device, not the new file.
IMG="$WORK/fat-$CASE-$FATBITS-$SIZE-$$.img"
dd if=/dev/zero of="$IMG" bs=1048576 count="$SIZE" 2>/dev/null
raw=$(diskimage register "$IMG" 2>&1 | grep -o '/dev/[^ "]*' | head -1)
[ -n "$raw" ] || { echo "diskimage register failed"; exit 1; }
opts=""
[ "$FATBITS" = auto ] || opts="fat $FATBITS"
if [ -n "$opts" ]; then
	mkfs -t fat -q -o "$opts" "$raw" fat1283 >/dev/null 2>&1
else
	mkfs -t fat -q "$raw" fat1283 >/dev/null 2>&1
fi || { echo "mkfs failed (mkdos: FAT12 needs < 16 MiB, FAT32 > 260 MiB)"; diskimage unregister "$raw" >/dev/null 2>&1; rm -f "$IMG"; exit 1; }
FSTYPE=$(dd if="$IMG" bs=512 count=1 2>/dev/null | grep -a -o 'FAT1[26]   \|FAT32   ' | head -1)
mkdir -p "$MNT"

domount() {
	mount -t fat "$raw" "$MNT" || { echo "mount failed"; cleanup; exit 1; }
}

# Tracker and other watchers can hold the volume busy for a moment after a
# mount, so retry the unmount.
doremount() {
	i=0
	while [ $i -lt 20 ]; do
		i=$((i + 1))
		unmount "$MNT" 2>/dev/null && break
		sleep 1
	done
	domount
}

cleanup() {
	i=0
	while [ $i -lt 20 ]; do
		i=$((i + 1))
		unmount "$MNT" 2>/dev/null && break
		sleep 1
	done
	diskimage unregister "$raw" >/dev/null 2>&1
	rm -f "$IMG"
}

domount
m "case=$CASE fat=$FATBITS ($FSTYPE) size=${SIZE}MiB raw=$raw"

expect_exists() {
	# $1 = path; mkdir must fail with EEXIST, and must not panic
	m "case=$CASE mkdir $1 (exists)"
	if mkdir "$1" 2>/dev/null; then
		echo "RESULT case=$CASE: UNEXPECTED mkdir $1 succeeded"
	else
		echo "RESULT case=$CASE: ok (mkdir $1 -> EEXIST, no panic)"
	fi
}

case "$CASE" in
minimal)
	mkdir "$MNT/t"
	doremount
	expect_exists "$MNT/t"
	;;
new)
	m "case=$CASE mkdir $MNT/t (new)"
	mkdir "$MNT/t" && echo "RESULT case=$CASE: ok (mkdir new dir)"
	;;
twice)
	mkdir "$MNT/t"
	expect_exists "$MNT/t"
	;;
lookup)
	mkdir "$MNT/t"
	doremount
	stat "$MNT/t" >/dev/null
	expect_exists "$MNT/t"
	;;
newname)
	mkdir "$MNT/t"
	doremount
	m "case=$CASE mkdir $MNT/u (new)"
	mkdir "$MNT/u" && echo "RESULT case=$CASE: ok (mkdir new name after remount)"
	;;
file)
	touch "$MNT/f"
	doremount
	expect_exists "$MNT/f"
	;;
sub)
	mkdir "$MNT/t" "$MNT/t/u"
	doremount
	expect_exists "$MNT/t/u"
	;;
evict)
	mkdir "$MNT/t"
	n=$(find /boot/system -ls 2>/dev/null | wc -l)
	m "case=$CASE walked $n entries of /boot/system"
	expect_exists "$MNT/t"
	;;
pressure)
	mkdir "$MNT/t"
	dd if=/dev/zero of="$WORK/pressure.bin" bs=1048576 count="${PRESSURE_MIB:-6144}" 2>/dev/null
	rm -f "$WORK/pressure.bin"
	m "case=$CASE wrote ${PRESSURE_MIB:-6144} MiB to BFS"
	expect_exists "$MNT/t"
	;;
*)
	echo "unknown case $CASE"
	;;
esac

cleanup
m "case=$CASE done"
