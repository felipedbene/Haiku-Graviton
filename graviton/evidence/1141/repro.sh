export PATH=/boot/home/config/non-packaged/bin:/boot/home/config/bin:/boot/system/non-packaged/bin:/bin:/boot/system/bin
cd /boot/home/t; mkdir -p /tmp/m1141
R=$(diskimage register ${IMAGE:-clean.raw}); echo "$R"; DD=$(echo "$R" | grep -o "/dev/disk/virtual/files/[0-9]*")
ls $DD
for p in $DD/*; do [ "$p" = "$DD/raw" ] && continue; mount -ro $p /tmp/m1141 2>/dev/null && [ -d /tmp/m1141/system/packages ] && { echo "mounted $p"; break; }; unmount /tmp/m1141 2>/dev/null; done
F=$(ls /tmp/m1141/system/packages/amazon_ssm_agent-*.hpkg); ls -la $F
for bs in 4096 16384 65536 262144 1048576 4194304; do printf "dd bs=%-8s " $bs; dd if=$F of=/dev/null bs=$bs 2>&1 | tail -1; done
package list $F > /dev/null; echo "package list rc=$?"
python3 -c "import sys; d=open(sys.argv[1],'rb').read(); print('python read', len(d))" $F
n=0; bad=0; for p in /tmp/m1141/system/packages/*.hpkg; do n=$((n+1)); cp "$p" /boot/home/t/pk.tmp 2>/tmp/cperr || { bad=$((bad+1)); echo "cp failed: $p: $(cat /tmp/cperr)"; }; done; echo "cp: $bad of $n failed"
tail -c 200000 /var/log/syslog | grep -iE "bad address|vm_page_fault|busy" | tail -8 | cut -c1-240
unmount /tmp/m1141; diskimage unregister $DD/raw
