# #1260 / #1205 live acceptance (in progress, NOT complete)

Box `i-04e16cc7c8df81191` (`cw1205-accept`, canonical `ami-02db26ca181636cd2`, launched with `haiku-launch`, Patch Group tag), us-east-2, 2026-12-16.

| step | result |
|---|---|
| canonical agent | `amazon_ssm_agent-3.3.3270.0-10` |
| baseline ManageAgent `status` on `-10` (`60cf4aa3-c568-426e-9228-558c4350f316`) | Success, but `ControlCloudWatchAgentLinux` **skipped** (`unsatisfied preconditions: "StringEquals": [platformType, Linux]`): nothing ran (`…before-manageagent-status-agent-10.log`) |
| baseline Chronicle on `-10` | `describe-instance-associations-status`: EpoxyChronicleInstallationDocument Success 15:07:37Z, PVRE Success 15:07:56Z |
| staged `-11` | sha256 `425b6e42…c5c44a6a6b`; `haiku-hpkg-provenance check-pool --package amazon_ssm_agent` against trunk `36f82702a7`: `ok … built from this tree's source (sha256:065d4a6e…)` |
| install `-11` (15:12:12Z) | `upgrade package amazon_ssm_agent-3.3.3270.0-10 to 3.3.3270.0-11`; agent Online again at 15:13:10Z (`…install-ssm-agent-11.log`) |

Stopped here: AWS credentials expired at about 15:3xZ. The cwagent hpkg build on builder `i-0d3a7a6a936bd190e` was still downloading modules (PR #1263 has the recipe fix for a fresh builder).
