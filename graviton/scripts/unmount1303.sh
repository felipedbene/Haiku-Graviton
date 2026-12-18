#!/bin/sh
#
# unmount1303.sh -- #1303 regression smoke test: dirty files that were NOT
# removed still reach the disk across an unmount, next to a removed one.
# It cannot tell a kernel that discards only removed nodes' pages from one
# that discards on every last put: fs_unmount() syncs first and frees its
# nodes with free_vnode() directly, never through dec_vnode_ref_count(), so
# the pages are clean before any discard could run (review of PR #1304).
# Keep it as an unmount regression check only. Runs on a DeBeOS box as root.
#
# A 1 GiB file-backed BFS volume gets 8 files of 64 MiB written with no sync
# (plus one removed file, to exercise the discard next to them), is unmounted
# at once, remounted, and every file's md5 is compared with the one taken
# before the unmount.
#
# Usage: unmount1303.sh [WORKDIR=/boot/home]
# Output: "PASS unmount ..." or "FAIL unmount ...".

W=${1:-/boot/home}
IMG=$W/unmount1303.img
MNT=/unmount1303
rm -f "$IMG"
dd if=/dev/zero of="$IMG" bs=1048576 count=0 seek=1024 2>/dev/null || {
	echo "FAIL unmount: cannot create $IMG"; exit 1; }
DEV=$(diskimage register "$IMG" | sed -n 's/.*\(\/dev\/[^ ]*\).*/\1/p' | head -1)
[ -n "$DEV" ] || { echo "FAIL unmount: diskimage register gave no device"; exit 1; }
echo "device $DEV"
mkfs -t bfs -q "$DEV" um1303 >/dev/null 2>&1 || mkfs -t bfs "$DEV" um1303 </dev/null
mkdir -p $MNT
mount -t bfs "$DEV" $MNT || { echo "FAIL unmount: mount"; diskimage unregister "$IMG"; exit 1; }

i=0
: > $W/unmount1303.md5
while [ $i -lt 8 ]; do
	dd if=/dev/urandom of=$MNT/keep$i bs=1048576 count=64 2>/dev/null
	echo "keep$i $(md5sum < $MNT/keep$i | cut -d' ' -f1)" >> $W/unmount1303.md5
	i=$((i + 1))
done
dd if=/dev/urandom of=$MNT/gone bs=1048576 count=64 2>/dev/null
rm $MNT/gone
# no sync: the pages are still dirty in the cache
unmount $MNT || { echo "FAIL unmount: unmount"; exit 1; }
mount -t bfs "$DEV" $MNT || { echo "FAIL unmount: remount"; exit 1; }

fail=0
while read name sum; do
	got=$(md5sum < $MNT/$name | cut -d' ' -f1)
	if [ "$got" != "$sum" ]; then
		echo "FAIL unmount: $name md5 $got, want $sum"
		fail=1
	fi
done < $W/unmount1303.md5
[ -e $MNT/gone ] && { echo "FAIL unmount: removed file came back"; fail=1; }
unmount $MNT
checkfs_out=$(checkfs -c "$DEV" 2>&1)
echo "$checkfs_out" | tail -n 5
diskimage unregister "$IMG" >/dev/null 2>&1
rm -f "$IMG" $W/unmount1303.md5
[ $fail -eq 0 ] && echo "PASS unmount 8 x 64 MiB dirty at unmount, all md5 match after remount"
exit $fail
