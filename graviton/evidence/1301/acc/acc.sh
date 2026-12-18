#!/bin/bash
# #1301 PR 1 acceptance, run on a DeBeOS box. Args via env: PHASE=old|new BOX=<name>
# Everything prints "R <key> <value...>" result lines plus logs.
export HOME=/boot/home
B=s3://haiku-graviton-668984504585-us-east-2/scratch-1301-acc
P=$B/$BOX
REF=$B/ref430                      # shared A/B object (uploaded once by the old phase on metal)
A=/acc; mkdir -p /boot/home/acc; A=/boot/home/acc; cd $A
DIST=/boot/system/data/aws_cli/dist/aws        # the CLI WITHOUT the launcher raise
CFG=/boot/system/data/aws_cli/aws-config        # packaged default (crt)
WRAP=/boot/system/bin/aws                       # the launcher
now() { python3.14 -c 'import time;print("%.3f"%time.time())'; }
r() { echo "R $*"; }
ver() { ls /boot/system/packages | grep '^aws_cli-'; }
# fds held by the CLI's python team (the wrapper and sh launcher exec/fork into it)
nfds() { fdinfo awscli 2>/dev/null | awk '/^Team:/ {on = ($0 ~ /python3\.14 -s -m awscli/)} on && $1 ~ /^[0-9]+$/ {n++} END {print n+0}'; }
# peak <logfile> <limit> <cmd...>: run cmd at soft limit, sample its fd count, print "rc peak secs"
peak() {
	local log="$1" lim="$2"; shift 2
	local t0 t1 pk=0 n
	t0=$(now)
	( ulimit -Sn "$lim"; exec "$@" ) > "$log" 2>&1 &
	local pid=$!
	while kill -0 $pid 2>/dev/null; do
		n=$(nfds $pid); [ "$n" -gt "$pk" ] && pk=$n
		sleep 0.05
	done
	wait $pid; local rc=$?
	t1=$(now)
	echo "$rc $pk $(python3.14 -c "print('%.2f'%($t1-$t0))")"
}
D() { AWS_CONFIG_FILE=$CFG "$DIST" "$@"; }   # direct, no raise
export -f D; export DIST CFG

r version "$(ver)"
r cpus "$(sysinfo -cpu | head -1)"
r limits "soft=$(ulimit -Sn) hard=$(ulimit -Hn)"

if [ ! -f f430 ]; then
	python3.14 -c 'import os; f=open("f430","wb"); [f.write(os.urandom(1<<20)) for _ in range(430)]'
	mkdir -p tree500; python3.14 -c 'import os
for i in range(500): open("tree500/f%03d"%i,"wb").write(os.urandom(8192))'
	python3.14 -c 'import os; open("f1m","wb").write(os.urandom(1<<20))'
fi
S430=$(sha256sum f430 | cut -d" " -f1); r sha_f430 $S430

case "$PHASE" in
old)
	if [ "$BOX" = metal ]; then HI=4096; else HI=256; fi
	# loops at the default 256, direct (expected to fail on metal) and at HI
	o=$(peak dbg256.log 256 bash -c 'D s3 cp f1m '"$P"'/f1m-old --debug')
	r old_1m_up_at_256 "rc/peak/s=$o loops=$(grep -c 'Starting event-loop thread' dbg256.log) err=$(grep -o 'AWS_ERROR_[A-Z_]*' dbg256.log | sort -u | tr '\n' ' ')"
	o=$(peak dbghi.log $HI bash -c 'D s3 cp f1m '"$P"'/f1m-old --debug')
	r old_1m_up_at_$HI "rc/peak/s=$o loops=$(grep -c 'Starting event-loop thread' dbghi.log)"
	{ D s3 ls $REF >/dev/null 2>&1 || ( ulimit -Sn $HI; D s3 cp f430 $REF --only-show-errors ); }
	( ulimit -Sn $HI; D s3 cp $REF ref430 --only-show-errors ); r ref_sha "$(sha256sum ref430 | cut -d' ' -f1)"; rm -f ref430
	for i in 1 2 3; do
		o=$(peak get$i.log $HI bash -c 'D s3 cp '"$REF"' g430 --only-show-errors'); r ab_old_get_$i "rc/peak/s=$o limit=$HI sha=$(sha256sum g430 | cut -c1-16)"; rm -f g430
		o=$(peak put$i.log $HI bash -c 'D s3 cp f430 '"$P"'/ab-old-put --only-show-errors'); r ab_old_put_$i "rc/peak/s=$o limit=$HI"
	done
	;;
new)
	# 1. loop count and peak fds at the default 256, WITHOUT the launcher
	o=$(peak dbg.log 256 bash -c 'D s3 cp f1m '"$P"'/f1m-new --debug')
	r new_1m_up_direct_256 "rc/peak/s=$o loops=$(grep -c 'Starting event-loop thread' dbg.log)"
	o=$(peak dbg2.log 256 bash -c 'D s3 cp '"$P"'/f1m-new f1m.back --debug')
	r new_1m_down_direct_256 "rc/peak/s=$o loops=$(grep -c 'Starting event-loop thread' dbg2.log) match=$([ "$(sha256sum f1m | cut -d' ' -f1)" = "$(sha256sum f1m.back | cut -d' ' -f1)" ] && echo yes || echo NO)"
	# 2. 5/5 430 MB up and down, sha256, direct at 256
	for i in 1 2 3 4 5; do
		o=$(peak up$i.log 256 bash -c 'D s3 cp f430 '"$P"'/up'"$i"' --only-show-errors'); u=$o
		o=$(peak dn$i.log 256 bash -c 'D s3 cp '"$P"'/up'"$i"' d430 --only-show-errors')
		s=$(sha256sum d430 | cut -d' ' -f1); rm -f d430
		r new_430_rt_$i "up rc/peak/s=$u | down rc/peak/s=$o | match=$([ "$s" = "$S430" ] && echo yes || echo NO)"
	done
	# 3. s3 sync of 500 x 8 KiB, up and back, direct at 256
	o=$(peak sync1.log 256 bash -c 'D s3 sync tree500 '"$P"'/tree500 --delete --only-show-errors'); r new_sync_up "rc/peak/s=$o"
	rm -rf back500; o=$(peak sync2.log 256 bash -c 'D s3 sync '"$P"'/tree500 back500 --only-show-errors'); r new_sync_down "rc/peak/s=$o"
	r new_sync_diff "$(diff -r tree500 back500 >/dev/null && echo identical-500 || echo DIFFERENT) n=$(ls back500 | wc -l)"
	# 4. A/B, same object, default 256 (direct)
	for i in 1 2 3; do
		o=$(peak get$i.log 256 bash -c 'D s3 cp '"$REF"' g430 --only-show-errors'); r ab_new_get_$i "rc/peak/s=$o limit=256 sha=$(sha256sum g430 | cut -c1-16)"; rm -f g430
		o=$(peak put$i.log 256 bash -c 'D s3 cp f430 '"$P"'/ab-new-put --only-show-errors'); r ab_new_put_$i "rc/peak/s=$o limit=256"
	done
	# 5. high target_bandwidth (100GB/s): with the launcher raise, then without
	printf '[default]\ns3 =\n    preferred_transfer_client = crt\n    target_bandwidth = 100GB/s\n' > hbw.cfg
	o=$(peak hbw1.log 256 env AWS_CONFIG_FILE=$A/hbw.cfg $WRAP s3 cp $REF h430 --only-show-errors)
	r new_hbw_get_launcher "rc/peak/s=$o sha=$(sha256sum h430 2>/dev/null | cut -c1-16) err=$(grep -o 'AWS_ERROR_[A-Z_]*' hbw1.log | sort -u | tr '\n' ' ')"; rm -f h430
	o=$(peak hbw2.log 256 env AWS_CONFIG_FILE=$A/hbw.cfg $WRAP s3 cp f430 $P/hbw-put --only-show-errors)
	r new_hbw_put_launcher "rc/peak/s=$o err=$(grep -o 'AWS_ERROR_[A-Z_]*' hbw2.log | sort -u | tr '\n' ' ')"
	o=$(peak hbw3.log 256 env AWS_CONFIG_FILE=$A/hbw.cfg $DIST s3 cp $REF h430 --only-show-errors)
	r new_hbw_get_direct_256 "rc/peak/s=$o sha=$(sha256sum h430 2>/dev/null | cut -c1-16) err=$(grep -o 'AWS_ERROR_[A-Z_]*' hbw3.log | sort -u | tr '\n' ' ')"; rm -f h430
	;;
esac
echo ACC-DONE
