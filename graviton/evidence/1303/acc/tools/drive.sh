#!/bin/bash
# drive.sh <iid> <box> <ARM:K:BF:test,test,...> ... -- #1303 acceptance driver.
export AWS_REGION=us-east-2
IID=$1; BOX=$2; shift 2
A=$KIROCREW_SCRATCH/acc; R=$KIROCREW_SCRATCH/fix1303/graviton/scripts/ssm-run
OUT=$A/out-$BOX; mkdir -p $OUT; SER=$A/serial-$BOX.log
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT/drive.log; }
up() {
	local t0=$(date +%s)
	while :; do
		$R $IID -q -t 60 <<<'echo ok' 2>/dev/null | grep -q '^ok' && { log "$1: up after $(( $(date +%s) - t0 )) s"; return 0; }
		[ $(( $(date +%s) - t0 )) -gt 1500 ] && { log "$1: not up after 1500 s"; return 1; }
		sleep 15
	done
}
D=/boot/home/t1303/d
declare -A T=(
	[pwj]="./pwjournal1303 $D 15 2048 8 8 0 0 1"
	[pwjkdl]="./pwjournal1303 $D 15 2048 8 8 10 0 1"
	[pwjfix]="./pwjournal1303 $D 15 2048 8 8 0 0 1"
	[openunlink]="./rmvnode1303 openunlink $D 1024"
	[mmapshared]="./rmvnode1303 mmapshared $D 1024"
	[mmapprivate]="./rmvnode1303 mmapprivate $D 1024"
	[pressure]="./rmvnode1303 pressure $D 30"
	[closelat]="./rmvnode1303 closelat $D 4096"
	[unmount]="sh unmount1303.sh /boot/home"
	[wt-sem]="./wiredtrunc1282 sem $D 20" [wt-mutex]="./wiredtrunc1282 mutex $D 20" [wt-pwrite]="./wiredtrunc1282 pwrite $D 300"
	[iobusy]="./orphan1282 iobusy $D 300"
	[fcold]="./faulttrunc1287 cold $D 3 256 3072"
	[checkfs]="checkfs -c /boot 2>&1 | tail -n 6"
	[rg0]="./readgap1275 $D 5 256 2 0 1024 2>&1 | tail -n 4" [rg1]="./readgap1275 $D 5 256 2 1 1024 2>&1 | tail -n 4"
	[rg2]="./readgap1275 $D 5 256 2 2 1024 2>&1 | tail -n 4" [rg3]="./readgap1275 $D 5 256 2 3 1024 2>&1 | tail -n 4"
	[rg4]="./readgap1275 $D 5 256 2 4 1024 2>&1 | tail -n 4" [rg5]="./readgap1275 $D 5 256 2 5 1024 2>&1 | tail -n 4"
	[rg6]="./readgap1275 $D 5 256 2 6 1024 2>&1 | tail -n 4" [rg7]="./readgap1275 $D 10 256 2 7 1024 2>&1 | tail -n 4"
	[rg8]="./readgap1275 $D 5 256 2 8 1024 2>&1 | tail -n 4"
	[cacherace]="./cacherace1279 unmapped $D 256 2>&1 | tail -n 4"
	[pw16]="./pwrite1146 $D 30 16 64 256 | tail -n 1" [pw8]="./pwrite1146 $D 5 10 8 8192 | tail -n 1"
	[app8]="NOSYNC=1 sh appdiag1303.sh 8M 256 3"
)
for spec in "$@"; do
	IFS=: read ARM K BF TESTS <<<"$spec"
	log "== arm $ARM (kernel $K, bfs $BF): $TESTS"
	if [ -n "$SKIP_FIRST_REPACK" ]; then
		SKIP_FIRST_REPACK=; up "$ARM (no repack)" || exit 1
	else
		$R $IID -q -t 900 > $OUT/repack-$ARM.log 2>&1 <<<"ARM=$ARM K=$K BF=$BF; $(cat $A/repack.sh)"
		grep -q REPACK-OK $OUT/repack-$ARM.log || { log "repack $ARM failed"; exit 1; }
		aws ec2 reboot-instances --instance-ids $IID; sleep 90; up "$ARM reboot" || exit 1
	fi
	want=$(grep " kernel-$K\$" $KIROCREW_SCRATCH/pkg1303/SHA256SUMS | cut -c1-64)
	have=$($R $IID -q -t 60 <<<'sha256sum /boot/system/kernel_arm64' 2>/dev/null | cut -c1-64)
	[ "$want" = "$have" ] || { log "arm $ARM: kernel is $have, want $want"; exit 1; }
	log "arm $ARM: kernel ${have:0:16} ok"
	n=0
	for t in ${TESTS//,/ }; do
		n=$((n+1)); TOK=$BOX-$ARM-$t-$n
		$R $IID -q -t 120 > $OUT/$TOK.start 2>&1 <<<"TOK=$TOK; CMD='${T[$t]}'; $(cat $A/boxrun.sh)"
		grep -q "started\|already" $OUT/$TOK.start || { log "$TOK: start failed: $(tail -2 $OUT/$TOK.start)"; continue; }
		t0=$(date +%s); LIMIT=1500
		while :; do
			sleep 20
			o=$($R $IID -q -t 60 <<<"cat /boot/home/t1303/out/$TOK.txt" 2>/dev/null)
			if echo "$o" | grep -q '^DONE rc='; then echo "$o" > $OUT/$TOK.txt; break; fi
			if [ $(( $(date +%s) - t0 )) -gt $LIMIT ]; then
				echo "$o" > $OUT/$TOK.txt; log "$TOK: no DONE after $LIMIT s"; break
			fi
		done
		log "$TOK: $(( $(date +%s) - t0 )) s: $(grep -E 'RESULT|PASS|FAIL|DONE|run [0-9] bs' $OUT/$TOK.txt | tr '\n' ' ' | cut -c1-300)"
	done
done
log "ALL ARMS DONE"
