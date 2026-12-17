# Usage: ARM=<trunk|fix|mutA|mutB>. Repacks haiku.hpkg with that kernel (method of graviton/evidence/1167), then
# re-prepares the uncached test files. Reboot the box afterwards.
set -e; export HOME=/boot/home; cd /boot/home/t1281
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg); echo "package: $P"
rm -rf rp && mkdir rp && package extract -C rp "$P"
cat kernel_arm64.$ARM > rp/kernel_arm64; sha256sum rp/kernel_arm64
package create -C rp ../haiku-new.hpkg >/dev/null && mv ../haiku-new.hpkg "$P"; rm -rf rp; sync
rm -f race.dat self.dat det.dat trunc.dat; ./cacherace1279 prep /boot/home/t1281 512; sync
echo "$ARM" > arm.txt; sync
echo REPACK-OK
