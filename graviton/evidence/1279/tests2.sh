export HOME=/boot/home; cd /boot/home/t1281
ARM=$(cat arm.txt); L=arm-$ARM.txt; FROM=${FROM:-1}
say() { echo "$*" >> $L; sync; }
run() { n=$1; shift; [ $n -lt $FROM ] && return; say "== [$n] $*"; "$@" >> $L 2>&1; say "   rc=$?"; }
[ $FROM -eq 1 ] && { : > $L; say "== arm $ARM, $(uname -v)"; say "$(sha256sum /boot/system/kernel_arm64 /boot/system/add-ons/kernel/file_systems/bfs)"; say "cpu: $(sysinfo -cpu | head -n 1)"; }
run 1 sh -c './pwrite1146 /boot/home/t1281 30 16 64 256 | tail -n 1'
run 2 sh -c './pwrite1146 /boot/home/t1281 5 10 8 8192 | tail -n 1'
run 3 sh -c './readgap1275 /boot/home/t1281 20 64 2 2 2>/dev/null | tail -n 1'
run 4 sh -c './readgap1275 /boot/home/t1281 5 512 2 2 2>/dev/null | tail -n 1'
run 5 ./cacherace1279 racedet /boot/home/t1281 ${READERS:-16}
say "ALL-DONE"
