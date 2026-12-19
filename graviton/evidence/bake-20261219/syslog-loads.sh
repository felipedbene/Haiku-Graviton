#!/usr/bin/env bash
# syslog-loads.sh <iid> <hunt-dir>: runs beside hunt1288-nocap. After each boot hunt.log records as
# good, it counts that boot's network stack loads in the box's own syslog (#1288):
# /var/log/syslog.1 + /var/log/syslog, everything after the last "Welcome to kernel debugger output!",
# lines "network/stack: rxdiag-1 receive drop attribution active" (device_interfaces.cpp:1302).
# Unlike get-console-output's 64 KiB tail, the syslog keeps the whole boot on metal.
# It runs in the 20 s the loop sleeps before its next trigger. Output: <hunt-dir>/syslog-loads.log
I=$1; DIR=$2; export AWS_REGION=us-east-2; S=$(cd "$(dirname "$0")/../../scripts" && pwd); OUT=$DIR/syslog-loads.log
seen=0
count() { "$S/ssm-run" "$I" -q -t 60 <<'EOS' 2>/dev/null
f=/tmp/sl.$$; cat /var/log/syslog.1 /var/log/syslog 2>/dev/null > $f
from=$(grep -n 'Welcome to kernel debugger output' $f | tail -n 1 | cut -d: -f1)
if [ -z "$from" ]; then echo "marker=none loads>=$(grep -c 'rxdiag-1 receive drop attribution active' $f)"; else
echo "marker=line$from loads=$(tail -n +$from $f | grep -c 'rxdiag-1 receive drop attribution active') unixunreg=$(tail -n +$from $f | grep -c 'unregister_domain(.*, 9, unix)') setupenv_timeout=$(tail -n +$from $f | grep -c 'SetupEnvironment.*timed out') panic=$(tail -n +$from $f | grep -c 'PANIC') team=$$"; fi
rm -f $f
EOS
}
while :; do
  sleep 4; [ -f "$DIR/hunt.log" ] || continue
  n=$(grep -c ' via .*: good' "$DIR/hunt.log"); n2=$(grep -c 'recovery stop/start: good' "$DIR/hunt.log")
  if [ $((n + n2)) -gt $seen ]; then seen=$((n + n2)); l=$(grep -E ' via .*: good|recovery stop/start: good' "$DIR/hunt.log" | tail -n 1 | cut -c1-60)
    echo "$(date -u +%FT%TZ) after [$l] syslog: $(count | tr '\n' ' ')" >> $OUT; fi
  grep -q 'done (' "$DIR/hunt.log" && break
  grep -q 'recovery failed' "$DIR/hunt.log" && break
done
