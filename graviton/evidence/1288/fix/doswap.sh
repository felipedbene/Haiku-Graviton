#!/bin/bash
# doswap.sh IID DIR -- upload fix kernel+module, repack, reboot, wait for SSM
set -u; export AWS_REGION=us-east-2; I=$1; DIR=$2; mkdir -p $DIR
cd $KIROCREW_SCRATCH/fix1288
O=$KIROCREW_SCRATCH/img1288/generated.arm64/objects/haiku/arm64/release
SSH=(graviton/scripts/haiku-ssh -F /dev/null -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ProxyCommand="aws --region us-east-2 ec2-instance-connect open-tunnel --instance-id $I" baron@$I)
timeout 120 "${SSH[@]}" 'mkdir -p /boot/home/w'
timeout 300 "${SSH[@]}" 'cat > /boot/home/w/kernel_arm64' < $O/system/kernel/kernel_arm64
timeout 120 "${SSH[@]}" 'cat > /boot/home/w/notifications' < $O/add-ons/kernel/network/notifications/notifications
timeout 60 "${SSH[@]}" 'cat > /boot/home/w/swap.sh' < $KIROCREW_SCRATCH/hw/swap.sh
t0=$(date +%s)
timeout 300 "${SSH[@]}" 'sh /boot/home/w/swap.sh' > $DIR/swap.txt 2>&1
sleep 90
until [ $(( $(date +%s) - t0 )) -gt 900 ]; do
	lp=$(aws ssm describe-instance-information --filters "Key=InstanceIds,Values=$I" --query 'InstanceInformationList[0].LastPingDateTime' --output text)
	[ "$(date -d "$lp" +%s)" -gt $((t0 + 60)) ] && break; sleep 15
done
graviton/scripts/ssm-run $I -q -t 60 <<< 'sha256sum /boot/system/kernel_arm64 /boot/system/add-ons/kernel/network/notifications' >> $DIR/swap.txt 2>&1
aws ec2 get-console-output --instance-id $I --latest --output text > $DIR/boot0-after-swap.console.txt
cat $DIR/swap.txt
