# Candidate canonical AMI from trunk `845495bf78` (2026-12-17)

Oven bake from trunk `845495bf78`. Since the 2026-12-16 candidate (`bc3ed45726`), it adds #1271 (#1146 BFS gap
fill), #1272 + #1276 (parity content gate and zero-run scan), #1273, #1269, #1268, #1280 (#1278), #1284 (#1283),
#1281 (#1279), #1286, #1299 (#1291) and #1298. The AMI is a candidate only and has **not** been promoted. The
maintainer promotes with `graviton/scripts/haiku-canonical promote <ami-id>`.

Result: **`ami-0381cb49cd875bb5c`** (`haiku-oven-1797545717`, `debeos-revision=debeos-r70972-g845495bf78`,
`bake-path=native`, `candidate=true`, `oven=true`), perf gate **pass** (RX 4856.2 Mbps, TX 4945.1 Mbps, MTU 9001).
Tags: `20261217T2235Z_ami-0381cb49cd875bb5c_tags.json`.

## 1. The parity gate needed the #1291 grant first

- **First oven run, `23fd89de-57ae-4dae-9fe4-5122a9b321b9` (trunk `c611b6ea24`).** It failed closed at
  `Native_vs_CodeBuild_Parity`: the parity CodeBuild role got a 403 on its first `hpkg-pool/` read
  (`20261217T2038Z_oven-23fd89de_parity-403.log`). That defect is #1291.
- **Fix and deploy.** PR #1299 (`aa12406310`) adds the grant. Only `HaikuGravitonOvenPipeline` was deployed
  (`20261217T2137Z_oven-stack-deploy.log`), with the connection ARN read from the deployed pipeline's Source action.
  - `cdk diff` showed exactly one change, `ParityReadHpkgPool`: `s3:GetObject` on `hpkg-pool/*` for `NativeParity/Role`.
  - `HaikuGravitonBakePipeline` (trunk) showed no differences and was not deployed.
  - `simulate-principal-policy` on the parity role, for a pool hpkg: `s3:GetObject` allowed; `s3:PutObject` and
    `s3:DeleteObject` implicitDeny.
- **jest:** 187/188 pass. The one failure is the known #1294 (a `haiku-canonical` string check that is not about the stack).

## 2. Pre-checks (2026-12-17T21:37Z)

- No bake was running, both bake locks were `UNLOCKED`, and no issue labelled `type:blocker` was open.
- The pools are unchanged since 12-16. `haiku-hpkg-provenance check-pool` against `845495bf78`
  (`20261217T2137Z_check-pool.log`):
  - Both pools: `amazon_ssm_agent-3.3.3270.0-11` ok, `debeos_cloudwatch-0.1.0-2` ok.
  - Oven pool: `aws_cli-2.44.0-3` still predates trunk's `-5`, as on 12-16. The bake does not stage it.

## 3. Oven bake

- **First attempt, `3d4aaddc-4986-4cc1-b581-c8106e637313`.** NativeBake failed 31 s into jam pass 1
  (`20261217T2138Z_oven-3d4aaddc_nativebake-failed.log`). `gcc -c src/kits/app/Notification.cpp` exited non-zero
  and printed no diagnostic. jam `-q` then stopped, and the not-yet-built `keymap` host tool failed after it.
  - The source matches the 20:38Z run apart from pipeline TS and evidence files, and that run's NativeBake had succeeded.
  - So this was treated as a builder flake and re-run once. Not run down further; see incidental observations.
- **Second attempt, `650c9a37-3060-41d3-a6fb-7c93f430e1ec`.** Source `845495bf78`, every stage Succeeded
  (`20261217T2147Z_oven-650c9a37_pipeline-execution.log`): CrossBuild, NativeBake (builder `ami-08d98825dd913c94c`,
  1070 s), Parity, Register, Hardware_Perf_Gate.

### #1254 gate (`20261217T2208Z_oven-650c9a37_parity.log`)

```
native-bake: pool digests: 92 hpkg(s) read from s3://haikugravitonovenpipeline-workbucketf885502b-4hygknb3vxrw/hpkg-pool/
  pool content (sha256 against --pool-sha256):
    A: 13 package(s) checked, 0 differ; 13 not in the pool
    B: 13 package(s) checked, 0 differ; 13 not in the pool
    rewritten by the bake (differ from the pool on BOTH images, information only): gcc_syslibs-13.3.0_2026_03_29_bootstrap-1-arm64.hpkg
  zero runs (>= 1048576 bytes, every package): A: 27 scanned, 0 with a run; B: 27 scanned, 0 with a run
  PASS: same file list, same package set and versions, same entry names in every hpkg, no zero run in any hpkg, and no pool package differs from the pool on one image only
  PARITY-RC 0
```

- No `too large to inline` line in the parity log.
- The action output is `PARITY=pass`.
- NativeBake's `RAW_S3_KEY` is `import/haiku-ec2-native-1797544059-haiku-oven-native-bake-5142b1dc-d44e-4b1b-af43-c101208899a3.raw`.
  `Import_and_Register` registered that same key, with no re-upload (`20261217T2214Z_oven-650c9a37_register.log`).

## 4. Test boxes from the candidate

Both boxes were launched with `haiku-launch --ami ami-0381cb49cd875bb5c` (`ssm-instance-profile`, the Patch Group
tag set by the tool) and are now terminated. Scripts: `box-func.sh`, `pvre.sh`, `box-tests.sh` (the base64-inlined
`fatmkdir1283.sh` is replaced by a placeholder line here) and `bootwatch.sh`.

### Functional checks

| check | c9g.large `i-07802aabd027831b0` | c9g.metal-48xl `i-0bbc9f17828e1de3a` |
|---|---|---|
| boot, sshd, SSM | SSM Online 14 s after launch, 3.3.3270.0, Haiku; `sshd -D` running | SSM Online 27 s after launch; `sshd -D` running |
| baked agent | `amazon_ssm_agent-3.3.3270.0-11`, sha256 `425b6e42…6a6b` = pool | same |
| every pooled hpkg on the image vs pool (#1254) | 27 hpkgs: 13 MATCH, 13 not in the pool (built by the bake), `gcc_syslibs` differs as parity reports | identical result |
| PVRE `bdd14515` / Epoxy `16d79f59` | Success, COMPLIANT / Success, COMPLIANT; summary COMPLIANT 2 / 0 | the same. The first summary read lagged at 1/1, and a re-read a minute later gave COMPLIANT 2 / 0 (in the log) |
| `AWS:Application` | 27 entries, incl. `amazon_ssm_agent 3.3.3270.0 release 11` | 27 |
| `AmazonCloudWatch-ManageAgent action=status` | Linux step ran the ctl: rc 1 "CloudWatch Agent not installed" (opt-in agent, as expected); Windows and MacOS skipped | same |

### Image tests

`aws_cli-2.44.0-5` was installed from green with `pkgman install aws_cli`. No `~/.aws/config` exists and
`AWS_CONFIG_FILE` is unset, so the packaged `preferred_transfer_client = crt` applies. `setsize1278` was built
from trunk's `graviton/scripts/setsize1278.cpp` (sha256 `ec6cde17…`) on a builder-AMI box (`i-0c2924c2185d7f5b3`,
terminated), giving binary `5e0ab9cc…`, because the image has no compiler. It was staged in S3 and deleted afterwards.

| test | c9g.large | c9g.metal-48xl |
|---|---|---|
| `checkfs -c /boot` before / after | 0 not allocated, 0 already set, 1 could be freed / same | same, and again after boot 6 |
| aws-cli CRT `s3 cp`, 158087846-byte `rust_bin` hpkg, x5 (#1146 symptom) | **5/5 sha256 match** | **5/5 failed**: `AWS_ERROR_SYS_CALL_FAILURE`, no file written (#1301). With `ulimit -n 4096`, CRT 5/5 match; classic 5/5 match (`_crt-diag*.log`) |
| `setsize1278 /boot/home/t 5 64 0` (#1278) | 0/5 rounds leaked, `RESULT: clean` | 0/5, `RESULT: clean` (`_setsize1278.log`) |
| `fatmkdir1283.sh minimal` (#1283) | `mkdir /fat1283/t -> EEXIST, no panic` | same |

A clean `setsize1278` run on its own does not prove the fix. The #1278 evidence shows trunk-before-fix leaking 5/5
on these same instance types, and this run only confirms that the shipped image reads zeros.

### c9g.metal-48xl boots (#1288)

Each boot is timed from the EC2 call. A boot counts as up when an SSM command answers from that boot, judged by
`/dev` (devfs) having an mtime later than the call. The serial console was captured every time
(`metal-boots/`, with `\r` and escape bytes stripped).

| boot | trigger | SSM answer from the new boot | `/dev` created | `SetupEnvironment timed out` | KDL / panic / hang |
|---|---|---|---|---|---|
| 1 | launch | 27 s (first ping) | 14 s after `LaunchTime` | no | no |
| 2 | `reboot-instances` | 271 s | +263 s | no | no |
| 3 | `reboot-instances` | 273 s | +269 s | no | no |
| 4 | `reboot-instances` | 273 s | +273 s | no | no |
| 5 | `reboot-instances` after writing and syncing 4 x 512 MiB (the #1288 trigger) | 271 s | +261 s | no | no |
| 6 | stop (318 s to `stopped`), then start | 29 s | +14 s | no | no |

- **#1288:** not seen in 6 boots.
- **Reboot timing:** the ~270 s per `reboot-instances` matches the #1279 A/B on this type (274-335 s,
  `graviton/evidence/1279/boot-ab-c9g-metal.log`). From about 20 s after each reboot call until the new boot,
  the box answered no SSM command.

## Incidental observations

- **NativeBake failure in `3d4aaddc`.** The silent `gcc` exit on `Notification.cpp` happened once on builder
  `ami-08d98825dd913c94c`; the re-run of the same source passed. It was not run down. The builder kernel predates
  the #1146 and #1279 fixes.
- **Metal `reboot-instances`.** It takes about 4.5 min, and the box goes silent about 20 s in. That timing is
  consistent with EC2 forcing the reset after its shutdown timeout. Not run down; it matches earlier metal runs.
