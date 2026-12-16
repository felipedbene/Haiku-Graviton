# #1210 / #1207 hardware runs for PR #1213

us-east-2, 2026-12-15. PR head `9c1ccc679c` (`fix/1210-1207-its`). All of these artifacts came from that build:

- the loader;
- `kernel_arm64`;
- `haiku.hpkg`, with zstd and ENA fault injection (`-sHAIKU_ENA_FAULT_INJECTION=1`).

Each artifact was swapped into the canonical AMI `ami-0883fe98dbcfd649d` on a c8g.large. That box was then imaged into the test AMI `ami-00d2f11c837143a29`, and every box below was launched with `--ami` set to that image.

The trunk A/B kernel is `bf97d20ca6` plus the timing `dprintf`s only (`trunkab-bf97d20ca6-timing-only.patch`). It went into the same `haiku.hpkg`, repacked on the box with `package extract` / `package create`, so the kernel is the only difference.

The following were deleted after the runs: every instance, both test AMIs (`ami-00d2f11c837143a29` and the trunk one, `ami-099635f244cce8dc0`), their snapshots, and the S3 staging prefix.

Serial files come from the EC2 serial console, one timestamp per line. The pre-existing USB allocator spam was filtered out (`vm_page_allocate_page_run`, `PMA`, `usb error stack`, `loading dependent module bus_managers/usb`), along with app_server's headless message and `Last message repeated`. `# ...` lines mark reboots.

## Results

| box | kernel | ITS bring-up | NVMe / ENA | ENA reset: free / re-allocate | errors | SSM |
|---|---|---|---|---|---|---|
| c9g.metal-48xl i-03ad98e8b1e9f310c, boot 1 | head | six `ready ... 192 collection(s)` lines; `6 ITS(es) up in 6974451 us` | NVMe ITS id 3, DeviceID 0x10500 (53372 us); ENA ITS id 4, DeviceID 0x400 (67673 us); both on MSI-X | — | 0 | Online |
| same, boot 2 | head | `6 ITS(es) up in 6965462 us` | 54058 / 60549 us | io vector on CPU 150: freed 184 us / allocated 161 us. On CPU 170: 195 / 203 us. Reset 1156 / 1189 ms | 0 | Online |
| same, boot 3 | **trunk** | `6 ITS(es) up in 6948505 us` | 53443 / 42792 us | io vector on CPU 170: freed **4 us** / allocated **6 us**. Reset 1199 ms | 0 | Online |
| c8g.metal-24xl i-08b20a7c81f321c17 | head | `1 ITS(es) up in 647285 / 659063 us` | — | — | — | both boots hung after `allocate_commpage_entry` ([#1219](https://github.com/felipedbene/Haiku-Graviton/issues/1219)) |
| c8g.metal-24xl i-0d4d699481f4eea18, 3 boots | head | 658954 / 656864 / 653970 us | NVMe DeviceID 0x30400, ENA 0x32c00, both on ITS id 1, MSI-X | freed 71 us / allocated 77 us; reset 1162 ms | 0 | Online |
| c8g.metal-24xl i-0832f86f0741a1bd1, 2 boots | **trunk** | 606802 / 611233 us | — | — | — | boot 1 hung at the same point as the head box, boot 2 fine |
| c7g.metal i-0023dcf8f15183284 | head | `ready ... 64 collection(s)`; `1 ITS(es) up in 246044 us` | NVMe 0x400, ENA 0x2400, both on ITS id 1, MSI-X | freed 82 us / allocated 83 us; reset 1176 ms | 0 | Online |
| c8g.large i-0872683e0456dc365 (Nitro) | head | `1 ITS(es) up in 6599 us` | NVMe 0x20, ENA 0x2700 on ITS id 0, MSI-X | freed 21 us / allocated 30 us; reset 34 ms | 0 | Online |

"Errors" counts these lines in the current boot's syslog: `command queue stalled`, `timed out waiting`, `did not become quiescent`, `mapping its collections failed`, `no further commands`, `could not be discarded`.

The bring-up time is unchanged against trunk on c9g: 6.97 s for head and 6.95 s for trunk. Almost all of it is `_InitLpis()` zeroing the 12 MiB of pending tables, which this PR does not touch. On c8g.metal-24xl it costs about 45 ms more: 647-659 ms for head (5 boots on 2 hosts) against 607-611 ms for trunk (2 boots). That is the INVALL and its SYNC this PR adds after each of the 96 MAPCs at boot (#1207); trunk sent only the MAPC and a SYNC. Free and re-allocate cost more than on trunk (about 200 us against 4-6 us on c9g) because the INVALL now goes to all 192 collections on the device's ITS, not just collection 0 (#1207). That cost is per MSI-X setup or teardown, not per interrupt. The ENA reset takes about 1.2 s on both kernels, so the reset time is set by the device and not by the ITS.

The single-ITS `using it` line does not appear on any Nitro or metal box here. The IORT's ITS ID equals the MADT's on c8g.large, c7g.large and c9g.large (#1206 consoles in `../1181/`), and on c7g.metal and c8g.metal-24xl. The line is printed only when the two IDs differ.

## Files

| file | what |
|---|---|
| `*_c9g.metal-48xl_pr1213-head-and-trunkab_serial-filtered.txt` | all three c9g boots. Boot 1 was attached late, so its loader and early kernel are missing. Boots 2 and 3 are complete from firmware |
| `*_c9g.metal-48xl_*_boxcheck*.txt` | syslog grep of the current boot plus the error counts, for boots 1, 2 and 3 |
| `../1207/*` | the #1207 move-then-reset runs on c9g (head and trunk) and the test-only ioctl patch |
| `../1181/*_pr1213-9c1ccc679c_ssm-describe-instance-information.yaml` | `PingStatus: Online` for the c9g box |
| `*_c8g.metal-24xl_*_serial-boots1-2-hang.txt` | the head box that hung twice |
| `*_c8g.metal-24xl_trunkab-*_serial-boots1-2.txt` | the trunk box: hung on boot 1, fine on boot 2 |
| `*_i-0d4d699481f4eea18_*` | the head c8g.metal-24xl box with 3 good boots: serial, boxchecks, SSM, ENA reset |
| `*_c7g.metal_*` | serial (attached after the loader), boxcheck, SSM, ENA reset |
| `*_c8g.large_*` | console, boxcheck, SSM, ENA reset |
| `trunkab-bf97d20ca6-timing-only.patch` | what the trunk A/B kernel adds to `bf97d20ca6` |

## Notes

- The first c9g swap overwrote the live `haiku.hpkg` with `cp`. packagefs then read garbage (`Failed to decompress chunk data: Bad data`) and the in-guest `shutdown -r` wedged, so the box was rebooted with `reboot-instances`. The later swaps write a new file and `mv` it over the old one.
- c8g.metal-24xl hangs on trunk too, so that hang is not from this PR. It is filed as #1219.
