# #1167 evidence: empty TTBR0 table and loader identity-map TLB entries

The boot check `check_empty_table_ttbr0()` (`src/system/kernel/arch/arm64/arch_vm_translation_map.cpp`)
runs on every CPU after it installs the empty table. It runs `AT S1E1R` on 0, 0x1000, 4 GiB and
0x7ffffffff000, and it requires PAR_EL1.F=1 with FST=0b000100 (level 0 translation fault).
`PAR_EL1 0x809` means F=1, FST=0x04.

Two kernels were tested:
- **after** is branch `fix/1167-empty-ttbr0`: the table is zeroed, and each CPU runs `tlbi vmalle1` after installing it, then the check.
- **before** is the same tree with the `memset` and the TLBI removed. It runs the same check on every CPU.

## Kernels
| arm | sha256 (`kernel_arm64`) |
|---|---|
| after (built from a0c8be41e0) | `cd201c3a5361b3cf1c10b78e780cc7d32439184bfcd4d227b3837df29f654712` |
| before | `4cf615d5380848be37b05f1d928e38d6a8851a35c816ac7d7a931d79a24ca06f` |

## QEMU (TCG, virt gic-version=3, -smp 4, NVMe, AAVMF, `@minimum-anyboot` with HAIKU_REVISION=hrev59996)
| run | result |
|---|---|
| `qemu-after-el1.log` | EL1, CPUs 0-3: level 0 translation fault, PAR 0x809, userland up |
| `qemu-after-el2.log` | EL2 VHE, CPUs 0-3: PAR 0x809, userland up |
| `qemu-before-el1.log` | CPU 0: `UNEXPECTED walk result, last PAR_EL1 0x80b` (a level 1 translation fault: the unzeroed page holds a stale level 0 table descriptor) -> panic |
| `qemu-before-el2.log` | same as before-el1, at EL2 |

## Hardware (us-east-2, canonical AMI ami-079d827ec4e1989ea; the kernel was swapped by repacking haiku.hpkg, `repack-*.sh`, then a reboot)
| box | arm | result |
|---|---|---|
| c8g.large i-0e2acf1551a8f41bd (EL1) | after | CPUs 0-1: level 0 translation fault, PAR 0x809. SSM Online after reboot (`c8g-after-console.txt`, `c8g-after-ssm.log`) |
| c8g.large | before | CPUs 0-1: PAR 0x809. No failure reproduced on this box (`c8g-before-console.txt`, `c8g-before-ssm.log`) |
| c7g.metal i-0bf33af2987d13b58 (EL2 VHE) | after | **64/64 CPUs** report a level 0 translation fault, PAR 0x809. SSM Online after reboot (`c7g-after-console.txt`, `c7g-after-ssm.log`: 64 lines in syslog, `Current Exception Level EL2`) |
| c7g.metal | before | CPU 0: PAR 0x809. Secondary CPUs: `UNEXPECTED walk result, last PAR_EL1 0xff00000000000b80` (**F=0**: the AT *succeeded*, PA 0, attr 0xff), then panic. The box never came back on SSM, and its status check went to `impaired` (`c7g-before-console.txt`) |

On c7g.metal, the before kernel shows the review's blocking point on real hardware. The secondary CPUs still hold global TLB entries from the boot loader's identity map, so a kernel thread reading address 0 would read physical memory instead of faulting. The after kernel's per-CPU `tlbi vmalle1` removes them on all 64 CPUs.

Both instances were terminated, and the staged kernels under `s3://haiku-graviton-<ACCOUNT_ID>-us-east-2/s1167/` were deleted.
