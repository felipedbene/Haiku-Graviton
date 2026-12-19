# bake1219: functional checks on a candidate box (read-only part first)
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
echo "== remote desktop (#1311/#1312): remote_broker / app_server processes"; ps | grep -iE "remote|app_server" | grep -v grep
echo "== app_server crash reports"; ls -l /boot/home/Desktop/*app_server* /boot/system/var/log/*debug* 2>/dev/null; grep -ciE "app_server.*(crash|debug_server|segment)" /var/log/syslog 2>/dev/null
echo "== syslog stack loads this boot (#1288)"; grep -c "rxdiag-1 receive drop attribution active" /var/log/syslog 2>/dev/null; grep -n "Welcome to kernel\|rxdiag-1" /var/log/syslog 2>/dev/null | tail -5
echo FUNC-DONE
