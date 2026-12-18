# setup.sh -- fetch the arms and the tests, check them, build the tests on the box.
set -e; export HOME=/boot/home; mkdir -p /boot/home/t1275; cd /boot/home/t1275
pkgman install -y gcc binutils curl haiku_devel > pkgman.log 2>&1 || { tail -n 20 pkgman.log; exit 1; }
rm -rf pkg
FETCH_HERE
(cd pkg && sha256sum -c SHA256SUMS)
cp pkg/appdiag.sh .   # every append step in steps.sh runs through it
for t in readgap1275 cacherace1279 abortgrow1275 preadbench1275 pwrite1146; do
	cc -O2 -Wall -o $t pkg/$t.c -lpthread
done
ls -la; uname -a; sysinfo -cpu | head -n 2; sysinfo -mem 2>/dev/null | head -n 3
echo SETUP-OK
