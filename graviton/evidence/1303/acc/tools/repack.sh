# ARM=<T|F|M|X> K=<kernel arm> BF=<bfs arm>: put that kernel and bfs in the haiku package, then reboot.
set -e; export HOME=/boot/home; cd /boot/home/t1303
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg); echo "package: $P"
rm -rf rp && mkdir rp && package extract -C rp "$P"
cat pkg/kernel-$K > rp/kernel_arm64; cat pkg/bfs-$BF > rp/add-ons/kernel/file_systems/bfs
sha256sum rp/kernel_arm64 rp/add-ons/kernel/file_systems/bfs
package create -C rp ../haiku-new.hpkg >/dev/null && mv ../haiku-new.hpkg "$P"; rm -rf rp; sync
echo "$ARM" > arm.txt; sync
echo REPACK-OK
