# Evidence for #1172 (PR #1175)

IORT dumps from Amazon Linux (`*_linux-reference_iort.log`) and the DeBeOS
acceptance runs of PR #1175 head `4a8b01955d` on c7g.large, c8g.large,
c9g.large, c7g.metal and c8g.metal-24xl (`*_haiku-4a8b01955d_*`).
`graviton/scripts/haiku-iort-selftest` reads the IORT dumps.

## Notes on the logs (#1180 item 6)

- **c7g.large `== cpus` prints `0`.** That is the probe, not the box. The
  acceptance script (SSM command `b9308ae2-c486-41a5-ba1c-1b3131cef326`)
  counted CPUs with `sysinfo -cpu | grep -ciE "^CPU #"`. DeBeOS arm64
  `sysinfo -cpu` prints one summary line, `2 ARM Neoverse-V1, ...`, and no
  `CPU #` lines, so the count was 0. The other four logs came from a later
  probe that prints the line itself (`sysinfo -cpu | head -1`, e.g. SSM
  command `d70ff612-dc27-462b-a6d7-3e29ff6947a2` on c9g.large).
  The c7g.large had 2 CPUs. Its own acceptance log
  shows `lpis enabled on 2 redistributor(s)` and `2 collection(s)`. A
  `sysinfo -cpu` run 23 s later on the same boot prints `2 ARM Neoverse-V1`:
  `20261214T203059Z_i-059122ed6b245699a_c7g.large_haiku-4a8b01955d_cpus.log`.
- **No log quotes SSM `Online`.** The SSM ping status was never captured.
  It cannot be recovered now, because SSM drops a terminated node from
  `describe-instance-information`. What SSM still records is that the agent
  on each box ran commands and returned their output: see
  `20261216T181609Z_ssm-command-history.txt` (`Success` invocations
  between 20:25Z and 20:37Z on 2026-12-14 for all five boxes). That shows the
  agent worked; it is not a quoted `PingStatus Online`. The file's 10 `Failed`
  rows are not agent failures (read back with `get-command-invocation` and
  `list-command-invocations --details` on 2026-12-16). Five, one per box, are
  the acceptance probe: its last line runs `uptime`, which DeBeOS does not
  ship, so it exits 127 after every earlier section has printed. The other
  five are the account's `EpoxyChronicleInstallationDocument` association
  (`InstallChronicleOnLinux`: `/root/.chronicle` cannot be written and there
  is no `python3`). Command `c047716b` targeted two boxes, so it appears
  twice. The next acceptance
  run should quote `describe-instance-information` `PingStatus` verbatim.
