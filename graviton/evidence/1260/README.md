# #1260 live acceptance: `AmazonCloudWatch-ManageAgent` runs its Linux step with `amazon_ssm_agent-3.3.3270.0-11`

Box `i-04e16cc7c8df81191` (`cw1205-accept`), us-east-2, 2026-12-16 15:05-16:02Z, terminated afterwards.
- Launched with `haiku-launch --ami ami-02db26ca181636cd2` (the AMI tagged `canonical=true` that day, `haiku-canonical check`), so it carries the Patch Group tag.
- The image shipped `amazon_ssm_agent-3.3.3270.0-10`.
- The `-11` hpkg came from `staging/ssm-agent/`, sha256 `425b6e420c8fac2e27e2d1ff68ad626fa01ff56e3ba547f0a091c2c5c44a6a6b`. `haiku-hpkg-provenance check-pool --package amazon_ssm_agent` against trunk `36f82702a7` printed `ok … built from this tree's source (sha256:065d4a6e…)`.
- It was installed by hand with `pkgman install`. Nothing was published and no bake pool was touched.

The CloudWatch agent side (hpkg, StatsD, logs, reboot, `DeBeOS/Host`) is in `../1205/README.md`.
Files are prefixed `20261216T1505Z_i-04e16cc7c8df81191_`.

| check | result | evidence |
|---|---|---|
| before, `-10` | `AmazonCloudWatch-ManageAgent action=status` `60cf4aa3-…`: document **Success**, `ControlCloudWatchAgentLinux` **skipped** (`unsatisfied preconditions: "StringEquals": [platformType, Linux]`), so nothing ran | `before-manageagent-status-agent-10.log` |
| install `-11` | 15:12:12Z `upgrade package amazon_ssm_agent-3.3.3270.0-10 to 3.3.3270.0-11`, agent restarted, **Online** 15:13:10Z (PlatformName Haiku, PlatformType Linux) | `install-ssm-agent-11.log` |
| step runs, `-11` | Right after `pkgman install amazon_cloudwatch_agent` (no reboot yet), `status` `082ef84d-…`: `ControlCloudWatchAgentLinux` **ran and failed** rc 1, `CloudWatch Agent not installed` (no `/opt` yet; fixed in PR #1264. On `-3` the step works with no reboot; see `../1205/README.md`, "Last round"). Windows and MacOS steps are skipped. Compare with the `-10` skip above | `manageagent-runs-agent-11.log` |
| configure | `configure`, `mode=ec2`, `optionalConfigurationSource=ssm`, `optionalConfigurationLocation=AmazonCloudWatch-cw1205-accept`, `optionalRestart=yes`: `67e45dbc-…` **Success**. The output is the ctl's: config-downloader from SSM, config-translator, `Configuration validation succeeded` | same |
| status | `addf7ba6-…`: `"status": "running"`, `"configstatus": "configured"`, `"version": "1.300075.0-haiku.2"` | same |
| stop / status | `cb9643f9-…` Success; `a881bca6-…` `"status": "stopped"` | same |
| start / status | `33df5297-…` Success; `80669a74-…` `"status": "running"`, starttime 15:51:48 | same |
| start with no config | `9e7feb21-…` **Failed** rc 1 with the ctl's refusal (see `../1205/`) | `../1205/…start-without-config.log` |
| Chronicle | Baseline: association `EpoxyChronicleInstallationDocument` **Success** on this box at 15:07:37Z (agent `-10`), compliance items `Association` **COMPLIANT** (2), unchanged at 15:58:53Z. The association is daily and account-wide, so it was not re-triggered (that would run on other boxes). The document sent to this box only (`062c2bf7-…`, agent `-11`): **Success**, `InstallChronicleOnLinux` and `InstallChronicleOnWindows` both skipped, the same as `-8`…`-10` | `other-documents-agent-11.log`, `session-manager-and-associations.log` |
| NetworkFlowMonitor | `AmazonCloudWatch-NetworkFlowMonitorManageAgent` (default `Action=Activate`) `439aa084-…`: Success, `ExecuteAction` **skipped** (Linux precondition). The exception is exact-name only | `other-documents-agent-11.log` |
| RunPatchBaseline | `AWS-RunPatchBaseline Operation=Scan` `13d8f054-…`: Success, `PatchLinux`, `PatchMacOS`, `PatchWindows` all **skipped** | same |
| Run Command | `AWS-RunShellScript` `c673292c-…` Success rc 0 (`uname -a`, `baron`, `ok-1260-runshell`); every `ssm-run` call in this run was one too | same |
| Session Manager | `AWS-StartNonInteractiveCommand` `uname -a` printed the Haiku uname; a default shell session ran `echo sm-1260-shell-ok $(id -un)` -> `sm-1260-shell-ok baron` and exited. `describe-sessions`: all Terminated. Two other sessions failed because of how I called them, not because of the agent: the first had stdin `/dev/null` and no pty (`Cannot perform start session: EOF`), and the second passed `uname -a; echo …` as one command, which the document runs without a shell (`uname: invalid option -- ';'`) | `session-manager-and-associations.log` |

Command ids are in full in the logs. The configure output in `manageagent-runs-agent-11.log` has the instance-role access key id redacted.
