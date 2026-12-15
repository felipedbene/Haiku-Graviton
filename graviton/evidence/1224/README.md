# #1224 hardware run

us-east-2, 2026-12-15. One c8g.large (Graviton4, Nitro, 2 vCPUs), `i-0ad4e83b28a270dc2`.

## Image

The loader (`f2d4a68e207c10d8…`) and `haiku.hpkg` (`bfe416fd3209cdc9…`) were built from `fix/1224-1223-leftovers` at `cffd6f9dc2`. They were installed on a c8g.large launched from the canonical `ami-08bc39d16d7704259`: the loader was written to a temporary name and `mv`ed over `BOOTAA64.EFI`, and the hpkg was copied to a temporary name and `mv`ed over the live package. After one reboot showed `debeos-r70911-gcffd6f9dc2` and SSM Online, that box was imaged as the test AMI `ami-061e00441eb448b0d`. The test box was launched from it with `haiku-launch --ami`. The revision line `debeos-r70911-gcffd6f9dc2` is in the serial for boots A2, B and C (the three boots whose loader banner was captured). For A1 it is in the console file. A3 has no revision line in either the serial or the console file. A3 is the same instance and disk, booted 25 s after A2 with no change in between.

The boots were driven and classified by the committed harness, `graviton/scripts/haiku-boot-cycle`, reading `graviton/scripts/haiku-serial-capture`'s capture.

## Boots

`*_boots.txt` has the harness lines. Each run numbers its boots from 1, so each line is prefixed with its run (A, B or C). These lines come from the harness at `cffd6f9dc2`, which printed `rwp-lines 0` / `guard-lines 0` even when GIC init was not in the capture. For A1 and A3, read those counts as unseen in the serial. The harness now prints `unseen` in that case.

| run | how | kernel settings | result |
|---|---|---|---|
| A | launch, `reboot-instances`, stop/start | none | 3 good: app_server, SSM Online after each trigger, SSH login. GIC init was seen for A2 (serial: 0 RWP, 0 guard lines) and A1 (console file only: 0 RWP, 0 guard lines). It was not seen for A3: the serial attached after GIC init and the console file is empty, so A3 has no RWP or guard evidence |
| B | `reboot-instances` | `gicv3_test_skip_ici_cpu off` and `smp_test_early_call_mismatch_cpu off` | good (23.7 s to app_server, SSM Online); both values logged and ignored |
| C | `reboot-instances` | `smp_test_early_call_mismatch_cpu 1` | PANIC naming cpu 1, as intended |

Run B printed:

```
smp: test: ignoring smp_test_early_call_mismatch_cpu "off": not a cpu number from 1 to 1
gicv3: test: ignoring gicv3_test_skip_ici_cpu "off": not a cpu number below 2
```

Before this change, `off` parsed as CPU 0 and panicked the boot CPU on every boot.

Run C printed:

```
smp: test: cpu 1 will keep a stale record of the next early call
PANIC: call_all_cpus_early: cpu 1 ran 0x0000000000000000(0x0000000000000000) instead of 0xffff00000018e0ac(0xffff000000a62400)
```

The stack trace in KDL shows the panic coming from the `GICv3InterruptController` constructor's `call_all_cpus_sync()` (the GIC per-CPU init), via `arch_int_init_post_vm()`. That is the first early call on arm64, so the stale record CPU 1 kept is the empty one (`0x0(0x0)`). Before this hook, the `call_all_cpus_early()` mismatch panic (24476e96e2) had never fired.

## Harness fixes seen in this run

- **Trigger time from the API.** The launch and stop/start lines say `trigger … (api)`: the instance's `LaunchTime`. The reboot lines say `(local)`, because a reboot has no API timestamp.
- **Fallback to the full serial capture.** On boot A3 (stop/start) the console attached at 16:48:07, 4 s after StartInstances, and the loader banner had already gone by. The harness classified the boot from the serial capture after the trigger, which reaches app_server, and marked it `capture partial`. EC2's `get-console-output --latest` for that boot, saved as `*_boot3-stop-start_console.txt`, was empty. The old harness classified from that output, so it would have logged this boot as a HANG, the same false HANG it logged on c8g.4xlarge in #1219. Boot A1 (launch) had the same partial capture, with the console attached 20 s after launch.

## Files

- `*_serial.txt`: the whole capture, unfiltered (this box printed none of the USB allocator noise filtered from the #1219 serials). `# sercap connect` and `# serial session ended` lines mark where the console attached and dropped.
- `*_boots.txt`: the harness results.
- `*_boot1-launch_console.txt`, `*_boot3-stop-start_console.txt`: `get-console-output --latest` for the two boots whose banner the capture missed. These are supplementary evidence only.

After the run, both instances (staging and test), the test AMI and its snapshot were deleted.
