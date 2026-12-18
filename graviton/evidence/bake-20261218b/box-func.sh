# bake1218b: functional checks on a candidate box (read-only part first)
export HOME=/boot/home
echo "== $(date -u +%FT%TZ) box"; uname -a; sysinfo 2>/dev/null | grep -m2 -iE 'cpu|processors'
echo "== /boot/system/packages"; ls /boot/system/packages
echo "== pkgman list amazon_ssm_agent"; pkgman search -i -D amazon_ssm_agent 2>&1 | tail -3
echo "== sshd"; ps | grep -E 'sshd' | grep -v grep
echo "== ssm agent procs"; ps | grep -iE 'amazon-ssm|ssm-agent-worker' | grep -v grep
echo "== image hpkg sha256"; sha256sum /boot/system/packages/*.hpkg
echo "== kernel"; sha256sum /boot/system/kernel_arm64 2>/dev/null; listimage 1 2>/dev/null | grep -E ' bfs| kernel_arm64' | head
echo "== df"; df -h /boot 2>/dev/null || df /boot
echo "== checkfs -c /boot"; checkfs -c /boot 2>&1 | tail -8
echo FUNC-DONE
