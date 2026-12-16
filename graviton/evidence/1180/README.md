# #1180: PR #1268 hardware acceptance (head `60d41502db`)

us-east-2, 2026-12-16. Both instances are terminated. No AMI or snapshot was created, and nothing was staged in S3.

Method: each box was launched from the canonical AMI `ami-02db26ca181636cd2` with `haiku-launch`. I copied the loader (`BOOTAA64.EFI` sha256 `9b2ed736…`) and `haiku.hpkg` (`c4e0b359…`), both built from `60d41502db` with zstd 1.5.7 in `download/`, over EICE SSH, and installed them as root over SSM. `haiku-boot-cycle reboot,reboot` then ran while `haiku-serial-capture` recorded the console. Boot 1 is the first boot of the PR build; boot 2 is one more `reboot-instances`. After the last boot, `*_ssm-check.txt` shows that the installed `haiku.hpkg` has the build's sha256.

| machine | instance | result | files |
|---|---|---|---|
| c9g.metal-48xl | i-0ffa3e6b62254c3a4 | PASS: 2 good boots. All 6 ITSes up both times (`6 ITS(es) up in 6945493 us` / `7049576 us`). IORT: NVMe `segment 3 rid 0x500 -> ITS DeviceID 0x10500 on ITS id 3`, ENA `segment 2 rid 0x400 -> ITS DeviceID 0x400 on ITS id 4`. NVMe and ENA on MSI-X. 0 ITS errors (serial and syslog). Boot to app_server 277.8 s / 278.2 s. SSM Online after each boot | `*_i-0ffa3e6b62254c3a4_*` |
| c9g.large | i-0ffde90b0b4fabe73 | PASS: 2 good boots. 1 ITS (`ITS id 0, 1 of 1`). IORT: NVMe `rid 0x20 -> ITS DeviceID 0x20`, ENA `rid 0x2700 -> ITS DeviceID 0x2700`, both on ITS id 0. NVMe and ENA on MSI-X. 0 ITS errors. Boot to app_server 23.1 s / 22.4 s. SSM Online after each boot | `*_i-0ffde90b0b4fabe73_*` |

ITS geometry. These are the lines the device-table note in `gicv3_its_table.h` relies on, and they were identical in both boots.

c9g.metal-48xl, all six ITSes (ids 2, 3, 4, 5, 8, 11), each printed:

```
gicv3-its: ITS id N at ...: typer 0x4bf800026f33: itt entry size 4, 16 event id bits, 20 device id bits, pta 0, up to 512 collections
gicv3-its: device table: two-level, 16384 bytes, 20 DeviceID bits (ITS has 20), entry 8 bytes, granule 4096
```

c9g.large printed:

```
gicv3-its: ITS id 0 at 0x10080000: typer 0x1ef71: itt entry size 8, 16 event id bits, 16 device id bits, pta 0, up to 65536 collections
gicv3-its: device table: flat, 524288 bytes, 16 DeviceID bits (ITS has 16), entry 8 bytes, granule 65536
```

So c9g.metal-48xl has the same geometry as c8g.metal-24xl in `graviton/evidence/1172`: Devbits 20, a 4K granule, and a 16 KiB level-1 array. The Nitro box keeps its flat 512 KiB table.

The `*_ssm-check.txt` from c9g.large ends with `failed to run commands: exit status 1`. That status comes from the check's own last line, `grep -c` exiting 1 on a zero count of ITS error lines; the count it printed is `0`. Its first lines are `sysinfo` usage text, printed because `-kernel` is not a `sysinfo` option. The metal check was rewritten so it exits 0.

The serial captures start after the canonical boot, so the metal's has no loader banner (`capture partial`). Every kernel line from `Welcome to kernel debugger output!` on is there.
