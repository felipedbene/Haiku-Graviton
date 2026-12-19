set -e
cd /boot/home/w
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg)
[ -f haiku.orig.hpkg ] || cp "$P" haiku.orig.hpkg
rm -rf x && mkdir x
package extract -C x haiku.orig.hpkg
echo "== stock"; sha256sum x/kernel_arm64 x/add-ons/kernel/network/notifications
cat kernel_arm64 > x/kernel_arm64
cat notifications > x/add-ons/kernel/network/notifications
echo "== swapped"; sha256sum x/kernel_arm64 x/add-ons/kernel/network/notifications
package create -C x ../haiku-new.hpkg > /dev/null
mv ../haiku-new.hpkg "$P"; rm -rf x; sync
sha256sum "$P"
sync
python3 -c 'import subprocess; subprocess.Popen(["sh","-c","sleep 3; shutdown -r"], start_new_session=True)' 2>/dev/null || (sleep 3; shutdown -r) &
echo rebooting
