# run-arm.sh -- one arm (trunk or fix) of the issue 1275 A/B, run on the box
# from /boot/home/t with readgap1275 and preadbench built there. The mmap
# mode runs last, after the final checkfs.
export HOME=/boot/home; cd /boot/home/t
echo "== box"; uname -v; listimage 1 | grep " bfs"
sha256sum /boot/home/config/non-packaged/add-ons/kernel/boot/bfs 2>/dev/null || echo "no bfs override (trunk bfs from the image)"
echo "== checkfs before"; checkfs -c /boot 2>&1 | grep -iE "could be freed|not allocated|already set"
for mode in 1 3 0; do
	echo "== readgap1275 mode $mode: 20 rounds, 64 MiB, 2 readers"
	./readgap1275 /boot/home/t 20 64 2 $mode 2>/dev/null | tail -1
done
echo "== preadbench (cached 4 KiB pread), 3 runs"
for i in 1 2 3; do ./preadbench /boot/home/t/pb.dat 1000000 4096; done
echo "== readgap1275 mode 0: 5 rounds, 512 MiB gap, 2 readers"
./readgap1275 /boot/home/t 5 512 2 0 2>/dev/null | tail -1
sync
echo "== checkfs after"; checkfs -c /boot 2>&1 | grep -iE "could be freed|not allocated|already set"
echo ARM-DONE
# Last, as it panics the trunk kernel (trunk-mmap-kdl-console.txt).
echo "== readgap1275 mode 2 (mmap): 20 rounds, 64 MiB, 2 readers"
./readgap1275 /boot/home/t 20 64 2 2 2>/dev/null | tail -1
echo MMAP-DONE
