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
| `*_haiku-fix_reboot-stop.txt` (one per metal type) | PR #1214 on hardware: `rtest.sh` summaries per `reboot-instances` / `stop-instances`, plus the timestamped serial capture (seconds since the EC2 request) |
| `*_c8g.large_haiku-fix_reboot-stop-b2b.txt` | the same on Nitro, plus a back-to-back request and SSM state afterwards |
| `*_c8g.large_canonical-baseline_reboot-stop.txt` | unchanged canonical image on Nitro, for timing |
| `*_haiku-fix_repeated-shutdown.txt` | 5 concurrent power_daemon-equivalent `ShutDown(false)` calls |
| `*_hang-serial.txt` | the two boots that hung after ITS bring-up (#1219), from the loader to the last line |
| `*_ssm-online.txt` | `describe-instance-information` for the metal boxes after the reboot/stop runs and after the final boot, plus a final-boot syslog check |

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

## PR #1214 on hardware

Image `ami-034aaff0705aa1813` (deregistered afterwards): canonical `ami-0883fe98dbcfd649d` plus the #1206 loader,
`haiku.hpkg` from `66ec0113b4` (kernel sources identical to trunk `bf97d20ca6`), and `pl061_acpi_event` built from
PR head `3d55b1317e` in `/boot/system/non-packaged/add-ons/kernel/drivers/power/`. `listimage` showed that copy
loaded on every box. The serial console was captured from first boot. Times are seconds after the EC2 request,
on the host clock: from the timestamped capture where there is one, otherwise from `rtest.sh`'s 1 s poll.

| type | request | `pl061: pin N signalled` | `could not queue` / unhandled | guest serial goes quiet | EC2 result |
|---|---|---|---|---|---|
| c9g.metal-48xl | `reboot-instances` #1 | 1 (pin 0, +3 s) | 0 / 0 | — (capture block-buffered) | next firmware output +238 s |
| c9g.metal-48xl | `reboot-instances` #2 | 1 (pin 0, +1 s) | 0 / 0 | +1 s | next firmware output +240 s |
| c9g.metal-48xl | `stop-instances` | 1 (pin 0, +2 s) | 0 / 0 | +2 s | `stopped` at +256 s |
| c8g.metal-24xl | `reboot-instances` | 1 (pin 0, +3 s) | 0 / 0 | — (capture block-buffered) | next firmware output +238 s |
| c8g.metal-24xl | `stop-instances` | 1 (pin 0, +1 s) | 0 / 0 | +1 s | `stopped` at +238 s |
| c7g.metal | `reboot-instances` | 1 (pin 0, +3 s) | 0 / 0 | — (capture block-buffered) | next firmware output +309 s |
| c7g.metal | `stop-instances` | 1 (pin 0, +1 s) | 0 / 0 | +1 s | `stopped` at +351 s |
| c8g.large (Nitro) | `reboot-instances` | 1 (pin 3, +3 s) | 0 / 0 | — | next boot +7 s (canonical: +9 s) |
| c8g.large (Nitro) | `stop-instances` | 1 (pin 3, +4 s) | 0 / 0 | — | `stopped` at +10 s (canonical: +18 s) |
| c8g.large (Nitro) | 2 × `reboot-instances`, 4 s apart | 1 (pin 3, +3 s) | 0 / 0 | — | one reboot, next boot +7 s, SSM Online |

On metal the guest prints a heartbeat or app_server line every second. That output stops within 1–2 s of the
press, so the guest powers off at once. EC2 then takes 4–6 min to power-cycle a metal host whatever the guest does
(the Linux reference took ~252 s from request to the next boot). Before the fix the guest never powered off and EC2
reset it at about the same time, so the time to the next boot cannot tell the two apart; the serial and the BFS log
can. A press caught mid-burst on c9g produced exactly one `_E00` run, because the box was gone before the 1 s
hold-off ran out. No livelock: the interrupt fired once and the serial kept going until power-off.

Clean shutdown: `bfs: replay` appears only on each box's first boot from the `--no-reboot` AMI. No boot after a
`reboot-instances` or `stop-instances` replayed the log (checked on serial where the boot was captured, otherwise
from syslog over SSM). c9g's last boot
(after `stop-instances` + `start-instances`) mounted cleanly, armed pin 0 on SPI 291 and was SSM Online
(`*_ssm-online.txt`). SSM also ran commands on c9g's boot after reboot #1 (the heartbeat in reboot #2's capture).

Repeated `ShutDown(false)`: five concurrent `shutdown` calls (the same `ShutDown(false, false, false)` power_daemon
makes): one was accepted and four got `B_SHUTTING_DOWN` straight back. Registrar refuses a second request while a
`ShutdownProcess` exists (`Registrar::_HandleShutDown`). On hardware every request produced one dispatch anyway.

Boot hangs not caused by this driver (pl061 had not loaded yet in any of them):
- c8g.metal-24xl boot 2 and c9g.metal-48xl boot 3, both right after a `reboot-instances` power cycle, stopped after
  `allocate_commpage_entry(3, 4)`. That is #1219 (`*_hang-serial.txt`).
- c8g.metal-24xl boot 5 (after `stop-instances`) went `impaired`. EC2's console output stopped at
  `get_boot_partitions(): boot method type: 0`, before NVMe publication. Only that snapshot exists
  (`*_boot5-hang-console-output.txt`); the serial session recorded nothing for that boot.
