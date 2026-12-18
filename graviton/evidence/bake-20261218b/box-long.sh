# bake1218b part B, started detached (nohup) so it outlives the SSM command:
# #1303 pwjournal1303, #1275 readgap1275 modes 0-6 and 8 (no evict hook), #1279 cacherace1279 unmapped,
# #1282 wiredtrunc1282 sem and mlock, #1287 faulttrunc1287 cold (FCOLD=1), full checkfs after.
# Output: /boot/home/t1218b/out/long.txt, one "## <test> start/end rc" pair per test, "ALL-DONE" at the end.
export HOME=/boot/home; cd /boot/home/t1218b; D=/boot/home/t1218b/d; O=out/long.txt
F() { grep -v "^LEAK at\|^BAD WORD" | tail -n ${1:-4}; }
run() { n=$1; shift; echo "## $n start $(date +%s) $(date -u +%T): $*" >> $O; sh -c "$*" >> $O 2>&1; echo "## $n end $(date +%s) rc=$?" >> $O; }
echo "## box $(uname -a) kernel $(sha256sum /boot/system/kernel_arm64 | cut -c1-16)" > $O
run pwjournal1303 "./pwjournal1303 $D 15 2048 8 8 0 0 1 2>&1 | tail -n 20"
for m in 0 1 2 3 4 5 6 8; do run rg$m "./readgap1275 $D 5 256 2 $m 1024 2>&1 | grep -v '^LEAK at' | grep -v '^BAD WORD' | tail -n 4"; done
run cacherace1279-unmapped "./cacherace1279 unmapped $D 256 2>&1 | tail -n 4"
run wiredtrunc1282-sem "./wiredtrunc1282 sem $D 20 2>&1 | tail -n 3"
run wiredtrunc1282-mlock "./wiredtrunc1282 mlock $D 300 2>&1 | tail -n 3"
[ -n "$FCOLD" ] && run faulttrunc1287-cold "./faulttrunc1287 cold $D 3 256 3072 2>&1 | tail -n 6"
rm -rf $D/*; sync
run checkfs-after "checkfs -c /boot 2>&1"
echo ALL-DONE >> $O
