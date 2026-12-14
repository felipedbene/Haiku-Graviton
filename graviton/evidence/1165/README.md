# #1165 live test: `amazon_ssm_agent-3.3.3270.0-7` on pvre-monitor

Box `i-0d35e00f00cc03a3d` (pvre-monitor, c8g.large, Haiku hrev59996). The deploy was approved, and it is the only change made to the box.
Before the install, the box ran `amazon_ssm_agent-3.3.3270.0-4`. A copy of that hpkg is kept on the box for rollback at
`/boot/home/ssm-1165/rollback/amazon_ssm_agent-3.3.3270.0-4-arm64.hpkg` (sha256 `4f418275…0246c`).

**T0 = 2026-12-14T17:23:16Z**, the first `start-associations-once` of
`bdd14515-575f-463a-b45a-aa74ce828157` after the install. Check Mirador at +24 h and +48 h from this time.

| step | time (UTC) | result |
|---|---|---|
| before | 17:21:17 | Online, `AWS:Application` = 0 (CaptureTime null), `AWS:AWSComponent` = 0. The 17:21 association run on `-4` still left `AWS:Application` = 0 |
| install | 17:22:51 | `pkgman install -y` of the local `-7` hpkg (`upgrade package amazon_ssm_agent-3.3.3270.0-4 to 3.3.3270.0-7`), then `launch_roster stop/start x-vnd.debeos-amazon-ssm-agent`. The installed `ssm-agent-worker` and `ssm-document-worker` match the build hashes |
| run 1 | 17:23:16 | association **Success** at 17:23:26 (2/2 plugins). `AWS:Application` = **58** at CaptureTime 17:23:20Z, the same 58 names as `administrative/activated-packages`. `AWS:AWSComponent` = 1 (`amazon_ssm_agent`) |
| run 2 | 17:25:27 | association **Success** at 17:25:53, read live from `describe-instance-associations-status` during the run; that output was not saved, and the status API keeps only the latest execution, so it cannot be re-read. `AWS:Application` = **58** at CaptureTime 17:25:32Z (`…_AWS-Application-run2.json`). The later hourly runs are still Success: `20261214T195242Z_…_association-status.log` (19:17:03Z, 2/2 plugins) |
| data syncs | 17:23:31, 17:33:29 | `AccountGuardian-PVREReporting-DO-NOT-DELETE` and `AWSSupportPatchwork-…-Reporting` both **Successful** |
| agent log | | `Gathered 58 Haiku packages for AWS:Application` in 1.19 s and 1.16 s. On `-4` the gatherer ran in µs and found nothing. `errors.log` stayed at 85 lines. Every WARN after the install also appears in the `-4` log (`agent-warnings.log`) |
| scan only | | `pkgman search --installed-only` before and after differ only in `amazon_ssm_agent` `-4` -> `-7` |
| left alone | | tags and the IAM profile (`ssm-instance-profile`) are unchanged, and the instance is running |

Sample entries (run 1):

```
{"Name":"amazon_ssm_agent","Version":"3.3.3270.0","Release":"7","Epoch":"0","Publisher":"DeBeOS","Architecture":"arm64","ApplicationType":"Unspecified","InstalledTime":"2026-12-14T17:22:41Z","PackageId":"amazon_ssm_agent-3.3.3270.0-7-arm64.hpkg","Summary":"AWS Systems Manager Agent (amazon-ssm-agent) for DeBeOS on Graviton","URL":"https://github.com/aws/amazon-ssm-agent"}
{"Name":"haiku","Version":"r1~beta6_hrev59996","Release":"1","Epoch":"0","Publisher":"Haiku Project","Architecture":"arm64","ApplicationType":"Unspecified","InstalledTime":"2026-12-11T16:55:30Z","PackageId":"haiku-r1~beta6_hrev59996-1-arm64.hpkg","Summary":"The Haiku base system"}
{"Name":"openssh_debeos","Version":"10.4p1","Release":"1","Epoch":"0","Publisher":"DeBeOS","Architecture":"arm64","ApplicationType":"Unspecified","InstalledTime":"2026-12-11T16:55:30Z","PackageId":"openssh_debeos-10.4p1-1-arm64.hpkg","Summary":"Secure Shell client and server (remote login program)","URL":"https://www.openssh.com/"}
```

**Rollback:** `pkgman install -y /boot/home/ssm-1165/rollback/amazon_ssm_agent-3.3.3270.0-4-arm64.hpkg`, then
`launch_roster stop/start x-vnd.debeos-amazon-ssm-agent`. It was not needed.
