# hunt1288 round 2: the bake1218b part B test set, run once before the reboot loop (detached with nohup).
# Same commands as bake-20261218b/box-long.sh minus faulttrunc1287 (not in the 12-18 hang's run before boot 2).
S=s3://haiku-graviton-668984504585-us-east-2/scratch/hunt1288b
export HOME=/boot/home; mkdir -p /boot/home/t1288b/out /boot/home/t1288b/d; cd /boot/home/t1288b; D=/boot/home/t1288b/d; O=out/long.txt
for t in pwjournal1303 readgap1275 cacherace1279 wiredtrunc1282; do aws s3 cp --only-show-errors --region us-east-2 $S/bin/$t ./$t; chmod +x ./$t; done
run() { n=$1; shift; echo "## $n start $(date +%s) $(date -u +%T): $*" >> $O; sh -c "$*" >> $O 2>&1; echo "## $n end $(date +%s) rc=$?" >> $O; }
echo "## box $(uname -a) kernel $(sha256sum /boot/system/kernel_arm64 | cut -c1-16)" > $O
sha256sum pwjournal1303 readgap1275 cacherace1279 wiredtrunc1282 >> $O
run pwjournal1303 "./pwjournal1303 $D 15 2048 8 8 0 0 1 2>&1 | tail -n 20"
for m in 0 1 2 3 4 5 6 8; do run rg$m "./readgap1275 $D 5 256 2 $m 1024 2>&1 | grep -v '^LEAK at' | grep -v '^BAD WORD' | tail -n 4"; done
run cacherace1279-unmapped "./cacherace1279 unmapped $D 256 2>&1 | tail -n 4"
run wiredtrunc1282-sem "./wiredtrunc1282 sem $D 20 2>&1 | tail -n 3"
run wiredtrunc1282-mlock "./wiredtrunc1282 mlock $D 300 2>&1 | tail -n 3"
rm -rf $D/*; sync
run checkfs-after "checkfs -c /boot 2>&1 | tail -n 14"
echo ALL-DONE >> $O
