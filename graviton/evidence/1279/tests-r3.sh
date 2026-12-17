# Runs one arm's self tests after a fresh boot; each self.dat copy is uncached. Results go to arm-<arm>.txt, synced per step.
export HOME=/boot/home; cd /boot/home/t1281
ARM=$(cat arm.txt); L=arm-$ARM.txt; FROM=${FROM:-1}
say() { echo "$*" >> $L; sync; }
run() { n=$1; shift; [ $n -lt $FROM ] && return; say "== [$n] $*"; "$@" >> $L 2>&1; say "   rc=$?"; }
[ $FROM -eq 1 ] && { : > $L; say "== arm $ARM, $(uname -v)"; say "$(sha256sum /boot/system/kernel_arm64)"; say "cpu: $(sysinfo -cpu | head -n 1)"; }
run 1 ./cacherace1279 self /boot/home/t1281/s128 512 128
run 2 ./cacherace1279 self /boot/home/t1281/s1024 512 1024
run 3 ./cacherace1279 self /boot/home/t1281/s300 512 300
say "ALL-DONE"
