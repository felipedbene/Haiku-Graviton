export PATH=/boot/home/config/non-packaged/bin:/boot/home/config/bin:/boot/system/non-packaged/bin:/bin:/boot/system/bin
cd /boot/home/t; mkdir -p /tmp/m1141
R=$(diskimage register ${IMAGE:-clean.raw}); DD=$(echo "$R" | grep -o "/dev/disk/virtual/files/[0-9]*")
mount -ro $DD/1 /tmp/m1141 || exit 1
F=/tmp/m1141/system/packages/zlib-1.3.2-1-arm64.hpkg; ls -la $F
echo "--- first pass, fresh mount"
for bs in 512 1024 2048 4096 8192 16384 32768 65536 131072 1048576; do printf "dd bs=%-8s " $bs; dd if=$F of=/dev/null bs=$bs 2>&1 | tail -1; done
echo "--- raw device reads"
for bs in 512 4096 8192 65536 1048576; do printf "dd raw bs=%-8s " $bs; dd if=$DD/raw of=/dev/null bs=$bs count=64 skip=1000 2>&1 | tail -1; done
for bs in 512 4096 8192 65536 1048576; do printf "dd part1 bs=%-8s " $bs; dd if=$DD/1 of=/dev/null bs=$bs count=64 skip=1000 2>&1 | tail -1; done
echo "--- second pass on all"
n=0; bad=0; for p in /tmp/m1141/system/packages/*.hpkg; do n=$((n+1)); cp "$p" /boot/home/t/pk.tmp 2>/dev/null || bad=$((bad+1)); done; echo "cp: $bad of $n failed"
unmount /tmp/m1141; diskimage unregister $DD/raw
