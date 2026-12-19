# bake1219 part A: aws_cli from green (expect 2.44.0-6), fd limits in the SSM shell (expect 1024 / 8192),
# 5 x 430 MiB s3 cp with the DEFAULT client and NO ulimit change (#1301), #1278, #1283, full checkfs before.
# Run with ssm-run; BOX=<label> set by the caller.
export HOME=/boot/home; mkdir -p /boot/home/t /boot/home/w /boot/home/t1219/d /boot/home/t1219/out; cd /boot/home/t1219
S=s3://haiku-graviton-668984504585-us-east-2/scratch/bake1219
OBJ=$S/obj430.bin
WANT=85152e4be4d6343477425aef98560b9a9babba52cb5e8cf8a19246d14f610ce4
echo "== $(date -u +%FT%TZ) $BOX kernel $(sha256sum /boot/system/kernel_arm64 | cut -c1-16) bfs $(sha256sum /boot/system/add-ons/kernel/file_systems/bfs | cut -c1-16)"
echo "== fd limits in this SSM shell (before anything raises them)"; echo "ulimit -Sn $(ulimit -Sn) ulimit -Hn $(ulimit -Hn)"
echo "== checkfs -c /boot (before, full output)"; checkfs -c /boot 2>&1
echo "== image aws_cli before install"; ls /boot/system/packages | grep '^aws_cli' || echo "none in the image"
echo "== pkgman install -y aws_cli"; pkgman install -y aws_cli 2>&1 | tail -4
echo "== installed"; ls /boot/system/packages | grep '^aws_cli'; pkgman search -i -D aws_cli 2>&1 | grep aws_cli
echo "== aws"; command -v aws; aws --version 2>&1; echo "AWS_CONFIG_FILE=${AWS_CONFIG_FILE:-unset}"; ls -l $HOME/.aws/config 2>&1; tail -3 /boot/system/data/aws_cli/aws-config; echo "ulimit -n $(ulimit -n) (unchanged)"
echo "== fetch test binaries"
for t in pwjournal1303 readgap1275 cacherace1279 wiredtrunc1282 faulttrunc1287 setsize1278 netunload1288; do aws s3 cp --only-show-errors --region us-east-2 $S/bin/$t ./$t; chmod +x ./$t; done
aws s3 cp --only-show-errors --region us-east-2 $S/src/fatmkdir1283.sh ./fatmkdir1283.sh
sha256sum pwjournal1303 readgap1275 cacherace1279 wiredtrunc1282 faulttrunc1287 setsize1278 netunload1288 fatmkdir1283.sh
echo "== s3 cp x5 of obj430.bin (450887680 bytes, $WANT), default client, no ulimit change"
bad=0; cd /boot/home/w
for i in 1 2 3 4 5; do rm -f big.bin; t0=$(date +%s); out=$(aws s3 cp "$OBJ" big.bin --region us-east-2 --only-show-errors 2>&1); rc=$?; s=$(sha256sum big.bin 2>/dev/null | cut -d' ' -f1); t1=$(date +%s); r=MATCH; [ "$s" = "$WANT" ] || { r=DIFF; bad=$((bad+1)); }; echo "default copy $i rc=$rc $(stat -c %s big.bin 2>/dev/null || echo 0) bytes $((t1-t0))s ${s:-none} $r $(echo "$out" | grep -m1 -o 'AWS_ERROR[A-Z_]*')"; done
echo "default: $bad of 5 copies bad"; rm -f big.bin; cd /boot/home/t1219
echo "== setsize1278 /boot/home/t 5 64 0"; ./setsize1278 /boot/home/t 5 64 0 2>&1 | tail -4; echo "rc=$?"
echo "== fatmkdir1283.sh minimal"; sh ./fatmkdir1283.sh minimal 2>&1 | tail -3; echo "rc=$?"
echo "== netunload1288 30 4 (#1288 smoke)"; ./netunload1288 30 4 2>&1 | tail -3; echo "rc=$?"
echo PARTA-DONE
