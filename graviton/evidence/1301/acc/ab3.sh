export PHASE=none BOX=$BOXNAME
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

[ -x new6/data/aws_cli/dist/aws ] || { mkdir -p new6 && (cd new6 && package extract ../aws_cli-2.44.0-6-arm64.hpkg); }
OLD=$A/old5/data/aws_cli/dist/aws; NEW=$A/new6/data/aws_cli/dist/aws
r trees "old=$(sha256sum old5/data/aws_cli/dist/lib/_awscrt*.so | cut -c1-16) new=$(sha256sum new6/data/aws_cli/dist/lib/_awscrt*.so | cut -c1-16) installed=$(sha256sum /boot/system/data/aws_cli/dist/lib/_awscrt*.so | cut -c1-16)"
if [ "$BOX" = metal ]; then OL=4096; else OL=256; fi
O() { AWS_CONFIG_FILE=$CFG "$OLD" "$@"; }; N() { AWS_CONFIG_FILE=$CFG "$NEW" "$@"; }; export -f O N; export OLD NEW
o=$(peak lo.log 256 bash -c 'N s3 cp f1m '"$P"'/f1m-n --debug'); r ab3_new_loops "rc/peak/s=$o loops=$(grep -c 'Starting event-loop thread' lo.log)"
for i in 1 2 3 4 5; do
	o=$(peak a.log $OL bash -c 'O s3 cp '"$REF"' g430 --only-show-errors'); r ab3_old_get_$i "rc/peak/s=$o limit=$OL sha=$(sha256sum g430 | cut -c1-16)"; rm -f g430
	o=$(peak b.log 256 bash -c 'N s3 cp '"$REF"' g430 --only-show-errors'); r ab3_new_get_$i "rc/peak/s=$o limit=256 sha=$(sha256sum g430 | cut -c1-16)"; rm -f g430
	o=$(peak c.log $OL bash -c 'O s3 cp f430 '"$P"'/ab3-old-put --only-show-errors'); r ab3_old_put_$i "rc/peak/s=$o limit=$OL"
	o=$(peak d.log 256 bash -c 'N s3 cp f430 '"$P"'/ab3-new-put --only-show-errors'); r ab3_new_put_$i "rc/peak/s=$o limit=256"
done
echo ACC-DONE
