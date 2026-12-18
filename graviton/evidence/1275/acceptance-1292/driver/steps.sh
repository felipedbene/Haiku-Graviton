# steps.sh -- the acceptance steps for PR #1292, run one per ssm-run call from drive.sh.
# Each step is "name|command"; REBOOT is handled by the driver.
D=/boot/home/t1275
RG="./readgap1275 $D"
F='2>&1 | grep -v "^LEAK at\|^BAD WORD" | tail -n 4'
step_list() {
	case $1 in
	full) cat <<S
checkfs-before|checkfs -c /boot 2>&1 | grep -E "nodes checked|blocks|runs"
rg0-gap|$RG 5 256 2 0 1024 $F
rg1-extend|$RG 5 256 2 1 1024 $F
rg2-mmap|$RG 5 256 2 2 1024 $F
rg3-ftrunc|$RG 5 256 2 3 1024 $F
rg4-regrow|$RG 5 256 2 4 1024 $F
rg5-mmap-ftrunc|$RG 5 256 2 5 1024 $F
rg6-pwrite-map|$RG 5 256 2 6 1024 $F
rg7-signal|$RG 10 256 2 7 1024 $F
rg8-mmap-extend|$RG 5 256 2 8 1024 $F
cacherace-unmapped|./cacherace1279 unmapped $D 256 2>&1 | tail -n 4
pwrite1146-16x|{ time ./pwrite1146 $D 30 16 64 256 | tail -n 1; } 2>&1
pwrite1146-10x8MiB|{ time ./pwrite1146 $D 5 10 8 8192 | tail -n 1; } 2>&1
append-1MiB|for k in 1 2 3; do rm -f $D/app.dat; dd if=/dev/zero of=$D/app.dat bs=1M count=2048 2>&1 | tail -n 1; done; rm -f $D/app.dat
append-8MiB|for k in 1 2 3; do rm -f $D/app.dat; dd if=/dev/zero of=$D/app.dat bs=8M count=256 2>&1 | tail -n 1; done; rm -f $D/app.dat
append-4KiB|for k in 1 2 3; do rm -f $D/app.dat; dd if=/dev/zero of=$D/app.dat bs=4k count=131072 2>&1 | tail -n 1; done; rm -f $D/app.dat
preadbench-alone|for k in 1 2 3; do ./preadbench1275 $D/pb.dat 1000000 4096 2>&1 | tail -n 1; done; rm -f $D/pb.dat
preadbench-append|for k in 1 2 3; do ./preadbench1275 $D/pb.dat 1000000 4096 append 2>&1 | tail -n 1; done; rm -f $D/pb.dat
abortgrow-run|rm -f $D/abort-*.dat; ./abortgrow1275 run $D 64 2>&1 | tail -n 6; echo rc=\${PIPESTATUS[0]}
REBOOT|
abortgrow-check|./abortgrow1275 check $D 64 2>&1 | tail -n 4; echo rc=\${PIPESTATUS[0]}
checkfs-after|checkfs -c /boot 2>&1 | grep -E "nodes checked|blocks|runs"
S
	;;
	double) cat <<S
checkfs-before|checkfs -c /boot 2>&1 | grep -E "nodes checked|blocks|runs"
rg7-signal|$RG 10 256 2 7 1024 $F
abortgrow-run|rm -f $D/abort-*.dat; ./abortgrow1275 run $D 64 2>&1 | tail -n 6; echo rc=\${PIPESTATUS[0]}
REBOOT|
abortgrow-check|./abortgrow1275 check $D 64 2>&1 | tail -n 4; echo rc=\${PIPESTATUS[0]}
checkfs-after|checkfs -c /boot 2>&1 | grep -E "nodes checked|blocks|runs"
S
	;;
	mut) cat <<S
rg0-gap|$RG 3 256 2 0 1024 $F
rg1-extend|$RG 3 256 2 1 1024 $F
rg2-mmap|$RG 3 256 2 2 1024 $F
rg3-ftrunc|$RG 3 256 2 3 1024 $F
rg4-regrow|$RG 3 256 2 4 1024 $F
rg5-mmap-ftrunc|$RG 3 256 2 5 1024 $F
rg6-pwrite-map|$RG 3 256 2 6 1024 $F
rg7-signal|$RG 5 256 2 7 1024 $F
rg8-mmap-extend|$RG 3 256 2 8 1024 $F
S
	;;
	evict) cat <<S
rg8-evict-p2048|$RG 5 256 2 8 2048 0 1 $F
S
	;;
	app) cat <<S
checkfs-before|checkfs -c /boot 2>&1 | grep -E "nodes checked|blocks|runs"
append-8MiB|for k in 1 2 3; do rm -f $D/app.dat; dd if=/dev/zero of=$D/app.dat bs=8M count=256 2>&1 | tail -n 1; done; rm -f $D/app.dat
checkfs-after|checkfs -c /boot 2>&1 | grep -E "nodes checked|blocks|runs"
S
	;;
	diagT|diagF) cat <<S
app8-1|sh appdiag.sh 8M 256 1
app8-2|sh appdiag.sh 8M 256 1
app8-3|sh appdiag.sh 8M 256 1
app8-4|sh appdiag.sh 8M 256 1
pb-paced|for k in 1 2 3; do ./preadbench1275 $D/pb.dat 1000000 4096 append 20000 2>&1 | tail -n 1; done; rm -f $D/pb.dat
S
		[ $1 = diagT ] && cat <<S
app60k-1|sh appdiag.sh 61440 34953 1
app60k-2|sh appdiag.sh 61440 34953 1
app60k-3|sh appdiag.sh 61440 34953 1
S
	;;
	pre) step_list full | sed '/^append-8MiB/,$d'; cat <<S
app8-1|sh appdiag.sh 8M 256 1
app8-2|sh appdiag.sh 8M 256 1
app8-3|sh appdiag.sh 8M 256 1
S
	;;
	ns) cat <<S
app8-nosync-a|NOSYNC=1 sh appdiag.sh 8M 256 3
app8-nosync-b|NOSYNC=1 sh appdiag.sh 8M 256 3
S
	;;
	pre2) step_list full | sed '/^append-8MiB/,$d'; cat <<S
app8-nosync|NOSYNC=1 sh appdiag.sh 8M 256 3
S
	;;
	pre3) step_list full | sed '/^append-1MiB/,$d'; cat <<S
app1-nosync|NOSYNC=1 sh appdiag.sh 1M 2048 3
app8-nosync|NOSYNC=1 sh appdiag.sh 8M 256 3
S
	;;
	esac
}
