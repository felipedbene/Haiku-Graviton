set -e
ARM=__ARM__
cd /boot/home/w
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg)
rm -rf x && mkdir x
package extract -C x haiku.orig.hpkg
cat arms/$ARM/kernel_arm64 > x/kernel_arm64
sha256sum x/kernel_arm64 arms/$ARM/kernel_arm64
package create -C x ../haiku-new.hpkg > /dev/null
mv ../haiku-new.hpkg "$P"; rm -rf x; sync
sha256sum "$P"
echo "$ARM" > arm.txt
if [ "__RMSWAP__" = yes ]; then rm -f /var/swap; echo "removed /var/swap"; fi
sync
date -u +%s > reboot-at.txt; date -u
python3 -c 'import subprocess; subprocess.Popen(["sh","-c","sleep 3; shutdown -r"], start_new_session=True)' 2>/dev/null || (sleep 3; shutdown -r) &
echo rebooting
