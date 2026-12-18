export PHASE=none BOX=metal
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

a=$(cd tree500 && sha256sum * ); b=$(cd back500 && sha256sum *); [ "$a" = "$b" ] && r sync_sums identical-500 || r sync_sums DIFFERENT
for bw in 400GB/s 1000GB/s; do
printf '[default]\ns3 =\n    preferred_transfer_client = crt\n    target_bandwidth = %s\n' $bw > x.cfg
o=$(peak x1.log 256 env AWS_CONFIG_FILE=$A/x.cfg $DIST s3 cp $REF h430 --only-show-errors); r stress_${bw%%/s}_get_direct_256 "rc/peak/s=$o sha=$(sha256sum h430 2>/dev/null | cut -c1-16) err=$(grep -o 'AWS_ERROR_[A-Z_]*' x1.log | sort -u | tr '\n' ' ')"; rm -f h430
o=$(peak x2.log 256 env AWS_CONFIG_FILE=$A/x.cfg $WRAP s3 cp $REF h430 --only-show-errors); r stress_${bw%%/s}_get_launcher "rc/peak/s=$o sha=$(sha256sum h430 2>/dev/null | cut -c1-16) err=$(grep -o 'AWS_ERROR_[A-Z_]*' x2.log | sort -u | tr '\n' ' ')"; rm -f h430
done
echo ACC-DONE
