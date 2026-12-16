# #1173: PR #1269 hardware acceptance (test build `45960d78cb`)

us-east-2, 2026-12-16. Every instance listed here is terminated, and the S3 staging prefix `fix-1173/` is deleted. No AMI was baked.

Method: each box was launched from the canonical AMI `ami-02db26ca181636cd2` with `haiku-launch`. Over EICE SSH plus SSM, I swapped in the loader (`BOOTAA64.EFI` sha256 `9b2ed736…`) and `haiku.hpkg` (`b933e892…`). Both were built from `45960d78cb` with zstd 1.5.7 in `download/`. Then `haiku-boot-cycle` rebooted each box while `haiku-serial-capture` recorded the serial console.

| machine | instance | result | files |
|---|---|---|---|
| c9g.metal-48xl | i-03e92d3383d6a0447 | PASS: 2 good `reboot-instances` boots. 2 segments both times, 8 `early: pulling page` lines per boot (trunk: 22447), ENA `pre-query DMA buffers end at 0x40013de1000, inside the device's 48 bits`, 192 CPUs, boot to app_server 259.7 s / 260.5 s, SSM Online after each | `*_i-03e92d3383d6a0447_*` |
| c9g.large | i-00e2cd973d9487410 | PASS: 2 good `reboot-instances` boots, 2 segments both times, boot to app_server 22.8 s / 23.8 s, SSM Online after each | `*_i-00e2cd973d9487410_*` |
| c7g.metal | i-0f5fee7c0f6b694f2 | PASS: 1 good `reboot-instances` boot, 3 segments including the 2 GiB at `0x81_0000_0000`. The memory max went from 135278538752 bytes (trunk, `evidence/1161`) to 137426022400 bytes, an increase of exactly 2 GiB. A 124 GiB RAM-disk fill allocated past that, then freed. Boot to app_server 28.9 s, SSM Online | `*_i-0f5fee7c0f6b694f2_*` |

Segment lines:

```
c9g.metal-48xl  vm_page: 2 segment(s), 100660480 pages (7679 MiB of vm_page) for 2293749 MiB of physical span
                vm_page: segment 0: 0x40000b00000 - 0x43000000000
                vm_page: segment 1: 0x60000000000 - 0x63000000000
c9g.large       vm_page: 2 segment(s), 1015808 pages (77 MiB of vm_page) for 18304 MiB of physical span
                vm_page: segment 0: 0x40000000 - 0x80000000
                vm_page: segment 1: 0x400000000 - 0x4b8000000
c7g.metal       vm_page: 3 segment(s), 33553152 pages (2559 MiB of vm_page) for 530427 MiB of physical span
                vm_page: segment 0: 0x500000 - 0x80000000
                vm_page: segment 1: 0x100000000 - 0x2000000000
                vm_page: segment 2: 0x8100000000 - 0x8180000000
```

c7g.metal tail allocation (`*_tail-alloc.txt`): I created eight 15.5 GiB RAM disks and filled each with `dd`. At the peak, `sysinfo -mem` reported `used/max 136079056896 / 137426022400`. That is more than trunk's whole `max`, so at least 0.75 GiB of the used pages came from segment 2. After the disks were deleted, `used` was back to 2933469184. Syslog had 0 `hole between vm_page segments` lines and no panic.

The serial captures start after the canonical boot, so they hold no loader banner (`capture partial: no loader banner`). Every kernel line from `Welcome to kernel debugger output!` on is captured.

Not banked: my first c9g.large swap (`i-0e5b1333c7f5e2067`) used a `haiku.hpkg` built without the zstd build feature, because `zstd_devel` was missing from `download/`. packagefs then refused every zstd package (`Operation not supported`), and `launch_daemon` could not find `libstdc++.so.6`. It was a build-setup mistake, not a code fault: that boot's kernel logged the same 2 segments. The box was terminated, and the image was rebuilt with zstd and used for every row above.
