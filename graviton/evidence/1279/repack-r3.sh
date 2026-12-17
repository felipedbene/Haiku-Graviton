# Usage: ARM=<trunk|fix|mutC>. Repacks haiku.hpkg with that kernel (method of graviton/evidence/1167), then
# prepares three uncached 512 MiB self.dat copies, one per write size. Reboot the box afterwards.
set -e; export HOME=/boot/home; cd /boot/home/t1281
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg); echo "package: $P"
rm -rf rp && mkdir rp && package extract -C rp "$P"
cat kernel_arm64.$ARM > rp/kernel_arm64; sha256sum rp/kernel_arm64
package create -C rp ../haiku-new.hpkg >/dev/null && mv ../haiku-new.hpkg "$P"; rm -rf rp; sync
for k in 128 1024 300; do rm -rf s$k; mkdir s$k; ./cacherace1279 prep /boot/home/t1281/s$k 512 >/dev/null; rm -f s$k/race.dat s$k/det.dat s$k/trunc.dat; done; sync
echo "$ARM" > arm.txt; sync
echo REPACK-OK
