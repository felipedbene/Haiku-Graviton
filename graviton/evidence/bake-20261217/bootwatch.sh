#!/usr/bin/env bash
# bootwatch.sh <iid> <t0-epoch> <label> <outdir> [deadline-s]
# Polls over SSM until a command answers from a fresh boot: devfs's /dev is
# created at boot, so its mtime later than t0 marks a boot after t0.
# Captures the serial console at the end.
iid=$1; t0=$2; label=$3; out=$4; dl=${5:-1500}; export AWS_REGION=us-east-2
log=$out/$label.log; : > $log
echo "## $label $iid t0=$(date -u -d @$t0 +%FT%TZ)" >> $log
while :; do
  now=$(date +%s); el=$((now - t0)); [ $el -gt $dl ] && { echo "TIMEOUT after ${el}s: no SSM answer from a fresh boot" >> $log; break; }
  ping=$(aws ssm describe-instance-information --filters Key=InstanceIds,Values=$iid --query 'InstanceInformationList[0].[PingStatus,LastPingDateTime]' --output text 2>/dev/null)
  st=$(aws ec2 describe-instance-status --instance-ids $iid --include-all-instances --query 'InstanceStatuses[0].[InstanceState.Name,InstanceStatus.Status,SystemStatus.Status]' --output text 2>/dev/null)
  cid=$(aws ssm send-command --instance-ids $iid --document-name AWS-RunShellScript --parameters 'commands=["echo devmtime=$(stat -c %Y /dev) now=$(date +%s)"]' --timeout-seconds 30 --query Command.CommandId --output text 2>/dev/null)
  res=""
  if [ -n "$cid" ]; then
    for k in 1 2 3 4 5 6; do sleep 4; r=$(aws ssm get-command-invocation --command-id $cid --instance-id $iid --query '[Status,StandardOutputContent]' --output text 2>/dev/null); case "$r" in Success*) res="$r"; break;; Failed*|TimedOut*|Cancelled*) break;; esac; done
    [ -z "$res" ] && aws ssm cancel-command --command-id $cid >/dev/null 2>&1
  fi
  echo "$(date -u +%T) +${el}s ec2=[$st] ssm=[$ping] cmd=[$(echo $res | tr '\n' ' ' | cut -c1-120)]" >> $log
  if [ -n "$res" ]; then
    dm=$(echo "$res" | sed -n 's/.*devmtime=\([0-9]*\).*/\1/p')
    if [ -n "$dm" ] && [ "$dm" -gt "$t0" ]; then echo "SSM-ANSWER +${el}s (fresh boot: /dev created +$((dm - t0))s)" >> $log; fi_ok=1; fi
    [ -n "${fi_ok:-}" ] && break
  fi
  sleep 6
done
aws ec2 get-console-output --instance-id $iid --latest --output text --query Output > $out/$label.console.raw 2>/dev/null
tr -d '\r' < $out/$label.console.raw | sed 's/\x1b\[[0-9;]*[A-Za-z]//g' > $out/$label.console.txt; rm -f $out/$label.console.raw
grep -c 'SetupEnvironment' $out/$label.console.txt | sed 's/^/SetupEnvironment-lines: /' >> $log
grep -n 'timed out' $out/$label.console.txt | head -5 >> $log
tail -2 $log
