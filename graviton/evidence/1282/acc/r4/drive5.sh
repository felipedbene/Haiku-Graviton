#!/bin/bash
# drive4.sh <iid> <boxtag> <ARM:test,test,...> ... -- the #1282/#1287 acceptance driver.
# Per arm: repack the kernel, reboot, check the kernel's sha256, then run each test
# once (box runtest.sh, under wdog1282). A panic or a watchdog KDL entry is caught
# on the serial console (seriald.py, always connected): the driver takes the
# stacks ("bt <thread>" for each thread the watchdog named, else "bt"), reboots
# from KDL, and collects what the test wrote.
export AWS_REGION=us-east-2
IID=$1; BOX=$2; shift 2
S=$KIROCREW_SCRATCH; R=$S/w1282/graviton/scripts/ssm-run; B=$S/box1282
OUT=$B/out-$BOX; mkdir -p $OUT; SER=$OUT/serial.log; CMD=$OUT/serial.cmd
touch $SER
log() { echo "$(date -u +%H:%M:%S) $*" | tee -a $OUT/drive.log; }
size() { stat -c %s $SER; }
since() { tail -c +$(( $1 + 1 )) $SER; }
send() { printf '%s\n' "$@" > $CMD.tmp; mv $CMD.tmp $CMD; }
if ! pgrep -f "seriald.py $IID" > /dev/null; then
	nohup python3 $S/tools/seriald.py $IID $SER $CMD > $OUT/seriald.err 2>&1 &
	sleep 15
fi

# kdl <offset> <label>: the box is in KDL since <offset>. Take the stacks, reboot.
kdl() {
	local off=$1 label=$2 tids
	sleep 3
	tids=$(since $off | grep -o '1282 watchdog [^:]*: no output[^$]*threads[ 0-9]*' | head -1 | sed 's/.*threads//')
	if [ -n "$tids" ]; then
		log "$label: watchdog KDL, threads$tids"
	else
		log "$label: panic KDL"; send "bt"; sleep 8
	fi
	# the test's own threads and what they wait on, from the KDL thread list
	local o2=$(size); send "threads"; sleep 25
	local listed=$(since $o2 | grep -E 'wiredtrunc1282|orphan1282|anonsan1282|faulttrunc1287' | grep -v 'send:')
	[ -z "$tids" ] && tids=$(echo "$listed" | awk '{print $2}' | grep -E '^[0-9]+$' | head -8 | tr '\n' ' ')
	if [ -n "$tids" ]; then
		local c=(); for t in $tids; do c+=("bt $t"); done
		log "$label: test threads $tids"; send "${c[@]}"
		sleep $(( 6 + 3 * $(echo $tids | wc -w) ))
	fi
	# the page a truncate waits on in _FreePageRange() ("other <page>")
	local objs=$(echo "$listed" | awk '$4 == "other" {print $5}' | sort -u | head -3)
	if [ -n "$objs" ]; then
		local c=(); for p in $objs; do c+=("page $p"); done
		log "$label: waited-on objects $(echo $objs)"; send "${c[@]}"; sleep 10
	fi
	echo "$label $off $(size)" >> $OUT/kdl-ranges.txt
	send "reboot"; sleep 30
}

# up <label>: wait for SSM; catch a KDL during boot; stop/start after 25 min.
up() {
	local label=$1 off=$(size) t0=$(date +%s)
	while :; do
		$R $IID -q -t 60 <<<'echo ok' 2>/dev/null | grep -q '^ok' && { log "$label: up after $(( $(date +%s) - t0 )) s"; return 0; }
		if since $off | grep -q 'kdebug>'; then kdl $off "$label-boot"; off=$(size); fi
		if [ $(( $(date +%s) - t0 )) -gt 1500 ]; then
			log "$label: not up after 1500 s, stop/start"
			aws ec2 stop-instances --force --instance-ids $IID > /dev/null
			aws ec2 wait instance-stopped --instance-ids $IID
			aws ec2 start-instances --instance-ids $IID > /dev/null; t0=$(date +%s)
		fi
		sleep 15
	done
}

declare -A ARGS=(
	[sem]="wiredtrunc1282 sem D 20" [mutex]="wiredtrunc1282 mutex D 20"
	[pwrite]="wiredtrunc1282 pwrite D 300" [mlock]="wiredtrunc1282 mlock D 300"
	[profiler]="wiredtrunc1282 profiler D 10"
	[rawread]="wiredtrunc1282 rawread D 100 /dev/disk/nvme/0/raw"
	[leak]="orphan1282 leak D 100" [leakctl]="orphan1282 leakctl D 100" [wao]="orphan1282 wao D 50"
	[dirty]="orphan1282 dirty D 5" [iobusy]="orphan1282 iobusy D 300"
	[anon]="anonsan1282 anon 10" [fault]="faulttrunc1287 D 2000" [fault3k]="faulttrunc1287 D 3000" [iobusy3k]="orphan1282 iobusy D 3000" [pwrite3k]="wiredtrunc1282 pwrite D 3000 16" [cold]="faulttrunc1287 cold D 3")

for spec in "$@"; do
	ARM=${spec%%:*}; TESTS=${spec#*:}
	log "== arm $ARM: $TESTS"
	if [ -n "$SKIP_FIRST_REPACK" ]; then
		# the box already runs this arm's kernel (checked below)
		SKIP_FIRST_REPACK=; up "$ARM (no repack)"
	else
		$R $IID -q -t 1500 > $OUT/repack-$ARM.log 2>&1 <<<"ARM=$ARM; $(cat $B/pkg/repack.sh)"
		grep -q REPACK-OK $OUT/repack-$ARM.log || { log "repack $ARM failed"; exit 1; }
		aws ec2 reboot-instances --instance-ids $IID; sleep 60; up "$ARM reboot"
	fi
	want=$(grep "kernel_arm64.$ARM\$" $B/pkg/SHA256 | cut -c1-64)
	have=$($R $IID -q -t 60 <<<'sha256sum /boot/system/kernel_arm64' 2>/dev/null | cut -c1-64)
	[ "$want" = "$have" ] || { log "arm $ARM: kernel is $have, want $want"; exit 1; }
	$R $IID -q -t 300 > $OUT/deploy-$ARM.log 2>&1 < $B/deploy5.sh
	log "arm $ARM: deploy $(tail -n 1 $OUT/deploy-$ARM.log)"
	log "arm $ARM: kernel ${have:0:16} ok; tools $($R $IID -q -t 60 <<<'cd /boot/home/t1282; sha256sum wiredtrunc1282 orphan1282 wdog1282 anonsan1282 faulttrunc1287 | cut -c1-12 | tr "\n" " "' 2>/dev/null)"
	for t in ${TESTS//,/ }; do
		TOK=$BOX-$ARM-$t-$(date +%H%M%S)
		a=${ARGS[$t]}; a=${a//D//boot/home/t1282/d}
		off=$(size); t0=$(date +%s); LIMIT=900; case $t in *3k|cold) LIMIT=1500;; esac
		$R $IID -q -t 1800 > $OUT/$TOK.ssm 2>&1 <<<"TOK=$TOK; WD=90; CMD='/boot/home/t1282/$a'; $(cat $B/pkg/runtest.sh)" &
		pid=$!; res=""; touched=0
		while :; do
			if ! kill -0 $pid 2>/dev/null; then wait $pid; res="finished"; break; fi
			if since $off | grep -q 'kdebug>'; then res="kdl"; break; fi
			if [ $(( $(date +%s) - t0 )) -gt $LIMIT ]; then
				# Hung, and the watchdog did not get the box into KDL: force it.
				log "$TOK: no result after $LIMIT s and no KDL: diagnostic interrupt"
				aws ec2 send-diagnostic-interrupt --instance-id $IID
				sleep 15; res="kdl"; break
			fi
			if { [ $t = pwrite3k ] || [ $t = cold ]; } && [ $touched = 0 ] && [ $(( $(date +%s) - t0 )) -gt 120 ]; then
				touched=1; log "$TOK: during the run: $($R $IID -q -t 120 <<<'touch /boot/home/t1282/touch.during && ls -la /boot/home/t1282/touch.during && echo TOUCH-OK' 2>&1 | tail -2 | tr '\n' ' ')"
			fi
			sleep 5
		done
		if [ $res = kdl ]; then
			kdl $off $TOK; kill $pid 2>/dev/null; wait $pid 2>/dev/null
			up "$TOK"
			$R $IID -q -t 120 > $OUT/$TOK.txt 2>&1 <<<"cat /boot/home/t1282/out/$TOK.txt"
		else
			cp $OUT/$TOK.ssm $OUT/$TOK.txt
			echo "$TOK $off $(size)" >> $OUT/test-ranges.txt
		fi
		log "$TOK: $res after $(( $(date +%s) - t0 )) s; $(grep -E 'RC [0-9]+|PASS|FAIL|rounds ok|WDOG' $OUT/$TOK.txt | tr '\n' ' ' | cut -c1-200)"
	done
done
log DONE
