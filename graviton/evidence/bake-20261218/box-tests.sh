# bake1218 part A: aws-cli s3 cp x5 (default CRT, ulimit -n 4096, classic), #1278, #1283, full checkfs before.
# Run with ssm-run; BOX=<label> set by the caller.
export HOME=/boot/home; mkdir -p /boot/home/t /boot/home/w /boot/home/t1218/d /boot/home/t1218/out; cd /boot/home/t1218
S=s3://haiku-graviton-668984504585-us-east-2/scratch/bake1218
OBJ=s3://haikugravitonovenpipeline-workbucketf885502b-4hygknb3vxrw/hpkg-pool/rust_bin-1.100.0~nightly_787af2b8c-2-arm64.hpkg
WANT=2c31104c947863b09565cb43c3bf99072dc2d59119031cf7e470ca7c645c53fc
printf '[default]\ns3 =\n  preferred_transfer_client = classic\n' > /boot/home/classic.cfg
echo "== $(date -u +%FT%TZ) $BOX kernel $(sha256sum /boot/system/kernel_arm64 | cut -c1-16) bfs $(sha256sum /boot/system/add-ons/kernel/file_systems/bfs | cut -c1-16)"
echo "== checkfs -c /boot (before, full output)"; checkfs -c /boot 2>&1
if ! command -v aws >/dev/null; then echo "== pkgman install aws_cli"; pkgman install -y aws_cli 2>&1 | tail -3; fi
echo "== aws"; command -v aws; aws --version 2>&1; echo "AWS_CONFIG_FILE=${AWS_CONFIG_FILE:-unset}"; ls -l $HOME/.aws/config 2>&1; tail -3 /boot/system/data/aws_cli/aws-config; echo "ulimit -n $(ulimit -n)"
echo "== fetch test binaries (classic client)"
for t in pwjournal1303 readgap1275 cacherace1279 wiredtrunc1282 faulttrunc1287 setsize1278; do AWS_CONFIG_FILE=/boot/home/classic.cfg aws s3 cp --only-show-errors --region us-east-2 $S/bin/$t ./$t; chmod +x ./$t; done
AWS_CONFIG_FILE=/boot/home/classic.cfg aws s3 cp --only-show-errors --region us-east-2 $S/src/fatmkdir1283.sh ./fatmkdir1283.sh
sha256sum pwjournal1303 readgap1275 cacherace1279 wiredtrunc1282 faulttrunc1287 setsize1278 fatmkdir1283.sh
cp5() { # label, then env/ulimit prefix applied in a subshell
  lab=$1; bad=0; cd /boot/home/w
  for i in 1 2 3 4 5; do rm -f big.hpkg; t0=$(date +%s); out=$(eval "$2 aws s3 cp \"$OBJ\" big.hpkg --region us-east-2 --only-show-errors" 2>&1); rc=$?; s=$(sha256sum big.hpkg 2>/dev/null | cut -d' ' -f1); t1=$(date +%s); r=MATCH; [ "$s" = "$WANT" ] || { r=DIFF; bad=$((bad+1)); }; echo "$lab copy $i rc=$rc $(stat -c %s big.hpkg 2>/dev/null || echo 0) bytes $((t1-t0))s ${s:-none} $r $(echo "$out" | grep -m1 -o 'AWS_ERROR[A-Z_]*')"; done
  echo "$lab: $bad of 5 copies bad"; rm -f big.hpkg; cd /boot/home/t1218
}
echo "== s3 cp x5 of $(basename $OBJ) ($WANT)"
cp5 default ""
cp5 crt-nofile4096 "ulimit -n 4096;"
cp5 classic "AWS_CONFIG_FILE=/boot/home/classic.cfg"
echo "== setsize1278 /boot/home/t 5 64 0"; ./setsize1278 /boot/home/t 5 64 0 2>&1 | tail -4; echo "rc=$?"
echo "== fatmkdir1283.sh minimal"; sh ./fatmkdir1283.sh minimal 2>&1 | tail -3; echo "rc=$?"
echo PARTA-DONE
