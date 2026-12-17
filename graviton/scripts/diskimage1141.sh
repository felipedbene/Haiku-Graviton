#!/bin/sh
#
# diskimage1141.sh -- reads from a BFS volume mounted off a diskimage-registered
# file (issue 1141).
#
# On an arm64 kernel without 74408357d8 (#1069/#1086, "create the physical map
# area"), a single-page transfer between a diskimage volume and the disk under
# its backing file fails with B_BAD_ADDRESS ("nvme_disk: failed to lock memory:
# Bad address" in the syslog): `dd bs=4096` of a file on the volume copies 0
# bytes and `cp` of most hpkgs fails with "Bad address".
#
#   selftest-prep [dir]   build a 64 MiB BFS image in <dir> (default
#                         /boot/home/d1141) holding files whose sizes straddle
#                         page boundaries, and their sums. Then REBOOT.
#   selftest-read [dir]   register that image with diskimage, mount it
#                         read-only and read every file back with dd at
#                         512 B .. 4 MiB and with cp. Exit 0 iff every read
#                         returns the bytes written.
#   selftest [dir]        both in one go, without the reboot.
#
#                         Both runs show the bug. The BFS mount opens its
#                         device O_NOCACHE (DeviceOpener.cpp:44); diskimage
#                         passes that open mode on to the backing file
#                         (FileDevice.cpp:178), and bfs_open() then calls
#                         file_cache_disable() on it (bfs kernel_interface.cpp
#                         :1402-1403), which flushes and drops its cached pages
#                         (file_cache.cpp:1489). Every read of the image then
#                         takes the uncached path to the disk
#                         (file_cache.cpp:1559-1567), even right after prep:
#                         on the 2026-09 kernel `selftest` fails the same 118
#                         reads as prep / reboot / read (graviton/evidence/
#                         1141/). prep / reboot / read is the belt-and-braces
#                         run: it does not depend on that O_NOCACHE path.
#                         (cacherace1279 splits prep and run the same way.)
#
#                         The image is built on a RAM disk (`ramdisk create`)
#                         and then dd'd into the image file, NOT through a
#                         diskimage mount (#1274 item 12): on a kernel without
#                         74408357d8 a write through a diskimage mount panics
#                         at unmount (graviton/evidence/1141/
#                         old-kernel-selftest-kdl.txt) before the read phase
#                         that tests #1141 can run, so the old selftest could
#                         never be seen failing. A RAM disk never goes through
#                         the NVMe LockMemory path, so the build works on
#                         either kernel and only the read phase tests the bug.
#   compare <image> <dir> register <image>, mount the partition holding
#                         system/packages read-only, and check that every file
#                         in its system/packages copies with the same sha256 as
#                         the same file under <dir>/system/packages (e.g. the
#                         same image dd'd to an EBS volume and mounted). Exit 0
#                         iff all match and the two lists are the same.
#                         Its work dir is $D1141_STATE (default /boot/home/d1141).
# Both print "failed to lock memory" lines the kernel logged while they ran.
#
# Exit: 0 PASS, 1 FAIL (a read returned other bytes or failed), 2 the test
# could not run. On every exit, including 2, whatever this run mounted,
# registered or created (mount, diskimage device, RAM disk) is undone (#1274
# item 13). A run killed before that (kill -9, a panic) can leave them behind;
# the next prep releases them first and stops (exit 2) rather than delete the
# image file under a mount or a registered device it could not release. The
# RAM disk's ID is kept in <dir>/ramdisk.id, and a leftover RAM disk is deleted
# only if its BFS volume is still named d1141. One killed between
# `ramdisk create` and mkfs stays: `ramdisk list`, `ramdisk delete <id>`.

BLOCK_SIZES="512 1024 2048 4096 8192 16384 65536 131072 1048576 4194304"

# What this run has set up, undone by cleanup() on every exit.
MOUNTED=""      # mount point
REGISTERED=""   # diskimage raw device
RAMDISK=""      # RAM disk ID

cleanup()
{
	if [ -n "$MOUNTED" ]; then
		unmount "$MOUNTED" 2>/dev/null
		MOUNTED=""
	fi
	if [ -n "$REGISTERED" ]; then
		diskimage unregister "$REGISTERED" >/dev/null 2>&1
		REGISTERED=""
	fi
	if [ -n "$RAMDISK" ]; then
		ramdisk delete "$RAMDISK" >/dev/null 2>&1 \
			&& rm -f "$state/ramdisk.id"
		RAMDISK=""
	fi
}
trap cleanup EXIT

# fail <message>: the test could not run (exit 2); cleanup() runs on exit.
fail()
{
	echo "diskimage1141: $*" >&2
	exit 2
}

do_mount()
{
	mount "$@" || return 1
	eval "MOUNTED=\${$#}"
}

do_unmount()
{
	unmount "$1" || return 1
	MOUNTED=""
}

# register <image>: register it and set DEV to its /dev/disk/virtual/files/<n>
register()
{
	DEV=$(register_image "$1") && [ -n "$DEV" ] || return 1
	REGISTERED="$DEV/raw"
}

unregister()
{
	diskimage unregister "$1" >/dev/null || return 1
	REGISTERED=""
}

# is_mounted <dir>: a volume is mounted on <dir> (it is on another device than
# its parent).
is_mounted()
{
	[ "$(stat -c %d "$1" 2>/dev/null)" != "$(stat -c %d "$1/.." 2>/dev/null)" ]
}

# A run killed before its cleanup (kill -9, a panic) can leave the image of
# <dir> mounted and registered, and its RAM disk. Undo that before the image is
# replaced, and stop (exit 2) if it cannot be undone: deleting the image file
# under a registered device is the harm #1274 item 13 names.
release_leftovers()
{
	# Unmount first: a run killed in build_image leaves the RAM disk mounted
	# on $state/mnt, and deleting a RAM disk under a live mount unpublishes
	# the device beneath it (ram_disk.cpp ioctl_unregister accepts B_BUSY).
	unmount "$state/mnt" 2>/dev/null
	! is_mounted "$state/mnt" \
		|| fail "cannot unmount the leftover $state/mnt; not replacing $1"
	if [ -f "$state/ramdisk.id" ]; then
		id=$(cat "$state/ramdisk.id")
		# BFS keeps the volume name at the start of its superblock (byte 512).
		if dd if="/dev/disk/virtual/ram/$id/raw" bs=512 skip=1 count=1 \
				2>/dev/null | grep -qa d1141; then
			ramdisk delete "$id" >/dev/null \
				|| fail "cannot delete the leftover RAM disk $id"
		fi
		rm -f "$state/ramdisk.id"
	fi
	[ -f "$1" ] || return 0
	if ! out=$(diskimage unregister "$1" 2>&1); then
		case "$out" in
			*"does not refer to a file disk device"*) ;;
			*) fail "cannot unregister the leftover diskimage device of $1:" \
				"$out" ;;
		esac
	fi
}

# build_image <image> <sums>: a 64 MiB BFS image with the test files, built on
# a RAM disk and copied into <image> with dd (see "selftest" above).
build_image()
{
	out=$(ramdisk create -s 64m) || fail "ramdisk create failed: $out"
	raw=$(echo "$out" | grep -o "/dev/disk/virtual/ram/[0-9]*/raw" | head -1)
	[ -n "$raw" ] || fail "no RAM disk device in: $out"
	RAMDISK=$(echo "$raw" | sed 's|.*/ram/\([0-9]*\)/raw|\1|')
	echo "$RAMDISK" > "$state/ramdisk.id"
	mkfs -q -t bfs "$raw" d1141 >/dev/null || fail "mkfs on $raw failed"
	do_mount "$raw" "$state/mnt" || fail "mount $raw failed"
	# sizes around a page, a chunk of pages, a partial tail page, and a
	# file bigger than one file-cache chunk
	for size in 1 511 4095 4096 4097 8191 12289 65535 65537 120495 \
			1048579 5242883; do
		dd if=/dev/urandom of="$state/src/f$size" bs=$size count=1 \
			2>/dev/null
		cp "$state/src/f$size" "$state/mnt/f$size" || fail "cp f$size failed"
	done
	(cd "$state/src" && sha256sum f*) > "$2"
	sync
	do_unmount "$state/mnt" || fail "unmount of the RAM disk failed"
	# count=64: a read at the end of a RAM disk fails with "Invalid Argument"
	# instead of returning 0, so dd must not ask for more than its 64 MiB.
	dd if="$raw" of="$1" bs=1048576 count=64 2>"$state/dd.err" \
		|| fail "dd $raw -> $1 failed: $(cat "$state/dd.err")"
	[ "$(wc -c < "$1")" -eq 67108864 ] || fail "$1 is not 64 MiB"
	ramdisk delete "$RAMDISK" >/dev/null || fail "ramdisk delete $RAMDISK failed"
	RAMDISK=""
	rm -f "$state/ramdisk.id"
}

lock_failures()
{
	count=$(grep -c "failed to lock memory" /var/log/syslog 2>/dev/null)
	echo "${count:-0}"
}

# register_image <image>: print the /dev/disk/virtual/files/<n> directory
register_image()
{
	out=$(diskimage register "$1") || return 1
	echo "$out" | grep -o "/dev/disk/virtual/files/[0-9]*" | head -1
}

# mount_packages <devdir> <mnt>: mount the partition (or raw device) that has
# system/packages, read-only
mount_packages()
{
	for p in "$1"/raw "$1"/[0-9]*; do
		[ -e "$p" ] || continue
		mount -ro "$p" "$2" 2>/dev/null || continue
		if [ -d "$2/system/packages" ]; then
			echo "mounted $p"
			return 0
		fi
		unmount "$2"
	done
	return 1
}

# read_back <file> <sha256>: read <file> with dd at every block size and with
# cp; print one line per mismatch and return the number of mismatches.
# Its counter is its own: it used to share `bad` with the caller's loop, which
# reset the total on every file, so only a bad LAST file failed the selftest.
read_back()
{
	rb_bad=0
	for bs in $BLOCK_SIZES; do
		got=$(dd if="$1" bs=$bs 2>/dev/null | sha256sum | cut -d' ' -f1)
		if [ "$got" != "$2" ]; then
			echo "  MISMATCH dd bs=$bs: $1"
			rb_bad=$((rb_bad + 1))
		fi
	done
	rm -f "$state/cp.tmp"
	if ! cp "$1" "$state/cp.tmp" 2>"$state/cp.err"; then
		echo "  FAIL cp: $1: $(cat "$state/cp.err")"
		rb_bad=$((rb_bad + 1))
	elif [ "$(sha256sum < "$state/cp.tmp" | cut -d' ' -f1)" != "$2" ]; then
		echo "  MISMATCH cp: $1"
		rb_bad=$((rb_bad + 1))
	fi
	rm -f "$state/cp.tmp"
	return $rb_bad
}

case "$1" in
	selftest|selftest-prep|selftest-read)
		state=${2:-/boot/home/d1141}
		mkdir -p "$state/src" "$state/mnt" || exit 2
		image=$state/bfs.image
		if [ "$1" != selftest-read ]; then
			release_leftovers "$image"
			rm -f "$image" "$state/sums"
			build_image "$image" "$state/sums.tmp"
			mv "$state/sums.tmp" "$state/sums" || fail "cannot write $state/sums"
			if [ "$1" = selftest-prep ]; then
				echo "built $image ($(wc -l < "$state/sums") files);" \
					"reboot, then: $0 selftest-read $state"
				exit 0
			fi
		fi
		[ -f "$image" ] && [ -s "$state/sums" ] \
			|| fail "no image in $state; run: $0 selftest-prep $state"
		before=$(lock_failures)
		register "$image" || fail "diskimage register $image failed"
		do_mount -ro "$DEV/raw" "$state/mnt" || fail "mount -ro $DEV/raw failed"
		bad=0
		n=0
		while read sum name; do
			n=$((n + 1))
			read_back "$state/mnt/$name" "$sum" || bad=$((bad + $?))
		done < "$state/sums"
		do_unmount "$state/mnt"
		unregister "$DEV/raw"
		echo "lock-memory failures logged: $(( $(lock_failures) - before ))"
		echo "files: $n, block sizes: $(echo $BLOCK_SIZES | wc -w) + cp," \
			"failed reads: $bad"
		[ $bad -eq 0 ] && echo PASS || echo FAIL
		[ $bad -eq 0 ]
		;;
	compare)
		image=$2; ref=$3
		state=${D1141_STATE:-/boot/home/d1141}
		mkdir -p "$state/mnt" || exit 2
		if [ -d "$ref/system/packages" ]; then
			sh "$0" list "$ref" > "$state/ref.sums" || exit 2
		elif [ -f "$ref" ]; then
			cp "$ref" "$state/ref.sums" || exit 2
		else
			ref=
		fi
		[ -f "$image" ] && [ -n "$ref" ] || {
			echo "usage: $0 compare <image> <dir with system/packages | list>" >&2
			exit 2
		}
		before=$(lock_failures)
		register "$image" || fail "diskimage register $image failed"
		dev=$DEV
		mount_packages "$dev" "$state/mnt" \
			|| fail "no partition with system/packages on $image"
		MOUNTED=$state/mnt
		awk '{print $2}' "$state/ref.sums" > "$state/ref.list"
		(cd "$state/mnt/system/packages" && ls) > "$state/img.list"
		bad=0
		if [ "$(sha256sum < "$state/ref.list")" != \
				"$(sha256sum < "$state/img.list")" ]; then
			echo "  file lists differ"
			bad=1
		fi
		n=0
		while read name; do
			n=$((n + 1))
			f=$state/mnt/system/packages/$name
			[ -f "$f" ] || continue
			want=$(awk -v n="$name" '$2 == n {print $1}' "$state/ref.sums")
			rm -f "$state/cp.tmp"
			if ! cp "$f" "$state/cp.tmp" 2>"$state/cp.err"; then
				echo "  FAIL cp: $name: $(cat "$state/cp.err")"
				bad=$((bad + 1))
				continue
			fi
			got=$(sha256sum < "$state/cp.tmp" | cut -d' ' -f1)
			if [ "$got" != "$want" ]; then
				echo "  MISMATCH: $name (image $got, reference $want)"
				bad=$((bad + 1))
			else
				echo "  ok $got $name"
			fi
		done < "$state/ref.list"
		rm -f "$state/cp.tmp"
		do_unmount "$state/mnt"
		unregister "$dev/raw"
		echo "lock-memory failures logged: $(( $(lock_failures) - before ))"
		echo "files: $n, differ or failed: $bad"
		[ $bad -eq 0 ] && echo PASS || echo FAIL
		[ $bad -eq 0 ]
		;;
	list)
		[ -d "$2/system/packages" ] || exit 2
		(cd "$2/system/packages" && for f in *; do
			[ -f "$f" ] && echo "$(sha256sum < "$f" | cut -d' ' -f1) $f"
		done)
		;;
	*)
		echo "usage: $0 selftest-prep [dir] | selftest-read [dir] |" \
			"selftest [dir] | compare <image> <ref> | list <dir>" >&2
		exit 2
		;;
esac
