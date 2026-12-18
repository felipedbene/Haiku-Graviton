# host-side helpers for the bfsC acceptance
export AWS_REGION=us-east-2
S=/home/benfelip/.kiro/crew/scratch/6c6b9d61; R=$S/bfsC/graviton/scripts/ssm-run
console() { aws ec2 get-console-output --instance-id $1 --latest --output text --query Output 2>/dev/null | tr -d '\r' | sed 's/\x1b\[[0-9;?]*[A-Za-z]//g; s/\x1b[()][A-Z0-9]//g' | tr -d '\000-\010\013\014\016-\037\177'; }
up() { sleep 90; for i in $(seq 1 60); do $R $1 -q -t 60 <<<'echo ok' > /dev/null 2>&1 && return 0; sleep 20; done; return 1; }
hard() { aws ec2 stop-instances --force --instance-ids $1 >/dev/null; aws ec2 wait instance-stopped --instance-ids $1; aws ec2 start-instances --instance-ids $1 >/dev/null; aws ec2 wait instance-running --instance-ids $1; up $1; }
reboot_box() { aws ec2 reboot-instances --instance-ids $1; up $1 || hard $1; }
# arm <iid> <arm> <kernel> <bfs>: repack, reboot, print loaded hashes
arm() { $R $1 -q -t 1500 <<<"ARM=$2; K=$3; BF=$4; $(cat $S/box/repack.sh)" | tail -n 3; reboot_box $1 && $R $1 -q -t 60 <<<'cat /boot/home/t1275/arm.txt; sha256sum /boot/system/kernel_arm64 /boot/system/add-ons/kernel/file_systems/bfs | cut -c1-16'; }
