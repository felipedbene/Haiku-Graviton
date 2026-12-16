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
#   selftest [dir]        self-contained: make a 64 MiB BFS image in <dir>
#                         (default /boot/home/d1141), write files whose sizes
#                         straddle page boundaries, unmount and unregister, then
#                         register it again, mount it read-only and read every
#                         file back with dd at 512 B .. 4 MiB and with cp.
#                         Exit 0 iff every read returns the bytes written.
#   compare <image> <dir> register <image>, mount the partition holding
#                         system/packages read-only, and check that every file
#                         in its system/packages copies with the same sha256 as
#                         the same file under <dir>/system/packages (e.g. the
#                         same image dd'd to an EBS volume and mounted). Exit 0
#                         iff all match and the two lists are the same.
# Both print "failed to lock memory" lines the kernel logged while they ran.

BLOCK_SIZES="512 1024 2048 4096 8192 16384 65536 131072 1048576 4194304"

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
# cp; print one line per mismatch and return the number of mismatches
read_back()
{
	bad=0
	for bs in $BLOCK_SIZES; do
		got=$(dd if="$1" bs=$bs 2>/dev/null | sha256sum | cut -d' ' -f1)
		if [ "$got" != "$2" ]; then
			echo "  MISMATCH dd bs=$bs: $1"
			bad=$((bad + 1))
		fi
	done
	rm -f "$state/cp.tmp"
	if ! cp "$1" "$state/cp.tmp" 2>"$state/cp.err"; then
		echo "  FAIL cp: $1: $(cat "$state/cp.err")"
		bad=$((bad + 1))
	elif [ "$(sha256sum < "$state/cp.tmp" | cut -d' ' -f1)" != "$2" ]; then
		echo "  MISMATCH cp: $1"
		bad=$((bad + 1))
	fi
	rm -f "$state/cp.tmp"
	return $bad
}

case "$1" in
	selftest)
		state=${2:-/boot/home/d1141}
		mkdir -p "$state/src" "$state/mnt" || exit 2
		before=$(lock_failures)
		image=$state/bfs.image
		rm -f "$image"
		dd if=/dev/zero of="$image" bs=1048576 count=64 2>/dev/null || exit 2
		dev=$(register_image "$image") || exit 2
		mkfs -q -t bfs "$dev/raw" d1141 >/dev/null || exit 2
		mount "$dev/raw" "$state/mnt" || exit 2
		# sizes around a page, a chunk of pages, a partial tail page, and a
		# file bigger than one file-cache chunk
		for size in 1 511 4095 4096 4097 8191 12289 65535 65537 120495 \
				1048579 5242883; do
			dd if=/dev/urandom of="$state/src/f$size" bs=$size count=1 \
				2>/dev/null
			cp "$state/src/f$size" "$state/mnt/f$size" || exit 2
		done
		(cd "$state/src" && sha256sum f*) > "$state/sums"
		sync
		unmount "$state/mnt" || exit 2
		diskimage unregister "$dev/raw" >/dev/null || exit 2

		dev=$(register_image "$image") || exit 2
		mount -ro "$dev/raw" "$state/mnt" || exit 2
		bad=0
		n=0
		while read sum name; do
			n=$((n + 1))
			read_back "$state/mnt/$name" "$sum" || bad=$((bad + $?))
		done < "$state/sums"
		unmount "$state/mnt"
		diskimage unregister "$dev/raw" >/dev/null
		echo "lock-memory failures logged: $(( $(lock_failures) - before ))"
		echo "files: $n, block sizes: $(echo $BLOCK_SIZES | wc -w) + cp," \
			"failed reads: $bad"
		[ $bad -eq 0 ] && echo PASS || echo FAIL
		[ $bad -eq 0 ]
		;;
	compare)
		image=$2; ref=$3
		state=/boot/home/d1141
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
		dev=$(register_image "$image") || exit 2
		mount_packages "$dev" "$state/mnt" || {
			diskimage unregister "$dev/raw"
			echo "no partition with system/packages on $image" >&2
			exit 2
		}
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
		unmount "$state/mnt"
		diskimage unregister "$dev/raw" >/dev/null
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
		echo "usage: $0 selftest [dir] | compare <image> <ref> | list <dir>" >&2
		exit 2
		;;
esac
