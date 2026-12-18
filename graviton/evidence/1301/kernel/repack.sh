# Usage: ARM=<trunk|fix|stock> sh repack.sh. Repacks the pristine haiku.hpkg (haiku-stock.hpkg,
# copied by setup.sh before any change) with kernel_arm64.$ARM, method of graviton/evidence/1279.
# Reboot afterwards.
set -e; export HOME=/boot/home PATH=/boot/system/bin:/bin:$PATH; cd /boot/home/t1301
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg); echo "package: $P"
rm -rf rp && mkdir rp && package extract -C rp haiku-stock.hpkg
cat kernel_arm64.$ARM > rp/kernel_arm64; sha256sum rp/kernel_arm64
package create -C rp ../haiku-new.hpkg >/dev/null && mv ../haiku-new.hpkg "$P"; rm -rf rp; sync
echo "$ARM" > arm.txt; sync
echo REPACK-OK
