# #1161 / PR #1164 hardware acceptance

Loader and kernel were both swapped, built from `d66f216980` (the stamp says
`debeos-r70872-gd66f216980-dirty`; the only "dirty" part is this untracked
evidence directory). Test AMI: canonical `ami-079d827ec4e1989ea`, with
`BOOTAA64.EFI` and the `haiku` package replaced. us-east-2.

| machine | result | file |
|---|---|---|
| c8g.large (Nitro) | PASS: SSM, SSH (baron@ via EICE), pkgman refresh; 2 CPUs; per-CPU table; kernel_args 5233; ENA 48-bit; no allocation failures; RAM top 0x4_ba00_0000 | `*_i-0dcaf171f9f3d80ca_c8g.large_d66f216980_*` |
| c7g.metal | PASS: SSM, pkgman; 64 CPUs; 126 GiB usable (the 2 GiB tail at 0x81_0000_0000 is ignored, as canonical); NVMe and ENA on MSI-X; no allocation failures; RAM top 0x81_8000_0000; `gicr region 0/1` lines in the dd56c3f756 serial | `*_i-0251ba4e15f80793c_c7g.metal_d66f216980_*` |
| c8g.metal-24xl | PARTIAL: the loader no longer panics; kernel and userland come up; all 96 CPUs online; `gicr region 0: … 96 redistributors`; per-CPU table; RAM top 0x130_0000_0000. **SSM is not online, because MSI-X is never delivered** (NVMe falls back to polling, ENA watchdog resets) | `*_i-000539ca1168a1b87_c8g.metal-24xl_d66f216980_serial.txt` |

Found by this acceptance and fixed on the branch:

- `bd07a4c599`: c7g.metal panicked in `vm_page_init` (`dd56c3f756` serial). The
  vm_page array (10.9 GiB) passed 4 GiB and `vm_allocate_early()` wrapped its
  uint32 offset.
- `d66f216980`: on c8g.metal ENA could not allocate its pre-query DMA buffer,
  because there is no RAM below 4 GiB (`dd56c3f756` serial, "ena-dma-oom").

Still open, outside this PR: MSI DeviceID on Graviton4 metal. The IORT
(`*_linux-reference_iort.log`, AL2023 on c8g.metal-24xl) maps the PCI segment 3
root complex RIDs to an SMMUv3 with output base 0x30000, and identically on to
the ITS. The fabric therefore presents DeviceID 0x30000 + BDF. Haiku programs
MAPD with the bare 16-bit BDF (`pci_requester_id()`, `GIC_ITS_DEVICE_ID_BITS`
16) and caps the device table at 16 bits. GITS_TYPER.Devbits on this ITS is 20.

Expected and benign on c8g.metal (no RAM below 4 GiB): `vm_page_allocate_page_run()
… length 2050` comes from the USB stack's `B_32_BIT_CONTIGUOUS` allocator (no USB
on EC2), and one `length 1` is ENA's 32-bit first try before the fallback.

## Notes on the logs (#1173 item 3)

- **`CPUs: 1` in the c7g.metal SSM log** is the probe, not the box. SSM
  command `07a17c21-7be3-4afb-a24b-3380d5537cf6` printed
  `CPUs: $(sysinfo | grep -c 'Neoverse\|ARM ')`, which counts lines, and
  DeBeOS arm64 `sysinfo` prints one summary line for all CPUs. The box had 64:
  the line above it reads `64 ARM Neoverse-V1`, and the same log has
  `smp: 64 cpus`.
- **The c8g.large SSM excerpt spans two boots.** SSM command
  `f815dacc-fa1d-4c85-a98d-7f7643843366` cut the syslog at the last
  `Welcome to the DeBeOS boot loader` banner, but its first line
  (`Haiku revision: debeos-r70870-gdd56c3f756`) belongs to the earlier
  dd56c3f756 boot, so the cut started before this boot: the banner is not a
  reliable boot boundary in the syslog. The other lines are this boot's: the
  d66f216980 serial has the same `smp: 2 cpus:` (line 118),
  `kernel_args: version 1, 5233 bytes` (line 170), kernel
  `Haiku revision: debeos-r70872-gd66f216980-dirty, debug level: 2` (line 174)
  and `ena: device drives 48 physical address bits` (line 1029), in
  `20261214T184326Z_i-0dcaf171f9f3d80ca_c8g.large_d66f216980_serial.txt`.
- The `vm_page: ignoring 2048 MiB ... from 0x8100000000` line on c7g.metal is
  the drop rule that #1173 removes: with the segmented vm_page array that 2 GiB
  is used, and the hole below it costs nothing.
