# #1177 build evidence: `amazon_ssm_agent-3.3.3270.0-9`

These are build-time checks only. The live deploy (AgentVersion in `describe-instance-information`) follows after review.

Box `i-01b94503a0ebbad63`, a fresh `haiku-launch` c7g.large from canonical `ami-079d827ec4e1989ea`, now terminated. Files are prefixed `20261214T202812Z_i-01b94503a0ebbad63_`.

| check | result |
|---|---|
| `amazon-ssm-agent -version`, `-9` binaries (built by `cross-build.sh`) | `SSM Agent version: 3.3.3270.0` |
| `amazon-ssm-agent -version`, `-8` binaries (plain `go build`) | `SSM Agent version: 3.3.0.0` |
| `build-hpkg.sh` with the `-9` `.PackageInfo` over the `-8` binaries | refused: `reports version '3.3.0.0', but .PackageInfo is 3.3.3270.0-9 (upstream 3.3.3270.0)`, **rc=1**, no hpkg written |
| `build-hpkg.sh` over the `-9` binaries | rc=0, `agent version: 3.3.3270.0`, `amazon_ssm_agent-3.3.3270.0-9-arm64.hpkg` 36,861,830 B, sha256 `608781f3…6bf52`, source digest `sha256:1d017674…a9cc2` (`build-hpkg-9.log`) |
| `application` package test binary on Haiku | PASS, including the strengthened `TestCollectHaikuApplicationDataNoTool` |

On the cross-host, `cross-build.sh` ran against a pristine apply of the patch:
- It wrote `VERSION` = `3.3.3270.0`, and the upstream generator set `const Version = "3.3.3270.0"`.
- `grep -aF 3.3.3270.0` finds the string in `amazon-ssm-agent` (3 matches) and `ssm-agent-worker` (2).
- `3.3.0.0` appears in the `-8` `ssm-agent-worker` (2 matches) and not in the `-9` one (0).
- The `SOURCE-MANIFEST` it wrote is byte-identical to the tree's.
- `haiku-hpkg-provenance check-pool` on the `-9` hpkg: ok.
