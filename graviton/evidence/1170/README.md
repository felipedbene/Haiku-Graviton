# #1170 live test: `amazon_ssm_agent-3.3.3270.0-8` on pvre-monitor

Box `i-0d35e00f00cc03a3d` (pvre-monitor, Haiku hrev59996). The deploy was approved, and it is the only change made to the box.
Before the install, the box ran `amazon_ssm_agent-3.3.3270.0-7` (#1165). A copy of that hpkg is kept on the box for rollback at
`/boot/home/ssm-1170/rollback/amazon_ssm_agent-3.3.3270.0-7-arm64.hpkg` (sha256 `892604e2…7fd5c1`).
Files are prefixed `20261214T181333Z_i-0d35e00f00cc03a3d_`.

**T0 = 2026-12-14T18:16:39Z**: `start-associations-once` for both
`16d79f59-3367-4c02-b920-45405a8608d7` (Chronicle) and `bdd14515-575f-463a-b45a-aa74ce828157` (PVRE) after the install.

| step | time (UTC) | result |
|---|---|---|
| before (`-7`) | 18:13:33 | Online. Chronicle compliance item **NON_COMPLIANT**: its last run on this box (execution `57c97601`, 08:50) failed `InstallChronicleOnLinux` rc 127 (`python3: command not found`), while `InstallChronicleOnWindows` was skipped. The association summary is `Association` NON_COMPLIANT (1 C / 1 NC). PVRE is Success/COMPLIANT. `AWS:Application` = 58 (`before-aws.log`) |
| install | 18:15:35 | `pkgman install -y` of the local `-8` hpkg (`upgrade package amazon_ssm_agent-3.3.3270.0-7 to 3.3.3270.0-8`), then `launch_roster stop/start x-vnd.debeos-amazon-ssm-agent`. The installed `ssm-agent-worker` and `ssm-document-worker` match the build hashes (`install.log`) |
| online | 18:16:3x, 18:20:01 | PingStatus **Online**; PlatformType is still **Linux** and PlatformName is still Haiku |
| Chronicle run | 18:17:00 | execution `b957e626`, command `f27c0773`. On this box the target is **Success**: `InstallChronicleOnLinux` was **skipped** (`unsatisfied preconditions: "StringEquals": [platformType, Linux]`), and `InstallChronicleOnWindows` was skipped too. The other three targets of this account-wide association are Haiku boxes from other work (`m0-1162-*`, `f1161-nitro2`) still running older agents. They failed as before, so the association's overall status still reads Failed (`chronicle-run.log`) |
| compliance | 18:20:00 | Chronicle item **COMPLIANT**, PVRE item **COMPLIANT**; `Association` summary **COMPLIANT** (2 C / 0 NC) (`after-aws.log`) |
| PVRE run | 18:16:58 | association **Success**. `AWS:Application` = **58** at CaptureTime 18:16:44Z. The agent log shows `Gathered 58 Haiku packages for AWS:Application` |
| data syncs | 18:20:12, 18:20:14 | `AWSSupportPatchwork-…-Reporting` and `AccountGuardian-PVREReporting-DO-NOT-DELETE` both **Successful** |
| Run Command | 18:23:02 | `AWS-RunShellScript` `fbda0a94` **Success**, rc 0, output `uname -a` + `ok-1170` (`runcommand.log`) |
| Session Manager | 18:23:34–18:23:48 | `AWS-StartNonInteractiveCommand` (`uname -a`) printed the Haiku uname. A default shell session ran `echo … $(id -un)` -> `sm-shell-1170-ok baron` and exited cleanly. `describe-sessions` shows all four sessions Terminated (`session.log`) |
| packages | | `pkgman search --installed-only -D -a` before and after differ only in `amazon_ssm_agent` `-7` -> `-8` (`pkg-diff.txt`) |
| left alone | | tags, IAM and instance state were not touched |

Agent log notes (`agent-log.log`):
- `errors.log` went from 85 to 87 lines. Both new lines are `NonInteractiveCommands … exit status 1` from two malformed test commands I sent: the first session's stdin was `/dev/null`, and in the second `uname` was passed `-- ';'`. The command itself failed, not the agent.
- Each `NonInteractiveCommands` session logs `WARN … error occurred while closing ipcFile, invalid argument`. This log (from 2026-12-13) shows no earlier `NonInteractiveCommands` session, so there is no `-7` baseline to compare. This PR does not touch session code, and every session worked.

**Rollback:** `pkgman install -y /boot/home/ssm-1170/rollback/amazon_ssm_agent-3.3.3270.0-7-arm64.hpkg`, then
`launch_roster stop/start x-vnd.debeos-amazon-ssm-agent`. It was not needed.
