# 4 concurrent loops of aws s3 cp (CRT) of the two ~35 MB pool packages, every copy checked against the pool sha256
printf "[default]\ns3 =\n    preferred_transfer_client = classic\n" > /boot/home/t/classic.cfg; export AWS_CONFIG_FILE=/boot/home/t/classic.cfg
export HOME=/boot/home; cd /boot/home/t; N=${N:-25}; rm -f stop
# dirty-page pressure, as on a bake builder syncing ~500 MB of pool right after boot
( while [ ! -f stop ]; do dd if=/dev/zero of=pressure bs=1048576 count=4096 2>/dev/null; rm -f pressure; done ) &
P=$!
loop() {
  f=$1; want=$(grep "  $f$" pool.sha256 | cut -d' ' -f1); bad=0
  for i in $(seq 1 $N); do
    rm -f c$2.hpkg; aws s3 cp s3://haikugravitonovenpipeline-workbucketf885502b-4hygknb3vxrw/hpkg-pool/$f c$2.hpkg --region us-east-2 --only-show-errors
    s=$(sha256sum c$2.hpkg | cut -d' ' -f1)
    if [ "$s" != "$want" ]; then bad=$((bad+1)); cp c$2.hpkg bad-$2-$i.hpkg; echo "loop $2 copy $i of $f: sha $s"; fi
  done
  echo "loop $2 ($f): $bad of $N copies damaged"
}
loop amazon_ssm_agent-3.3.3270.0-11-arm64.hpkg 1 > l1.txt 2>&1 & A1=$!
loop amazon_ssm_agent-3.3.3270.0-11-arm64.hpkg 2 > l2.txt 2>&1 & A2=$!
loop aws_cli-2.44.0-3-arm64.hpkg 3 > l3.txt 2>&1 & A3=$!
loop aws_cli-2.44.0-3-arm64.hpkg 4 > l4.txt 2>&1 & A4=$!
wait $A1 $A2 $A3 $A4; touch stop; wait $P; rm -f stop pressure; cat l1.txt l2.txt l3.txt l4.txt
for b in bad-*.hpkg; do [ -f "$b" ] || continue; python3 -c "
import sys
d=open(sys.argv[1],'rb').read(); M=1<<20; runs=[]; i=0
while i < len(d):
  b=d[i:i+M]
  if b.count(0)==len(b):
    j=i
    while j < len(d) and d[j:j+M].count(0)==len(d[j:j+M]): j+=M
    runs.append((i,min(j,len(d))-i)); i=j
  else: i+=M
print(sys.argv[1], 'zero runs >=1MiB (offset, length):', runs)" $b; done
