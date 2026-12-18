# ARM=<T|A|B|L|M1|M2|M3|M4>: put that kernel in the haiku package (method of graviton/evidence/1279/repack.sh). Reboot afterwards.
set -e; export HOME=/boot/home; cd /boot/home/t1282
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg); echo "package: $P"
rm -rf rp && mkdir rp && package extract -C rp "$P"
cat kernel_arm64.$ARM > rp/kernel_arm64; sha256sum rp/kernel_arm64
package create -C rp ../haiku-new.hpkg >/dev/null && mv ../haiku-new.hpkg "$P"; rm -rf rp; sync
echo "$ARM" > arm.txt; sync
echo REPACK-OK
