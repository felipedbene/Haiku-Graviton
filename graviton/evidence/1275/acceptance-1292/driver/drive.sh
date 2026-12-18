#!/bin/bash
# drive.sh <iid> <tag> <arm:kernel:bfs:steps>... -- per arm: repack, reboot, run each step in its own ssm-run, recover from KDL.
source /home/benfelip/.kiro/crew/scratch/6c6b9d61/box/lib.sh
source $S/box/steps.sh
IID=$1; TAG=$2; shift 2
OUT=$S/box/out-$TAG; mkdir -p $OUT
log() { echo "$(date -u +%H:%M:%S) $*" >> $OUT/drive.log; }
for A in "$@"; do
	IFS=: read ARM K BF LIST <<<"$A"
	L=$OUT/$TAG-$ARM.txt
	log "arm $ARM: repack ($K, $BF)"
	arm $IID $ARM $K $BF > $OUT/repack-$ARM.log 2>&1 || { log "arm $ARM: repack/reboot failed"; exit 1; }
	grep -q REPACK-OK $OUT/repack-$ARM.log || { log "arm $ARM: repack failed"; exit 1; }
	{ echo "== box $TAG ($IID), arm $ARM: kernel $K, bfs $BF"; tail -n 3 $OUT/repack-$ARM.log; } > $L
	$R $IID -q -t 120 <<<'uname -v; sysinfo -cpu | head -n 1; sysinfo -mem | head -n 1' >> $L 2>&1
	while IFS='|' read -u 3 NAME CMD; do
		if [ "$NAME" = REBOOT ]; then log "arm $ARM: reboot"; echo "== reboot" >> $L; reboot_box $IID; sleep 20; continue; fi
		log "arm $ARM: $NAME"
		echo "== [$NAME] $CMD" >> $L
		T0=$(date +%s)
		$R $IID -q -t 3000 > $OUT/step.out 2>&1 <<<"cd /boot/home/t1275 && $CMD"
		rc=$?
		cat $OUT/step.out >> $L; echo "   (ssm rc=$rc, $(( $(date +%s) - T0 )) s)" >> $L
		if [ $rc -ne 0 ] && ! $R $IID -q -t 60 <<<'echo alive' > /dev/null 2>&1; then
			sleep 30; N=$(date +%H%M%S); console $IID > $OUT/console-$ARM-$NAME-$N.txt
			if grep -q "Kernel Debugging Land" $OUT/console-$ARM-$NAME-$N.txt; then
				echo "   PANIC (console-$ARM-$NAME-$N.txt)" >> $L; log "arm $ARM: KDL in $NAME"
			else
				echo "   NO RESPONSE (console-$ARM-$NAME-$N.txt)" >> $L; log "arm $ARM: no response in $NAME"
			fi
			reboot_box $IID; sleep 20
		fi
	done 3< <(step_list $LIST)
	log "arm $ARM: done"
done
log "ALL ARMS DONE"
