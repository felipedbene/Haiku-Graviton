# Pass 2: kernel ARM plus the trunk bfs (origin/graviton ecea28340e, which has #1271), method of graviton/evidence/1167.
set -e; export HOME=/boot/home; cd /boot/home/t1281
[ -f bfs.trunk ] || curl -sS -f -o bfs.trunk '<presigned-url-redacted>'
echo "ad4b0872ec55eadf365f632a2fe756a076f91dd0c01137c868a2b0c401e15982  bfs.trunk" | sha256sum -c
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg); echo "package: $P"
rm -rf rp && mkdir rp && package extract -C rp "$P"
cat kernel_arm64.$ARM > rp/kernel_arm64; cat bfs.trunk > rp/add-ons/kernel/file_systems/bfs
sha256sum rp/kernel_arm64 rp/add-ons/kernel/file_systems/bfs
package create -C rp ../haiku-new.hpkg >/dev/null && mv ../haiku-new.hpkg "$P"; rm -rf rp; sync
echo "$ARM-bfs" > arm.txt; sync
echo REPACK-OK
