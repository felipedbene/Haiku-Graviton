# TOK=<unique id> WD=<watchdog s> then: run "$CMD" once (a re-delivered SSM command is a no-op) under wdog1282, output in out/$TOK.txt.
export HOME=/boot/home; cd /boot/home/t1282; mkdir -p done out
[ -e done/$TOK ] && { echo "SKIP $TOK already ran"; exit 0; }
touch done/$TOK; sync
rm -rf d; mkdir d; sync
{ echo "arm $(cat arm.txt) kernel $(sha256sum /boot/system/kernel_arm64 | cut -c1-16) cmd: $CMD"; ./anonsan1282 pages; } > out/$TOK.txt; sync
./wdog1282 $WD $TOK $CMD >> out/$TOK.txt 2>&1; echo "RC $?" >> out/$TOK.txt
./anonsan1282 pages >> out/$TOK.txt
rm -rf d; sync; cat out/$TOK.txt
