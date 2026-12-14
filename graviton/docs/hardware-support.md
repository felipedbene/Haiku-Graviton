# Hardware support

This is the one maintained record of which EC2 instance types DeBeOS has been verified on.
The README links here instead of keeping its own table.

**Rule:** a PR that commits new hardware evidence under `graviton/evidence/<issue>/` also updates
the matching row here: the result, the build, the evidence link and **Last verified**. See
[SOPs §7](../ops/SOPs.md#7-verification-discipline-a-green-step-is-not-a-built-package).

## How to read a row

- **Tested build** is the build that produced the evidence. It is often a test build: the
  kernel, `haiku` package and loader of a PR swapped into a canonical-derived AMI. It is not
  always the canonical AMI.
- **Needs trunk** is the trunk commit that carries the fix the row depends on. A row holds for
  an AMI only if that AMI was baked from that commit or a later one. Check it against the AMI's
  `source-commit` tag:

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
| c7g.large (Graviton3, Nitro) | Boot; ENA and NVMe on MSI-X; SSM Online | #1175 test build `4a8b01955d` | — | [`evidence/1172/`](../evidence/1172/) | [#1172](https://github.com/felipedbene/Haiku-Graviton/issues/1172), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) | 2026-12-14 |
| c8g.large (Graviton4, Nitro) | Boot; ENA and NVMe on MSI-X; SSM Online; SSH over EICE; `pkgman refresh` | #1175 test build `4a8b01955d`; #1164 test build `d66f216980` | — | [`evidence/1172/`](../evidence/1172/), [`evidence/1161/`](../evidence/1161/) | [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175), [PR #1164](https://github.com/felipedbene/Haiku-Graviton/pull/1164) | 2026-12-14 |
| c9g.large (Nitro) | Boot; ENA (`0000:27:00.0`) and NVMe on MSI-X; SSM Online | #1175 test build `4a8b01955d` | — | [`evidence/1172/`](../evidence/1172/) | [#260](https://github.com/felipedbene/Haiku-Graviton/issues/260), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) | 2026-12-14 |
| c7g.metal (Graviton3, 64 CPUs) | Boot; NVMe and ENA on MSI-X; SSM Online; 64 CPUs | #1175 test build `4a8b01955d`; #1164 test build `d66f216980` | `44679315f5` (#1164) | [`evidence/1172/`](../evidence/1172/), [`evidence/1161/`](../evidence/1161/) | [#1161](https://github.com/felipedbene/Haiku-Graviton/issues/1161), [PR #1164](https://github.com/felipedbene/Haiku-Graviton/pull/1164) | 2026-12-14 |
| c8g.metal-24xl (Graviton4, 96 CPUs) | Boot; 96 CPUs; NVMe and ENA on MSI-X (DeviceIDs from the IORT); SSM Online | #1175 test build `4a8b01955d` | `0dab4362b9` (#1175) | [`evidence/1172/`](../evidence/1172/), [acceptance](https://github.com/felipedbene/Haiku-Graviton/pull/1175#issuecomment-7713149601) | [#1172](https://github.com/felipedbene/Haiku-Graviton/issues/1172), [PR #1175](https://github.com/felipedbene/Haiku-Graviton/pull/1175) | 2026-12-14 |
| c9g.metal-48xl (192 CPUs) | Not verified. It has more CPUs than `SMP_MAX_CPUS` (128, `headers/private/kernel/boot/platform/efi/platform_kernel_args.h`) | — | — | — | [#1181](https://github.com/felipedbene/Haiku-Graviton/issues/1181) | never |

A type that is not listed has not been verified recently. `graviton/scripts/haiku-launch` lists the
default type and how to pick another (`--type`).
