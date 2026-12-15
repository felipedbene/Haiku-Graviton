# Hardware support

This is the one maintained record of which EC2 instance types DeBeOS has been verified on.
The README links here instead of keeping its own table.

**Rule:** a PR that commits new hardware evidence under `graviton/evidence/<issue>/` also updates
the matching row here (the result, the build, the evidence link and **Last verified**), or adds a
row for a type not yet listed. See
[SOPs §7](../ops/SOPs.md#7-verification-discipline-a-green-step-is-not-a-built-package).

## How to read a row

- **Tested build** is the build that produced the evidence. It is often a test build: the
  kernel, `haiku` package and loader of a PR swapped into a canonical-derived AMI. It is not
  always the canonical AMI.
- **Evidence** points at the per-box serial console or current-boot syslog. The kernel-log
  section of the `evidence/1172/*_acceptance.log` files is not per-box (it comes from the bake
  box's syslog), so rows do not cite it. Where SSM state appears only in a PR comment, the row
  links that comment.
- **Needs trunk** is the trunk commit that carries the fix the row depends on. A row holds for
  an AMI only if that AMI was baked from that commit or a later one. **The canonical AMI may
  predate a row's fix**, so check it against the AMI's `source-commit` tag before relying on a
  row:

  ```bash
  ami=$(aws ssm get-parameter --name /haiku-graviton/canonical-ami-id --region us-east-2 \
          --query Parameter.Value --output text)
  src=$(aws ec2 describe-images --image-ids "$ami" --region us-east-2 \
          --query "Images[0].Tags[?Key=='source-commit'].Value" --output text)
  git merge-base --is-ancestor <needs-trunk-commit> "$src" && echo "canonical has it"
  ```

  (`graviton/scripts/haiku-canonical check` resolves the same AMI from the `canonical=true` tag,
  which is the source of truth when the two disagree.)

## Instance types

| EC2 type | Result | Tested build | Needs trunk | Evidence | Issue / PR | Last verified |
|---|---|---|---|---|---|---|
| c7g.large (Graviton3, Nitro) | Boot; ENA on MSI-X with I/O interrupts delivered; SSM Online | #1175 test build `4a8b01955d` | — | [serial](../evidence/1172/20261214T203720Z_i-059122ed6b245699a_c7g.large_haiku-4a8b01955d_serial.log); SSM: [#1175 acceptance](https://github.com/felipedbene/Haiku-Graviton/pull/1175#issuecomment-7713149601) | [#1172](https://github.com/felipedbene/Haiku-Graviton/issues/1172), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) | 2026-12-14 |
| c8g.large (Graviton4, Nitro) | Boot; NVMe and ENA on MSI-X; SSM Run Command; SSH over EICE; `pkgman refresh` | #1164 test build `d66f216980`; #1175 test build `4a8b01955d` | — | [serial](../evidence/1161/20261214T184326Z_i-0dcaf171f9f3d80ca_c8g.large_d66f216980_serial.txt), [ssm](../evidence/1161/20261214T183022Z_i-0dcaf171f9f3d80ca_c8g.large_d66f216980_ssm.log), [ssh](../evidence/1161/20261214T183022Z_i-0dcaf171f9f3d80ca_c8g.large_d66f216980_ssh.log); #1175 build: [acceptance](https://github.com/felipedbene/Haiku-Graviton/pull/1175#issuecomment-7713149601) (no per-box log committed) | [PR #1164](https://github.com/felipedbene/Haiku-Graviton/pull/1164), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) | 2026-12-14 |
| c9g.large (Nitro) | Boot; NVMe and ENA (`0000:27:00.0`) on MSI-X; SSM Online | #1175 test build `4a8b01955d` | `bab51cc739` (#264) | [serial](../evidence/1172/20261214T203720Z_i-083d8c1798aade734_c9g.large_haiku-4a8b01955d_serial.log), [syslog](../evidence/1172/20261214T203720Z_i-083d8c1798aade734_c9g.large_haiku-4a8b01955d_syslog-current-boot.log); SSM: [#1175 acceptance](https://github.com/felipedbene/Haiku-Graviton/pull/1175#issuecomment-7713149601) | [#260](https://github.com/felipedbene/Haiku-Graviton/issues/260), [PR #264](https://github.com/felipedbene/Haiku-Graviton/pull/264), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175); `haiku-launch` wording: [#1191](https://github.com/felipedbene/Haiku-Graviton/issues/1191) | 2026-12-14 |
| c7g.metal (Graviton3, 64 CPUs) | Boot; 64 CPUs; NVMe and ENA on MSI-X; SSM Run Command | #1164 test build `d66f216980`; #1175 test build `4a8b01955d` | `44679315f5` (#1164) | [serial (#1164)](../evidence/1161/20261214T184700Z_i-0251ba4e15f80793c_c7g.metal_d66f216980_serial.txt), [ssm (#1164)](../evidence/1161/20261214T185731Z_i-0251ba4e15f80793c_c7g.metal_d66f216980_ssm.log), [syslog (#1175)](../evidence/1172/20261214T203720Z_i-01e68ac50cea64a7a_c7g.metal_haiku-4a8b01955d_syslog-current-boot.log); SSM: [#1175 acceptance](https://github.com/felipedbene/Haiku-Graviton/pull/1175#issuecomment-7713149601) | [#1161](https://github.com/felipedbene/Haiku-Graviton/issues/1161), [PR #1164](https://github.com/felipedbene/Haiku-Graviton/pull/1164), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) | 2026-12-14 |
| c8g.metal-24xl (Graviton4, 96 CPUs) | Boot; 96 CPUs; NVMe and ENA on MSI-X (DeviceIDs from the IORT); SSM Online | #1175 test build `4a8b01955d` | `44679315f5` (#1164) and `0dab4362b9` (#1175) | [syslog](../evidence/1172/20261214T203720Z_i-039a2e9f5285bba91_c8g.metal-24xl_haiku-4a8b01955d_syslog-current-boot.log); SSM: [#1175 acceptance](https://github.com/felipedbene/Haiku-Graviton/pull/1175#issuecomment-7713149601) | [#1172](https://github.com/felipedbene/Haiku-Graviton/issues/1172), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) | 2026-12-14 |
| c9g.metal-48xl (Graviton5, 192 CPUs, 6 ITSes) | Boot; 192 CPUs; all 6 ITSes up; NVMe (ITS id 3) and ENA (ITS id 4) on MSI-X with DeviceIDs from the IORT; ENA io vector moved to CPU 130 (Aff3 3) under load and kept delivering; DHCP; SSM Online. An old loader with the new kernel stops at the kernel_args size panic, as intended | PR #1206 test build `66ec0113b4` | PR [#1206](https://github.com/felipedbene/Haiku-Graviton/pull/1206) (not merged yet) | [serial](../evidence/1181/20261214T2348Z_i-0b03566dca527111d_c9g.metal-48xl_pr1206-66ec0113b4_serial.txt), [loader head](../evidence/1181/20261214T2348Z_i-0b03566dca527111d_c9g.metal-48xl_pr1206-66ec0113b4_console-loader-head.txt), [syslog](../evidence/1181/20261214T2348Z_i-0b03566dca527111d_c9g.metal-48xl_pr1206-66ec0113b4_syslog.txt), [ssm](../evidence/1181/20261214T2348Z_i-0b03566dca527111d_c9g.metal-48xl_pr1206-66ec0113b4_ssm-check.txt), [affinity](../evidence/1181/20261214T2324Z_i-0d7af34f6a028e660_c9g.metal-48xl_pr1206-66ec0113b4_ssm-check-traffic.txt), [A/B](../evidence/1181/20261214T2350Z_i-05ec169b2b87843c6_c9g.metal-48xl_oldloader-newkernel-ab_serial.txt) | [#1181](https://github.com/felipedbene/Haiku-Graviton/issues/1181), [PR #1206](https://github.com/felipedbene/Haiku-Graviton/pull/1206); reboot via EC2: [#1209](https://github.com/felipedbene/Haiku-Graviton/issues/1209) | 2026-12-14 |

A type that is not listed has not been verified recently. `graviton/scripts/haiku-launch` lists the
default type and how to pick another (`--type`).
