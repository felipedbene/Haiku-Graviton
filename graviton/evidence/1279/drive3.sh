#!/bin/bash
# drive3.sh <iid> <arm...> -- boot stability: per arm repack+prep, then 3 reboots; time to SSM and the console's SetupEnvironment line.
export AWS_REGION=us-east-2
IID=$1; shift
S=$KIROCREW_SCRATCH; R=$S/pr-b/graviton/scripts/ssm-run; OUT=$S/box/out3-metal; mkdir -p $OUT
log() { echo "$(date -u +%H:%M:%S) $*" >> $OUT/drive.log; }
console() { aws ec2 get-console-output --instance-id $IID --latest --output text --query Output 2>/dev/null | tr -d '\r' | sed 's/\x1b\[[0-9;?]*[A-Za-z]//g; s/\x1b[()][A-Z0-9]//g' | tr -d '\000-\010\013\014\016-\037\177'; }
up() { for i in $(seq 1 90); do $R $IID -q -t 60 <<<'echo ok' > /dev/null 2>&1 && return 0; sleep 20; done; return 1; }
for ARM in "$@"; do
	$R $IID -q -t 1500 > $OUT/repack-$ARM.log 2>&1 <<<"ARM=$ARM; $(cat $S/box/repack.sh)"
	grep -q REPACK-OK $OUT/repack-$ARM.log || { log "repack $ARM failed"; exit 1; }
	for n in 1 2 3; do
		[ $n -gt 1 ] && $R $IID -q -t 900 > /dev/null 2>&1 <<<"cd /boot/home/t1281 && rm -f race.dat self.dat det.dat trunc.dat && ./cacherace1279 prep /boot/home/t1281 512 && sync"
		t0=$(date +%s); aws ec2 reboot-instances --instance-ids $IID; sleep 90
		if up; then res="up after $(( $(date +%s) - t0 )) s"; else res="NOT UP after $(( $(date +%s) - t0 )) s"; fi
		console > $OUT/console-$ARM-boot$n.txt
		k=$($R $IID -q -t 60 <<<'sha256sum /boot/system/kernel_arm64' 2>/dev/null | cut -c1-12)
		log "$ARM boot $n: $res; kernel $k; SetupEnvironment timeouts in console: $(grep -c 'SetupEnvironment.*timed out' $OUT/console-$ARM-boot$n.txt)"
		case $res in NOT*) aws ec2 stop-instances --force --instance-ids $IID >/dev/null; aws ec2 wait instance-stopped --instance-ids $IID; aws ec2 start-instances --instance-ids $IID >/dev/null; up || exit 1; log "$ARM boot $n: recovered by stop/start";; esac
	done
done
log DONE
