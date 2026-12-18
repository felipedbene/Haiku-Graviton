set -e; export HOME=/boot/home; mkdir -p /boot/home/t1303; cd /boot/home/t1303
which gcc >/dev/null 2>&1 || pkgman install -y gcc binutils haiku_devel > pkgman.log 2>&1 || { tail -n 20 pkgman.log; exit 1; }
rm -rf pkg
FETCH_HERE
(cd pkg && sha256sum -c SHA256SUMS | grep -v ': OK$' || true)
for t in pwjournal1303 rmvnode1303 wiredtrunc1282 orphan1282 faulttrunc1287 readgap1275 cacherace1279 pwrite1146; do
	cc -O2 -Wall -o $t pkg/$t.c -lpthread
done
cp pkg/appdiag.sh pkg/unmount1303.sh .
ls; uname -a; sysinfo -mem 2>/dev/null | head -n 2
echo SETUP-OK
