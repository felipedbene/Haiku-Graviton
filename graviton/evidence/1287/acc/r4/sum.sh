#!/bin/bash
# sum.sh <box>: one table row per test run, from out-<box>/drive.log (result
# lines), <TOK>.txt (kernel, page counts) and the run's serial range (PANIC).
B=$(dirname $0); O=$B/out-$1
echo "| time (UTC) run | kernel | orphan1282 | result | KDL reason (serial) | used pages before -> after |"
echo "|---|---|---|---|---|---|"
v=pre-c47c88d1a1
grep -E "DEPLOY-OK|^[0-9:]+ $1-[A-Z0-9r]+-[a-z0-9]+-[0-9]+: (finished|panic|no result|watchdog KDL)" $O/drive.log | while read -r t tok rest; do
	case "$tok $rest" in *DEPLOY-OK*) o=$(echo "$rest" | grep -o "DEPLOY-OK.*" | awk '{print $4}'); case $o in 187a1a23) v=c47c88d1a1;; 87c57d06) v=165df374d8;; ee85ae02) v=8f7a57ec5f;; ffe655f9) v=d812208643;; *) v=$o;; esac; continue;; esac
	tok=${tok%:}; f=$O/$tok.txt; k=; u=; p=
	if [ -f $f ] && head -1 $f | grep -q '^arm '; then k=$(head -1 $f | awk '{print $4}'); u=$(grep -a '^pages now' $f | awk '{printf "%s%s", s, $6; s=" -> "}')
	else a=$(echo $tok | cut -d- -f2); k=$(grep "kernel_arm64.$a\$" $B/pkg/SHA256 | cut -c1-16); k=${k:+$k (by arm; no result file)}; fi
	[ -f $f ] && c=$(grep -a -m1 -E '^faulttrunc1287 cold: ' $f) && rest="$rest $c"
	case $rest in
	panic*|watchdog*) r=$(grep "^$tok " $O/test-ranges.txt $O/kdl-ranges.txt | head -1 | awk '{print $2}')
		[ -n "$r" ] && p=$(tail -c +$((r+1)) $O/serial.log | grep -a -m1 -E '^PANIC|1282 watchdog' | cut -c1-110 | sed 's/|/\\|/g');;
	esac
	rest=$(echo "$rest" | sed 's/WDOG-EXIT [0-9]* RC [0-9]*//; s/|/\\|/g')
	echo "| $t $tok | ${k:--} | $v | $rest | ${p:--} | ${u:--} |"
done
