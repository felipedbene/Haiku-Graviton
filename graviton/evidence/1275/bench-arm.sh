# bench-arm.sh -- cached pread cost and the 512 MiB gap run, one arm.
export HOME=/boot/home; cd /boot/home/t
listimage 1 | grep " bfs"
echo "== preadbench (cached 4 KiB pread), 5 runs"
for i in 1 2 3 4 5; do ./preadbench /boot/home/t/pb.dat 1000000 4096; done
echo "== readgap1275 mode 0: 5 rounds, 512 MiB gap, 2 readers"
./readgap1275 /boot/home/t 5 512 2 0 2>/dev/null | tail -1
echo BENCH-DONE
