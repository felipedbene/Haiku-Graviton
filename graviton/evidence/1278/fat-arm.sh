cd /boot/home/w
date -u
echo "== arm: $(cat arm.txt)"; sha256sum /boot/system/kernel_arm64
for d in /dev/disk/virtual/files/*/raw; do [ -e "$d" ] && diskimage unregister "$d" >/dev/null 2>&1; done; rm -rf /fat1278
rm -f fat.img; dd if=/dev/zero of=fat.img bs=1048576 count=512 2>/dev/null
dev=$(diskimage register fat.img 2>&1); echo "$dev"
raw=$(echo "$dev" | grep -o '/dev/[^ "]*' | head -1)
[ -n "$raw" ] || raw=$(ls -d /dev/disk/virtual/files/*/raw | tail -1)
echo "raw=$raw"
mkfs -t fat -q "$raw" fat1278 2>&1 | tail -n 2 || true
mkdir -p /fat1278; mount -t fat "$raw" /fat1278 && df -k /fat1278 | tail -1
for m in 1 2 0 3 1; do ./setsize1278 /fat1278 3 64 $m; echo "mode $m rc=$?"; done
unmount /fat1278; diskimage unregister "$raw" 2>&1 | tail -n 1
