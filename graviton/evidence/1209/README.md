# #1209: EC2 reboot / stop on Graviton metal — the power-button pin

us-east-2, 2026-12-15. Amazon Linux 2023 (kernel 6.18.65) reference boxes, read-only
measurements; every instance is terminated.

## Files

| file | what |
|---|---|
| `*_c9g.metal-48xl_linux-reference_reboot-burst.txt` | `\_SB.GPO0` / `PWRB` from the DSDT, and the pin-0 interrupt count sampled every 200 ms across two `aws ec2 reboot-instances` |
| `*_c8g.metal-24xl_linux-reference_reboot-burst.txt` | the same for c8g.metal-24xl (one reboot, power key ignored) |
| `*_c7g.metal_linux-reference_reboot-burst.txt` | the same for c7g.metal (one reboot, power key ignored) |
| `*_haiku-pl061-selftest--mutate.txt` | `graviton/scripts/haiku-pl061-selftest --mutate`: the real gate and the driver's interrupt, dispatch, timer, arm and uninit functions compiled against a kernel shim and a PL061 register model; 9 mutations (8 of driver or gate code, including the pre-#1209 driver itself; 1 of the register model) |

## What the platform sends

All three metal types have the same firmware shape: a PL061 (`ARMH0061`) whose `_AEI`
lists pin 0, `GpioInt (Edge, ActiveHigh)`, `_E00` doing `Notify (PWRB, 0x80)`, and a
level SPI (c9g 0x123 = 291, c8g 0x16E = 366). What differs is how many edges one EC2
reboot request puts on pin 0:

| type | pin-0 interrupts per `reboot-instances` | duration |
|---|---|---|
| c7g.metal | 1 | — |
| c8g.metal-24xl | 20 | < 200 ms |
| c9g.metal-48xl | 4.1 M and 36 M (two trials) | 2 s and 22 s, ~1.65 M/s |

Linux survives the c9g burst because its ACPI GPIO event handler is a oneshot threaded
IRQ: the burst coalesces into a handful of `_E00` runs and logind powers off ~15 s later;
EC2 then powers the instance back on.

DeBeOS before the fix queued one DPC per interrupt on a 64-slot queue
(`src/add-ons/kernel/generic/dpc/dpc.c`, `DPC_QUEUE_SIZE`), so on c9g the queue was full
within microseconds and every further edge logged `pl061: could not queue the event
dispatch` from interrupt context. The selftest's `legacy` mutation compiles that driver
(trunk `bf97d20ca6`) and replays the measured burst on it: 36.6 M queue failures, 109 k
method runs.
