echo "== checkfs -c /boot (before)"; checkfs -c /boot 2>&1 | grep -E "nodes checked|not allocated|already set|could be freed|rror|orrupt"
# bake1217: #1146 (aws s3 cp CRT 5x), #1278 (setsize1278 mode 0), #1283 (fatmkdir minimal)
export HOME=/boot/home; mkdir -p /boot/home/t /boot/home/w; cd /boot/home/w
OBJ=s3://haikugravitonovenpipeline-workbucketf885502b-4hygknb3vxrw/hpkg-pool/rust_bin-1.100.0~nightly_787af2b8c-2-arm64.hpkg
WANT=2c31104c947863b09565cb43c3bf99072dc2d59119031cf7e470ca7c645c53fc
if ! command -v aws >/dev/null; then echo "== pkgman install aws_cli"; pkgman install -y aws_cli 2>&1 | tail -4; fi
echo "== aws"; command -v aws; aws --version 2>&1
echo "== s3 cp (default CRT client) x5 of $(basename $OBJ) ($WANT)"
bad=0
for i in 1 2 3 4 5; do rm -f big.hpkg; t0=$(date +%s); aws s3 cp "$OBJ" big.hpkg --region us-east-2 --only-show-errors; rc=$?; s=$(sha256sum big.hpkg | cut -d' ' -f1); t1=$(date +%s); r=MATCH; [ "$s" = "$WANT" ] || { r=DIFF; bad=$((bad+1)); }; echo "copy $i rc=$rc $(stat -c %s big.hpkg 2>/dev/null) bytes $((t1-t0))s $s $r"; done
echo "s3cp: $bad of 5 copies damaged"; rm -f big.hpkg
echo "== transfer client in effect"; echo "AWS_CONFIG_FILE=${AWS_CONFIG_FILE:-unset}"; ls -l $HOME/.aws/config 2>&1; tail -3 /boot/system/data/aws_cli/aws-config
aws s3 cp s3://haiku-graviton-668984504585-us-east-2/scratch/bake1217/setsize1278 ./setsize1278 --region us-east-2 --only-show-errors; chmod +x ./setsize1278
cp /path/to/graviton/scripts/fatmkdir1283.sh fatmkdir1283.sh  # inlined as base64 in the run; sha256sum fatmkdir1283.sh
echo "== setsize1278 /boot/home/t 5 64 0 (mode 0, BFile::SetSize, system libbe)"; sha256sum ./setsize1278; ./setsize1278 /boot/home/t 5 64 0; echo "rc=$?"
echo "== fatmkdir1283.sh minimal"; sh ./fatmkdir1283.sh minimal; echo "rc=$?"
sync; echo "== checkfs -c /boot (after)"; checkfs -c /boot 2>&1 | grep -E "nodes checked|not allocated|already set|could be freed|rror|orrupt"
echo TESTS-DONE
