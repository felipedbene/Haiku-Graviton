#!/bin/sh
# sshdboot1123-check.sh <openssh hpkg> -- issue 1123 check on a fresh headless
# canonical box (drive it over SSM: installing the package removes
# openssh_debeos and its sshd launch path).
#
# Installs the green openssh package (answering the openssh_debeos conflict
# with solution 1), then checks that:
#   1. /boot/system/bin/sshd_boot.sh still exists afterwards, now owned by
#      the openssh package (before the fix the conflict uninstall deleted it).
#   2. The retained sshd_config no longer names PrintLastLog, and
#      `sshd -T` runs clean with no "Unsupported option" line.
#   3. sshd actually comes back: kill it, wait for launch_daemon to run the
#      boot script, and check port 22 answers.
# With --state-only, only the state checks run (no install, no kill).
hpkg="${1:?usage: $0 <openssh hpkg> | --state-only}"
boot=/boot/system/bin/sshd_boot.sh
cfg=/boot/system/settings/ssh/sshd_config

state() {
	echo "-- boot script"
	ls -la "$boot" 2>&1
	catattr SYS:PACKAGE_FILE "$boot" 2>&1
	echo "-- PrintLastLog"
	grep -n 'PrintLastLog' "$cfg" 2>&1 || echo "absent (good)"
	echo "-- sshd -T"
	/boot/system/bin/sshd -T -f "$cfg" 2>&1 | grep -i 'unsupported\|bad option' \
		|| echo "no unsupported options"
}

if [ "$hpkg" != --state-only ]; then
	echo "== before install"; state
	printf '1\ny\n' | pkgman install "$hpkg" 2>&1 | tail -6
fi
echo "== after install"; state

# 3. sshd restarts through the launch job.
if [ "$hpkg" != --state-only ]; then
	echo "== killing sshd"
	kill `cat /boot/system/var/sshd.pid 2>/dev/null` 2>/dev/null || killall sshd
	n=0
	while [ $n -lt 30 ]; do
		if ssh -o BatchMode=yes -o StrictHostKeyChecking=no localhost true \
				>/dev/null 2>&1; then
			echo "sshd restarted by launch job: yes"
			exit 0
		fi
		n=$((n+1)); sleep 2
	done
	echo "sshd restarted by launch job: NO"
	grep -i sshd /var/log/syslog | tail -5
	exit 1
fi
