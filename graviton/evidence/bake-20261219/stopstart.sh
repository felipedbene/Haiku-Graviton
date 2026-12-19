#!/usr/bin/env bash
# stopstart.sh <iid>: the metal stop/start boot after the reboot loop: graceful stop-instances, start,
# bootwatch.sh, then this boot's syslog stack-load count, checkfs and fd limits. Output in metal-boots/.
I=$1; export AWS_REGION=us-east-2; H=$(cd "$(dirname "$0")" && pwd); S=$H/../../scripts; O=$H/metal-boots/metal-stopstart.log
t0=$(date +%s); aws ec2 stop-instances --instance-ids $I >/dev/null
until [ "$(aws ec2 describe-instances --instance-ids $I --query 'Reservations[0].Instances[0].State.Name' --output text)" = stopped ]; do sleep 5; [ $(( $(date +%s) - t0 )) -gt 900 ] && { echo "stop did not finish in 900 s" >> $O; break; }; done
echo "## stop-instances (graceful) to stopped: $(( $(date +%s) - t0 )) s" > $O
t1=$(date +%s); aws ec2 start-instances --instance-ids $I >/dev/null
$H/bootwatch.sh $I $t1 metal-stopstart-boot $H/metal-boots 1200 >> $O
sed -n '/^count()/,/^EOS/p' $H/syslog-loads.sh | sed '1d;$d' > $H/metal-boots/.cnt.sh
echo "## syslog: $($S/ssm-run $I -q -t 60 -f $H/metal-boots/.cnt.sh)" >> $O; rm -f $H/metal-boots/.cnt.sh
$S/ssm-run $I -q -t 300 >> $O 2>&1 <<'EOS'
echo "== ulimit -Sn $(ulimit -Sn) -Hn $(ulimit -Hn)"; echo "== checkfs -c /boot (after the boot loop and stop/start, full output)"; checkfs -c /boot 2>&1
echo "== remote_broker / app_server"; ps | grep -E 'remote_broker|app_server' | grep -v grep
EOS
c=$H/metal-boots/metal-stopstart-boot.console.txt; echo "## console: rxdiag=$(grep -c 'rxdiag-1 receive drop attribution active' $c) app_server-crash=$(grep -ciE 'app_server.*(crash|debug_server)' $c) panic=$(grep -c PANIC $c)" >> $O
echo STOPSTART-DONE >> $O
