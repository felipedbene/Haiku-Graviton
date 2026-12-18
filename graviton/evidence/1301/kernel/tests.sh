# #1301 kernel acceptance, run in the SSM shell after booting an arm (repack.sh + reboot).
# Needs ACCOUNT_ID set (staging bucket haiku-graviton-<ACCOUNT_ID>-us-east-2). The run had the id inline; only that changed.
# BIG=1 also runs the aws_cli 5/5 430 MB copies (metal).
export HOME=/boot/home PATH=/boot/system/bin:/bin:$PATH; cd /boot/home/t1301
echo "== arm $(cat arm.txt) box $(sysinfo -cpu | head -1) kernel build $(uname -v)"
P=$(ls /boot/system/packages/haiku-r1*-arm64.hpkg); rm -rf rk && mkdir rk && package extract -C rk "$P" kernel_arm64 2>/dev/null; sha256sum rk/kernel_arm64; rm -rf rk
echo "== SSM shell (uid $(id -u)): ulimit -n $(ulimit -n) -Hn $(ulimit -Hn)"
echo "== non-root shell (uid 999 via asuser1301):"
./asuser1301 999 /bin/sh -c 'echo "  uid $(id -u) ulimit -n $(ulimit -n) -Hn $(ulimit -Hn)"; (ulimit -n 8192 && echo "  soft raise to hard 8192: OK $(ulimit -n)") || echo "  soft raise to 8192: FAILED"; (ulimit -Hn 9000 2>/dev/null && echo "  hard raise: ALLOWED (unexpected)") || echo "  hard raise above 8192: denied (expected)"'
(ulimit -Hn 2048 && ulimit -Hn 8192 && ulimit -n 8192 && echo "== root: lower hard to 2048, raise back to 8192, soft 8192: OK") || echo "== root raise: FAILED"
echo "== fdmax (default limit)"; ./fdmax1301
echo "== fdmax as uid 999"; ./asuser1301 999 ./fdmax1301
for r in 1 2 3; do ./forkexec1301 10000; done
for r in 1 2 3; do python3 -c '
import subprocess, time
t = time.monotonic()
for i in range(1000):
	subprocess.run(["/bin/true"])
d = time.monotonic() - t
print("python subprocess.run n=1000 total %.3f s per %.1f us" % (d, d * 1e6 / 1000))
'; done
echo "== kernel team (listarea 1)"
listarea 1 | head -n 1
listarea 1 | grep -E "heap|slab" | awk '{n++; r+=strtonum("0x"$(NF-5))} END {printf "  heap+slab areas %d alloc. %d KiB\n", n, r/1024}'
echo "== teams $(ps 2>/dev/null | grep -c '^/' ) ; sysinfo -mem 2>/dev/null"; vmstat 2>/dev/null | head -n 4
if [ "$BIG" = 1 ]; then
	echo "== aws_cli $(ls /boot/system/packages | grep aws_cli) at the default limit (no ulimit)"
	B=s3://haiku-graviton-${ACCOUNT_ID:?set ACCOUNT_ID}-us-east-2/s1301k/big-$(cat arm.txt)-$$
	[ -f big430.bin ] || dd if=/dev/urandom of=big430.bin bs=1048576 count=430 2>/dev/null
	S=$(sha256sum big430.bin | cut -d' ' -f1); echo "  src sha256 $S"
	up=0; down=0
	for i in 1 2 3 4 5; do
		aws s3 cp --only-show-errors big430.bin $B-$i > cp.log 2>&1 && up=$((up+1)) || { echo "  up $i FAILED: $(tail -n 2 cp.log | tr '\n' ' ')"; continue; }
		rm -f got.bin
		aws s3 cp --only-show-errors $B-$i got.bin > cp.log 2>&1 || { echo "  down $i FAILED: $(tail -n 2 cp.log | tr '\n' ' ')"; continue; }
		G=$(sha256sum got.bin | cut -d' ' -f1); [ "$G" = "$S" ] && down=$((down+1)) || echo "  down $i sha MISMATCH $G"
		aws s3 rm --only-show-errors $B-$i
	done
	rm -f got.bin
	echo "  aws s3 cp 430 MB: up $up/5, down+sha256 match $down/5"
fi
echo "== checkfs -c /boot"; checkfs -c /boot 2>&1 | grep -v "^[[:space:]]*$"
echo TESTS-DONE
