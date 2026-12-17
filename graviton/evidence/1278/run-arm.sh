cd /boot/home/w
date -u
echo "== arm: $(cat arm.txt 2>/dev/null || echo C-stock)"
uname -v
echo "== running kernel file"; sha256sum /boot/system/kernel_arm64
sha256sum /boot/system/packages/haiku-r1*-arm64.hpkg
echo "== syslog: swap / resize lines, boot"; grep -a -i -E "swap|Failed to resize|panic" /var/log/syslog | tail -n 5; head -n 1 /var/log/syslog
echo "== swap"; ls -l /var/swap; grep -i -a "swap" /var/log/syslog | tail -n 5
echo "== setsize1278 all modes, system libbe"
./setsize1278 /boot/home/t 5 64 -1; echo "rc=$?"
echo "== setsize1278 mode 0 and 3, fix libbe (LIBRARY_PATH=libF)"
LIBRARY_PATH=/boot/home/w/libF:$LIBRARY_PATH ./setsize1278 /boot/home/t 5 64 0; echo "rc=$?"
LIBRARY_PATH=/boot/home/w/libF:$LIBRARY_PATH ./setsize1278 /boot/home/t 5 64 3; echo "rc=$?"
