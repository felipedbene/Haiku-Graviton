# ssh-timing.sh <iid> <label>: one login shell reading and 10 timed ssh logins through EICE.
iid=$1; KH=${KH:-$KIROCREW_SCRATCH/known_hosts_1301}
S="graviton/scripts/haiku-ssh -F /dev/null -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile=$KH -o LogLevel=ERROR -o ProxyCommand=\"aws ec2-instance-connect open-tunnel --instance-id $iid --instance-connect-endpoint-id eice-07a0621be2821f6eb\" baron@$iid"
echo "== $2 ssh login shell:"; eval "$S" "'echo uid \$(id -u) ulimit -n \$(ulimit -n) -Hn \$(ulimit -Hn); /boot/home/t1301/fdmax1301 | tail -n 1'"
for i in $(seq 1 10); do s=$(date +%s%N); eval "$S" true; e=$(date +%s%N); echo $(( (e - s) / 1000000 )); done | sort -n | awk -v l="$2" '{a[NR]=$1; t+=$1} END {printf "== %s ssh login (incl. EICE tunnel) x%d ms: min %d median %d mean %d max %d\n", l, NR, a[1], a[int((NR+1)/2)], t/NR, a[NR]}'
