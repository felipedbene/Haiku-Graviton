#!/bin/bash
# drive.sh <iid> <tag> <arm...> -- per arm: repack+prep, reboot, run tests.sh, recover from panics.
export AWS_REGION=us-east-2
IID=$1; TAG=$2; shift 2
S=$KIROCREW_SCRATCH; R=$S/pr-b/graviton/scripts/ssm-run; OUT=$S/box/out2-$TAG; mkdir -p $OUT
log() { echo "$(date -u +%H:%M:%S) $*" >> $OUT/drive.log; }
online() { aws ssm describe-instance-information --filters Key=InstanceIds,Values=$IID --query 'InstanceInformationList[0].PingStatus' --output text 2>/dev/null; }
console() { aws ec2 get-console-output --instance-id $IID --latest --output text --query Output 2>/dev/null | tr -d '\r' | sed 's/\x1b\[[0-9;?]*[A-Za-z]//g; s/\x1b[()][A-Z0-9]//g' | tr -d '\000-\010\013\014\016-\037\177'; }
wait_up() {  # wait for a fresh registration after a reboot
	sleep 90
	for i in $(seq 1 60); do
		if [ "$(online)" = Online ] && $R $IID -q -t 60 <<<'echo ok' > /dev/null 2>&1; then return 0; fi
		sleep 20
	done
	return 1
}
hard_reboot() {
	log "hard reboot (stop --force / start)"
	aws ec2 stop-instances --instance-ids $IID --force > /dev/null
	aws ec2 wait instance-stopped --instance-ids $IID
	aws ec2 start-instances --instance-ids $IID > /dev/null
	aws ec2 wait instance-running --instance-ids $IID
	wait_up
}
reboot_box() {
	aws ec2 reboot-instances --instance-ids $IID
	wait_up || hard_reboot || { log "box did not come back"; exit 1; }
}
for ARM in "$@"; do
	log "arm $ARM: repack + prep"
	$R $IID -q -t 1500 > $OUT/repack-$ARM.log 2>&1 <<<"cat > /boot/home/t1281/tests.sh <<'TESTS_EOF'
$(cat $S/box/tests2.sh)
TESTS_EOF
ARM=$ARM; $(cat $S/box/repack2.sh)"
	grep -q REPACK-OK $OUT/repack-$ARM.log || { log "repack failed"; exit 1; }
	reboot_box
	FROM=1
	while :; do
		log "arm $ARM: tests from step $FROM"
		$R $IID -q -t 120 > /dev/null 2>&1 <<EOS
cd /boot/home/t1281; python3.10 -c "import subprocess,os; subprocess.Popen(['sh','tests.sh'], start_new_session=True, stdout=open('tests.out','a'), stderr=subprocess.STDOUT, env=dict(os.environ, FROM='$FROM', READERS='${READERS:-16}', WRITERS='${WRITERS:-8}'))"
EOS
		sleep 60; misses=0
		while :; do
			if $R $IID -q -t 120 > $OUT/arm-$ARM-bfs.txt 2>&1 <<<"cat /boot/home/t1281/arm-$ARM-bfs.txt"; then
				misses=0
				grep -q ALL-DONE $OUT/arm-$ARM-bfs.txt && break 2
			else
				misses=$((misses+1))
			fi
			if [ $misses -ge 3 ] || console | tail -n 200 | grep -q "Welcome to Kernel Debugging Land"; then
				sleep 20
				N=$(date +%H%M%S); console > $OUT/console-$ARM-$N.txt
				if grep -q "Kernel Debugging Land" $OUT/console-$ARM-$N.txt; then
					log "arm $ARM: KDL, console saved console-$ARM-$N.txt"
					aws ec2 reboot-instances --instance-ids $IID; wait_up || hard_reboot || exit 1
					$R $IID -q -t 120 > $OUT/arm-$ARM-bfs.txt 2>&1 <<<"cat /boot/home/t1281/arm-$ARM-bfs.txt"
					last=$(grep -o '^== \[[0-9]*\]' $OUT/arm-$ARM-bfs.txt | tail -n 1 | tr -dc 0-9)
					echo "   PANIC (console-$ARM-$N.txt)" >> $OUT/arm-$ARM-bfs.txt
					$R $IID -q -t 60 > /dev/null 2>&1 <<<"echo '   PANIC (console-$ARM-$N.txt)' >> /boot/home/t1281/arm-$ARM-bfs.txt; sync"
					FROM=$((last+1)); [ $FROM -gt 5 ] && break 2
					continue 2
				fi
				misses=0
			fi
			sleep 45
		done
	done
	log "arm $ARM: done"
done
log "ALL ARMS DONE"
