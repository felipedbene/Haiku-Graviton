#!/usr/bin/env bash
# box-run.sh <type> <label> <ami> [FCOLD]: launch a candidate box and run the bake1219 checks on it:
# launch boot watch, functional checks, PVRE, part A (box-tests.sh), part B (box-long.sh, detached
# with Python start_new_session, polled), console after part B. Writes into this directory.
set -u; TYPE=$1; LAB=$2; AMI=$3; FCOLD=${4:-}; export AWS_REGION=us-east-2
H=$(cd "$(dirname "$0")" && pwd); S=$H/../../scripts; TS=$(date -u +%Y%m%dT%H%MZ); mkdir -p $H/metal-boots
t0=$(date +%s)
$S/haiku-launch --ami $AMI --type $TYPE --name bake1219-$LAB > $H/$LAB.launch.tmp 2>&1
I=$(grep -o 'launched i-[0-9a-f]*' $H/$LAB.launch.tmp | cut -d' ' -f2); [ -n "$I" ] || { cat $H/$LAB.launch.tmp; exit 1; }
P=$H/${TS}_${I}_${TYPE}; mv $H/$LAB.launch.tmp ${P}_launch.log; echo "IID $I PREFIX $P"
$H/bootwatch.sh $I $t0 $LAB-boot1-launch $H/metal-boots 1200
$S/ssm-run $I -q -t 300 -f $H/box-func.sh > ${P}_box.log 2>&1; echo "func done $(date -u +%T)"
aws ec2 describe-instances --instance-ids $I --query 'Reservations[0].Instances[0].Tags' --output json > ${P}_tags.json
$H/pvre.sh $I $P > ${P}_pvre.out 2>&1; echo "pvre done $(date -u +%T)"
{ echo "export BOX=$TYPE"; cat $H/box-tests.sh; } > $H/$LAB.partA.tmp
$S/ssm-run $I -t 1500 -f $H/$LAB.partA.tmp > ${P}_tests.log 2>&1; rm -f $H/$LAB.partA.tmp; echo "partA done $(date -u +%T)"
$S/ssm-run $I -q -t 120 > ${P}_partB-start.log 2>&1 <<EOS
export HOME=/boot/home; cd /boot/home/t1219; aws s3 cp --only-show-errors --region us-east-2 s3://haiku-graviton-668984504585-us-east-2/scratch/bake1219/src/box-long.sh ./box-long.sh
python3 -c "import subprocess,os; e=dict(os.environ); e['FCOLD']='$FCOLD'; subprocess.Popen(['sh','/boot/home/t1219/box-long.sh'],start_new_session=True,env=e,stdin=subprocess.DEVNULL,stdout=open('/boot/home/t1219/out/long.stdout','w'),stderr=subprocess.STDOUT)"; sleep 2; head -2 out/long.txt; echo STARTED
EOS
dl=$(( $(date +%s) + 3000 ))
while [ $(date +%s) -lt $dl ]; do sleep 60; l=$($S/ssm-run $I -q -t 60 <<< 'tail -n 1 /boot/home/t1219/out/long.txt' 2>/dev/null); echo "$(date -u +%T) $l"; case "$l" in *ALL-DONE*) break;; esac; done
$S/ssm-run $I -q -t 120 <<< 'cat /boot/home/t1219/out/long.txt' > ${P}_long.log 2>&1
aws ec2 get-console-output --instance-id $I --latest --output text --query Output | tr -d '\r' | sed 's/\x1b\[[0-9;]*[A-Za-z]//g' > $H/metal-boots/$LAB-after-partB.console.txt
echo "BOX-RUN-DONE $I $(date -u +%T)"
