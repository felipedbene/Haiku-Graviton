#!/bin/sh
#
# fatmkdir1283.sh -- reproducer and regression test for issue #1283: mkdir()
# of a name that already exists in a FAT directory panicked the kernel with
#   PANIC: put_vnode(<volume>, <id>): not found!   from dosfs_mkdir()
# when the existing entry's vnode was not currently known to the VFS (for
# example on a freshly (re)mounted volume, before anything had looked the
# entry up). The panicking put_vnode() was the "already exists" one in
# dosfs_mkdir() (dosfs_mkdir+0x42c in the stock hrev59996 fat add-on). Fixed
# by porting haiku/haiku 2093b94ac02f: mkdir now returns B_FILE_EXISTS
# (EEXIST) without building a node.
#
# Run as root on a DeBeOS box (over SSM or SSH). Markers go to /dev/dprintf
# so the serial console (aws ec2 get-console-output) shows which step was
# running.
#
# usage: fatmkdir1283.sh <case> [fatbits 12|16|32|auto] [size MiB]
#        fatmkdir1283.sh all          the cases below up to "file", on
#                                     FAT12 8 MiB, FAT16 512 MiB, FAT32 512 MiB
#        fatmkdir1283.sh check        only report a panic left by an earlier run
#
#   new       mkdir t right after mount (fresh name)         -> ok
#   twice     mkdir t; mkdir t, same mount                   -> EEXIST
#   lookup    mkdir t; remount; stat t; mkdir t              -> EEXIST
#   newname   mkdir t; remount; mkdir u                      -> ok
#   minimal   mkdir t; remount; mkdir t                      -> EEXIST (trunk: PANIC)
#   sub       mkdir t t/u; remount; mkdir t/u                -> EEXIST (trunk: PANIC)
#   file      touch f; remount; mkdir f                      -> EEXIST (trunk: PANIC)
#   evict     mkdir t; walk /boot/system with find -ls; mkdir t   -> EEXIST
#   pressure  mkdir t; write PRESSURE_MIB (default 6144) MiB to BFS; mkdir t
#                                                            -> EEXIST
# evict and pressure are not part of "all": neither dropped t's vnode on
# c9g.large (the VFS frees idle vnodes only in a low-resource state).
#
# After each case the volume is unmounted and checked: remount and check the
# case's name is listed exactly once, checkfs -c (FAT has no checker, so "does
# not support" or a busy device count as skipped) and, when dosfstools is
# installed, fsck.fat -n. With bits 12/16/32 the BPB type must match.
# KEEP_IMG=1 keeps the images in $WORK/kept/ so they can be copied off and
# checked with fsck.fat -n on a Linux box.
#
# Panic detection: before each case a RUNNING line is written to $WORK/state
# and synced. A panic drops the box into KDL, so the line survives the reboot
# and the next invocation (any case, or "check") reports it and exits 2.
#
# Exit status: 0 every case as expected; 1 a wrong result, a failed integrity
# check or a setup error; 2 an earlier run panicked.
#
# Defaults: mkdos's choice (FAT16 for 16 MiB..2 GiB), 512 MiB. mkdos needs
# < 16 MiB for FAT12 (e.g. 8) and > 260 MiB for FAT32.

set -u
CASE=${1:-minimal}
FATBITS=${2:-auto}
SIZE=${3:-512}
WORK=${WORK:-/boot/home/fat1283}
MNT=/fat1283
STATE="$WORK/state"
FAILED=0

m() {
	echo "HUNT1283: $*" > /dev/dprintf 2>/dev/null
	echo "$(date -u +%T) $*"
	sync
}

fail() {
	echo "RESULT $*: FAIL"
	m "FAIL $*"
	FAILED=1
}

mkdir -p "$WORK" || exit 1

# A RUNNING line left in the state file means a case never reached its end:
# the box panicked (or was rebooted) in it.
if [ -s "$STATE" ] && grep -q '^RUNNING ' "$STATE"; then
	sed -n 's/^RUNNING /RESULT PANIC (an earlier run did not finish): /p' "$STATE"
	m "earlier run did not finish: $(grep '^RUNNING ' "$STATE")"
	mv "$STATE" "$STATE.panicked.$$"
	exit 2
fi
if [ "$CASE" = check ]; then
	echo "RESULT check: no unfinished run"
	exit 0
fi

# Unregister and delete images left by a run that panicked. "diskimage
# register" on a path that is still registered hands back the old device.
# Unregister by file path: "diskimage list" pads the path to 35 columns with
# no separator (src/bin/diskimage.cpp:64), so it cannot be split reliably.
# After a reboot the devices are usually gone and only the files remain.
# KEEP_IMG images live in $WORK/kept/ and are not touched here.
for f in "$WORK"/fat-*.img; do
	[ -e "$f" ] || continue
	diskimage unregister "$f" >/dev/null 2>&1
	rm -f "$f"
done

is_mounted() {
	df "$MNT" 2>/dev/null | grep -q "File System: fat"
}

# Tracker and other watchers can hold the volume busy for a moment after a
# mount, so retry the unmount and verify it took.
dounmount() {
	i=0
	while [ $i -lt 30 ]; do
		i=$((i + 1))
		unmount "$MNT" 2>/dev/null
		is_mounted || return 0
		sleep 1
	done
	echo "unmount $MNT still busy after 30 s"
	return 1
}

domount() {
	mount -t fat "$raw" "$MNT" && is_mounted
}

remount() {
	dounmount || { fail "$label (unmount)"; return 1; }
	domount || { fail "$label (remount)"; return 1; }
}

# Check the volume after the case, with the image unmounted.
# 1. Remount and check that the case's name appears exactly once in its
#    directory (ls -a), then unmount again. This is the check that does
#    something on the box: a broken exists path could add a duplicate entry.
# 2. checkfs -c. FAT has no checker (kernel_interface.cpp:4035), so "does not
#    support" is reported as skipped. checkfs calls PrepareModifications()
#    first (src/bin/checkfs.cpp:100-105), which can report busy right after
#    an unmount; that is reported as skipped too, never as a FAIL.
# 3. fsck.fat -n when dosfstools is installed (it is not on the stock image).
integrity() {
	if domount; then
		n=$(ls -a "$MNT/$cdir" 2>/dev/null | grep -cxF "$cname")
		if [ "$n" -eq 1 ]; then
			echo "INTEGRITY $label remount: $cdir/$cname listed exactly once"
		else
			ls -a "$MNT/$cdir"
			fail "$label remount ($cdir/$cname listed $n times, want 1)"
		fi
		dounmount || { fail "$label (integrity unmount)"; return; }
	else
		fail "$label (integrity remount)"
		return
	fi
	out=$(checkfs -c "$raw" 2>&1)
	rc=$?
	case "$out" in
	*"does not support"*)
		echo "INTEGRITY $label checkfs: skipped (fat has no checker)" ;;
	*[Bb]usy*)
		echo "INTEGRITY $label checkfs: skipped (device busy: $out)" ;;
	*)
		if [ $rc -eq 0 ]; then
			echo "INTEGRITY $label checkfs: clean"
		else
			echo "$out"
			fail "$label checkfs (rc=$rc)"
		fi ;;
	esac
	if command -v fsck.fat >/dev/null 2>&1; then
		if out=$(fsck.fat -n "$IMG" 2>&1); then
			echo "INTEGRITY $label fsck.fat -n: clean"
		else
			echo "$out"
			fail "$label fsck.fat -n"
		fi
	else
		echo "INTEGRITY $label fsck.fat -n: not on this box (KEEP_IMG=1, check on Linux)"
	fi
}

# mkdir must fail with EEXIST, and must not panic.
expect_exists() {
	m "case=$label mkdir $1 (exists)"
	if err=$(mkdir "$1" 2>&1); then
		fail "$label (mkdir $1 succeeded)"
	else
		case "$err" in
		*"exists"*) echo "RESULT $label: ok (mkdir $1 -> EEXIST, no panic)" ;;
		*) fail "$label (mkdir $1: $err; want EEXIST)" ;;
		esac
	fi
}

expect_new() {
	m "case=$label mkdir $1 (new)"
	if err=$(mkdir "$1" 2>&1) && [ -d "$1" ]; then
		echo "RESULT $label: ok (mkdir $1 created)"
	else
		fail "$label (mkdir $1: $err)"
	fi
}

# run_case <case> <fatbits> <size MiB>
run_case() {
	c=$1; bits=$2; size=$3
	label="$c/fat$bits/${size}MiB"
	cdir=.; cname=t
	# A fresh file name per run, never a path that is still registered.
	IMG="$WORK/fat-$c-$bits-$size-$$.img"
	rm -f "$IMG"
	dd if=/dev/zero of="$IMG" bs=1048576 count="$size" 2>/dev/null
	raw=$(diskimage register "$IMG" 2>&1 | grep -o '/dev/[^ "]*' | head -1)
	if [ -z "$raw" ]; then
		fail "$label (diskimage register)"; rm -f "$IMG"; return
	fi
	# Verify the device really is backed by the new image.
	if ! diskimage list 2>/dev/null | grep -F "$IMG" | grep -qF "$raw"; then
		fail "$label (diskimage gave $raw, not backed by $IMG)"
		diskimage unregister "$IMG" >/dev/null 2>&1; rm -f "$IMG"; return
	fi
	if [ "$bits" = auto ]; then
		mkfs -t fat -q "$raw" fat1283 >/dev/null 2>&1
	else
		mkfs -t fat -q -o "fat $bits" "$raw" fat1283 >/dev/null 2>&1
	fi || {
		fail "$label (mkfs; mkdos: FAT12 needs < 16 MiB, FAT32 > 260 MiB)"
		diskimage unregister "$raw" >/dev/null 2>&1; rm -f "$IMG"; return
	}
	fstype=$(dd if="$IMG" bs=512 count=1 2>/dev/null | grep -a -o 'FAT1[26]   \|FAT32   ' | head -1)
	fstype=$(echo $fstype)
	if [ "$bits" != auto ] && [ "$fstype" != "FAT$bits" ]; then
		fail "$label (mkfs made '$fstype', want FAT$bits)"
		diskimage unregister "$raw" >/dev/null 2>&1; rm -f "$IMG"; return
	fi
	mkdir -p "$MNT"
	if is_mounted && ! dounmount; then
		fail "$label ($MNT already mounted)"
		diskimage unregister "$raw" >/dev/null 2>&1; rm -f "$IMG"; return
	fi
	if ! domount; then
		fail "$label (mount)"
		diskimage unregister "$raw" >/dev/null 2>&1; rm -f "$IMG"; return
	fi
	m "case=$label ($fstype) raw=$raw"
	echo "RUNNING $label raw=$raw" > "$STATE"
	sync

	case "$c" in
	new)
		cdir=.; cname=t
		expect_new "$MNT/t" ;;
	twice)
		cdir=.; cname=t
		mkdir "$MNT/t"
		expect_exists "$MNT/t" ;;
	lookup)
		cdir=.; cname=t
		mkdir "$MNT/t"
		remount && stat "$MNT/t" >/dev/null && expect_exists "$MNT/t" ;;
	newname)
		cdir=.; cname=u
		mkdir "$MNT/t"
		remount && expect_new "$MNT/u" ;;
	minimal)
		cdir=.; cname=t
		mkdir "$MNT/t"
		remount && expect_exists "$MNT/t" ;;
	sub)
		cdir=t; cname=u
		mkdir "$MNT/t" "$MNT/t/u"
		remount && expect_exists "$MNT/t/u" ;;
	file)
		cdir=.; cname=f
		touch "$MNT/f"
		remount && expect_exists "$MNT/f" ;;
	evict)
		cdir=.; cname=t
		mkdir "$MNT/t"
		n=$(find /boot/system -ls 2>/dev/null | wc -l)
		m "case=$label walked $n entries of /boot/system"
		expect_exists "$MNT/t" ;;
	pressure)
		cdir=.; cname=t
		mkdir "$MNT/t"
		dd if=/dev/zero of="$WORK/pressure.bin" bs=1048576 count="${PRESSURE_MIB:-6144}" 2>/dev/null
		rm -f "$WORK/pressure.bin"
		m "case=$label wrote ${PRESSURE_MIB:-6144} MiB to BFS"
		expect_exists "$MNT/t" ;;
	*)
		fail "$label (unknown case)" ;;
	esac

	# The case returned, so it did not panic. Unmount, check, clean up; the
	# RUNNING marker stays until all of that is done, so a panic in those
	# steps is reported too.
	if dounmount; then
		integrity
	else
		fail "$label (final unmount)"
	fi
	diskimage unregister "$raw" >/dev/null 2>&1
	if [ "${KEEP_IMG:-0}" = 1 ]; then
		mkdir -p "$WORK/kept"
		mv "$IMG" "$WORK/kept/" && echo "KEPT $WORK/kept/${IMG##*/}"
	else
		rm -f "$IMG"
	fi
	rm -f "$STATE"
	sync
	m "case=$label done"
}

if [ "$CASE" = all ]; then
	# mkdos: FAT12 needs < 16 MiB, FAT32 > 260 MiB.
	for geom in "12 8" "16 512" "32 512"; do
		set -- $geom
		for c in new twice lookup newname minimal sub file; do
			run_case "$c" "$1" "$2"
		done
	done
else
	run_case "$CASE" "$FATBITS" "$SIZE"
fi

if [ $FAILED -eq 0 ]; then
	echo "SUMMARY: PASS"
	exit 0
fi
echo "SUMMARY: FAIL"
exit 1
