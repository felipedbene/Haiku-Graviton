# #1181 hunter: c9g.metal-48xl (measure only)

us-east-2a, 2026-12-14. Every instance, the test AMI, its snapshot and the S3
staging prefix are deleted.

## Files

| file | what |
|---|---|
| `*_i-0ede0ebbc90898d0a_*_linux-reference_*` | Amazon Linux 2023 (kernel 6.18.65) on c9g.metal-48xl: summary (nproc, lscpu, MIDR, `/proc/iomem`, lspci, dmesg), decoded MADT / IORT / MCFG / SRAT / GTDT, MADT GICC list parsed from the raw table, memory and MSI notes |
| `*_i-08ecd959a629bc424_*_canonical-2a40629224_serial.txt` | canonical `ami-079d827ec4e1989ea` (`2a40629224`), first boot: loader `*** PANIC ***` |
| `*_i-0ff5dc7c67ea9c02e_*_trunk-0dab4362b9_serial.txt` | trunk `0dab4362b9` loader + kernel + `haiku.hpkg`, second boot, full serial from the EC2 serial console (22447 `early: pulling page` lines collapsed into one line) |
| `*_trunk-0dab4362b9_boot1-*` | the same image's first boot: partial `get-console-output` and the on-disk syslog (with the USB allocator spam removed) |

## Machine (Linux reference)

- 192 PEs, all Neoverse-V3 `MIDR 0x410fd841` (AWS Graviton5), 1 thread per core, 2 NUMA nodes (CPUs 0-95 and 96-191).
- MPIDRs use **Aff3 0-3** and Aff2 0-47. The MADT does not list CPUs in Aff3 order: its first 128 GICCs are Aff3 0, 1 and 32 of the Aff3 3 CPUs.
- GICv4.1. GICD `0x9fc000000`. GICRs are 4 contiguous runs of 48 at `0x9fc100000`, `0xafc100000`, `0xbfc100000`, `0xcfc100000`, stride `0x40000`.
- **6 ITSes** in the MADT: translation IDs 2 (`0x9fc0c0000`), 3 (`0xafc040000`), 4 (`0xafc080000`), 5 (`0xafc0c0000`), 8 (`0xbfc0c0000`), 11 (`0xcfc0c0000`).
- RAM: node 0 `0x400_0000_0000-0x42f_ffff_ffff`, node 1 `0x600_0000_0000-0x62f_ffff_ffff` (192 GiB each). Nothing below 4 TiB, and a 1856 GiB hole between the nodes.
- MCFG: segment 2 at `0x1040000000`, segment 3 at `0x1060000000`. ENA is `0002:04:00.0`. NVMe is `0003:05:00.0` (plus a serial port and an encryption device on segment 3).
- IORT (rev 6), 4 SMMUv3s. Both root complexes go through the SMMUv3 at `0x807800000`:
  - segment 2: RID r → r → **ITS group 0x060 (ITS 4, `0xafc080000`)**.
  - segment 3: RID r → `0x10000` + r → **ITS group 0x048 (ITS 3, `0xafc040000`)**.
  - No device maps to ITS 2, the first one in the MADT.

## Boots

| image | result | where it stops | cause |
|---|---|---|---|
| canonical `ami-079d827ec4e1989ea` (`2a40629224`) | FAIL | loader, `*** PANIC ***` right after `PackageVolumeInfo::_InitState()` | same as #1161: RAM is above the old 512 GiB cap (`src/system/boot/platform/efi/mmu.cpp:112` at `2a40629224`). The loader heap is at `0x4001463xxxx`. Fixed on trunk by #1164 |
| trunk `0dab4362b9` | PARTIAL | kernel and userland up, then no network and no SSM | **128 of 192 CPUs** (`SMP_MAX_CPUS`). **No MSI is ever delivered**: NVMe `timed out waiting for interrupt! switching to polling mode`, ENA `interrupts so far: 0 management, 0 io`, keep-alive resets in a loop, DHCP never completes |

The trunk boot shows, in order:
- `smp: 128 cpus`, 128 online.
- 10 GICR regions, 128 redistributors, all found.
- ITS `device table: two-level, 16384 bytes, 20 DeviceID bits (ITS has 20)`, `translater 0x9fc0d0040`. That is ITS 2.
- `PCI: IORT: segment 3 rid 0x500 -> ITS DeviceID 0x10500 (ITS group node 0x48)` and `segment 2 rid 0x400 -> ITS DeviceID 0x400 (ITS group node 0x60)`. Both match the Linux IORT decode. They are correct DeviceIDs, but for ITS 3 and ITS 4.
- ENA's pre-query DMA buffer fallback from #1164 worked: `no DMA memory below 0x100000000 ...; retrying below 2^48`.

# #1181 fixer: PR #1206 hardware acceptance (head `66ec0113b4`)

us-east-2, 2026-12-14. Every instance is terminated, and the two test AMIs, their snapshots and the S3 staging prefix `fix-1181/` are deleted.

Images: canonical `ami-0883fe98dbcfd649d` (`9b60e470ce`), booted on c8g.large. I swapped in the loader (`BOOTAA64.EFI` sha256 `8575eb27…`) and `haiku.hpkg` (`36516505…`), built from `66ec0113b4` with the zstd packages in `download/`, and baked the image. The A/B image is the same, with the canonical loader (`3ae89dca…`) put back.

| machine | instance | result | files |
|---|---|---|---|
| c9g.metal-48xl | i-0b03566dca527111d | PASS, see below | `*_i-0b03566dca527111d_*` (serial from first boot; `console-loader-head` holds the first loader lines, which the serial session attached too late for) |
| c9g.metal-48xl | i-0d7af34f6a028e660 | PASS, plus the affinity check | `*_i-0d7af34f6a028e660_*` |
| c9g.metal-48xl, old loader + new kernel | i-05ec169b2b87843c6 | PANIC as intended: `boot loader and kernel do not match: the kernel accepts a 7553-byte kernel_args, this boot loader passes 5245` | `*_oldloader-newkernel-ab_serial.txt` |
| c8g.metal-24xl | i-094b0103aff8e4dab | PASS: 1 ITS (`id 1, 1 of 1`), 96 collections; DeviceIDs 0x30400 (NVMe) and 0x32c00 (ENA); MSI-X; SSM Online | `*_i-094b0103aff8e4dab_*` |
| c7g.metal | i-0d570d3e683df0d04 | PASS: 1 ITS (`id 1, 1 of 1`), 64 collections; DeviceIDs 0x400 and 0x2400; MSI-X; SSM Online | `*_i-0d570d3e683df0d04_*` |
| c7g.large | i-052c73a5ffd33bf44 | PASS: 1 ITS (`id 0, 1 of 1`); bare BDF 0x20 / 0x28; MSI-X; SSM Online | `*_i-052c73a5ffd33bf44_*` |
| c8g.large | i-003b8b1efc15dfb75 | PASS: 1 ITS (`id 0, 1 of 1`); bare BDF 0x20 / 0x2700; MSI-X; SSM Online (staging box, second boot) | `*_i-003b8b1efc15dfb75_*` |
| c9g.large | i-05726bf50bc601e72 | PASS: 1 ITS (`id 0, 1 of 1`); bare BDF 0x20 / 0x2700; MSI-X; SSM Online | `*_i-05726bf50bc601e72_*` |

c9g.metal-48xl, both boxes:
- `smp: 192 cpus`, and `sysinfo` reports 192 Neoverse-V3.
- Six `discovered gic its from acpi` lines: id 2 `9fc0c0000`, 3 `afc040000`, 4 `afc080000`, 5 `afc0c0000`, 8 `bfc0c0000`, 11 `cfc0c0000`.
- Six `gicv3-its: ready, … 192 collection(s) … (ITS id N, i of 6)` lines.
- `lpis enabled on 192 redistributor(s)`, with no mismatch error and no `only N of the M ITSes` error.
- NVMe: `segment 3 rid 0x500 -> ITS DeviceID 0x10500 on ITS id 3` and `ITS id 3: mapped DeviceID 0x10500, doorbell 0xafc050040`.
- ENA: `segment 2 rid 0x400 -> ITS DeviceID 0x400 on ITS id 4` and `ITS id 4: mapped DeviceID 0x400, doorbell 0xafc090040`. The doorbell is ITS 4's GITS_TRANSLATER, 0xafc080000 + 0x10040. The review's `0xafc0d0040` is ITS 5's.
- `nvme_disk: using MSI-X`. There are 0 `timed out waiting for interrupt` lines.
- ENA management and io interrupts are delivered. There is no autopolling and no keep-alive reset. The DHCP lease came up and SSM is Online.
- 13 `early: pulling page` lines: the first 8, then one every 4096 up to 20480.
- Affinity, on i-0d7af34f6a028e660: under eight parallel S3 downloads, `interrupts: rebalanced vector 1022 from CPU 5 to CPU 130`. Vector 1022 is the ENA io vector, and CPU 130 is MPIDR `0x300060000` (Aff3 3). The box then received 1.58 GB with 0 errors and no ENA reset. On the second box the vector stayed on CPU 5.
- `aws ec2 reboot-instances` set off a pl061 `_E00` storm, and the guest did not reboot itself (#1209). An in-guest `shutdown -r` worked.
