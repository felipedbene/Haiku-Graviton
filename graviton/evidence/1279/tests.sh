# Runs one arm's tests after a fresh boot. Each result is appended to arm-<arm>.txt and synced, so a panic keeps what came before.
# FROM=<step> starts at that step (after a panic recovery).
export HOME=/boot/home; cd /boot/home/t1281
ARM=$(cat arm.txt); L=arm-$ARM.txt; FROM=${FROM:-1}
say() { echo "$*" >> $L; sync; }
run() { n=$1; shift; [ $n -lt $FROM ] && return; say "== [$n] $*"; "$@" >> $L 2>&1; say "   rc=$?"; }
[ $FROM -eq 1 ] && { : > $L; say "== arm $ARM, $(uname -v)"; say "$(sha256sum /boot/system/kernel_arm64)"; say "cpu: $(sysinfo -cpu | head -n 1)"; }
run 1 ./cacherace1279 self /boot/home/t1281 512
run 2 ./cacherace1279 shortcount /boot/home/t1281
run 3 ./cacherace1279 unmapped /boot/home/t1281 256
run 4 ./cacherace1279 truncate /boot/home/t1281 30 ${READERS:-4}
run 5 ./pwrite1146 /boot/home/t1281 30 16 64 256
run 6 ./pwrite1146 /boot/home/t1281 5 10 8 8192
run 7 ./cacherace1279 writers /boot/home/t1281 30 ${WRITERS:-8} 4
run 8 ./cacherace1279 racedet /boot/home/t1281 ${READERS:-16}
run 9 sh -c './readgap1275 /boot/home/t1281 5 512 2 2 2>/dev/null | tail -n 3'
say "ALL-DONE"
