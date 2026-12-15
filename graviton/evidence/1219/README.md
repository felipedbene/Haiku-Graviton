# #1219 hardware runs

us-east-2, 2026-12-15.

## Hunt: guard-only trunk build

These files are named `*_trunk-guard_*`. The build is trunk `0aff58efc2` with **no fix**. On top of trunk it reads back every CPU's ICI enable after GIC init and again after ITS init, and records which early call each CPU ran.

- `20261215T0619Z_i-0504ed8d6b074ab69_c9g.metal-48xl_…`: the guard fired on the first reboot, with 116 of 192 CPUs missing the ICI.
- `20261215T0613Z_i-080a92e7604de8c46_…` and `…_i-03a09d66e3f34166d_…` (both c8g.metal-24xl): the guard fired on the fourth boot, which was a reboot. CPUs 64–95 were missing the ICI on both boxes.
- `20261215T0556Z_i-0504ed8d6b074ab69_c9g.metal-48xl_trunk-guard_launch_hang-serial.txt`: the first boot hung after `allocate_commpage_entry(5, 16)` with every ICI enabled.

Every CPU the guard flagged had run the *previous* early call (the GIC per-CPU init) under the current call's sequence number. That is the `call_all_cpus_early()` publication race.

## Acceptance run 2: PR #1223 head `15c58201ef` (pass rule: SSM Online)

This rerun applies the acceptance rule from the #1219 brief: a boot passes only when **its serial reaches app_server** and **SSM reports `PingStatus` `Online` with a `LastPingDateTime` later than the boot's trigger** (the launch, the `reboot-instances` or in-guest `shutdown -r` call, or the StartInstances call). Each boot also gets an SSH login (`echo LOGIN-OK` over EICE), which is recorded but does not decide the result. The files are named `*_pr1223-15c58201ef_ssm_*`.

Image: the loader (`fbb05d1db2c99137…`) and `haiku.hpkg` (`56ce030d6402befa…`, with zstd in the package set) were built in a worktree of `fix/1219-c8g-metal-hang` at `15c58201ef` and installed on a c8g.large launched from the canonical `ami-0883fe98dbcfd649d`. The loader was written to a temporary name and then `mv`ed over `BOOTAA64.EFI`; the hpkg was handled the same way, `mv`ed over the live package. After one reboot showed `Haiku revision: debeos-r70895-g15c58201ef` and SSM Online, the box was imaged as the test AMI `ami-07003270a26687ac6`. Every box below was launched from that AMI with `haiku-launch --ami`. All serials show only `g15c58201ef`.

| type | instance | boots (how) | hangs / panics | RWP / guard lines | boot to app_server |
|---|---|---|---|---|---|
| c8g.metal-24xl | i-0cc31c59530808bc5 | 10 (launch, 4 `reboot-instances`, 3 in-guest, 2 stop/start) | 0 / 0 | 0 / 0 | 95.7–99.0 s |
| c8g.metal-24xl | i-03c1d43e569438397 | 10 (same mix) | 0 / 0 | 0 / 0 | 96.1–97.6 s |
| c8g.metal-24xl | i-032f67f0d1fa3f4bb | 10 (same mix) | 0 / 0 | 0 / 0 | 96.3–98.0 s |
| c9g.metal-48xl | i-0a5e4e08a2eb88e7d | 7 (launch, 3 `reboot-instances`, 2 in-guest, 1 stop/start) | 0 / 0 | 0 / 0 | 277.2–277.8 s |
| c7g.metal | i-07cb51b02b23460bb | 4 (launch, reboot, in-guest, stop/start) | 0 / 0 | 0 / 0 | 29.3–30.6 s |
| c8g.large (Nitro) | i-03125d87542fd9f0a | 4 (launch, reboot, in-guest, stop/start) | 0 / 0 | 0 / 0 | 21.9–23.9 s |
| c8g.4xlarge (Nitro, 16 vCPUs) | i-09edf8b71accf3c0a | 7 (launch, 2 reboot, 2 in-guest, 2 stop/start) | 0 / 0 | 0 / 0 | 20.0–20.5 s |

**Totals, run 2:** c8g.metal-24xl 30 boots on 3 hosts, c9g.metal-48xl 7, c7g.metal 4, Nitro VMs 11. That is 0 hangs, 0 PANIC/KDL, 0 RWP timeouts and 0 guard lines in any capture. Every c8g.metal-24xl boot was captured from the loader banner on (10 revision lines per host).

Boots that needed a hand classification (the reason is written in each one's `_boots.txt` line):

- **c8g.4xlarge boots 4 and 7 (stop/start).** The harness logged them as HANG, and both were false. On a VM that boots this fast, the serial console reattaches after the loader banner, so the driver falls back to `get-console-output --latest`. For boot 4 that snapshot ran from UEFI to `remote_broker` with no `app_server` line in it. For boot 7 it was stale and ended at packagefs. My own capture shows both boots reaching app_server / `remote_broker` within seconds of StartInstances. SSM pinged Online after the start (10:19:30 vs Start 09:48:15; 10:36:21 vs Start 10:24:00), and SSH logged in.
- **c9g.metal-48xl boot 4 (stop/start).** The serial reattached at the loader's smbios scan, 9 s after StartInstances, so the banner was missed. The capture from there covers all 6 ITSes up, app_server at 10:17:54 and `remote_broker`, with no guard or RWP lines. SSM went Online after the start. The cycle was then restarted for boots 5–7.

### Guard test hook (run 2)

`…_c7g.metal_pr1223-15c58201ef_testhook-skip-ici-cpu37_serial-filtered.txt`: after its 4 boots, `gicv3_test_skip_ici_cpu 37` was appended to `/boot/home/config/settings/kernel/drivers/kernel` on i-07cb51b02b23460bb, followed by `reboot-instances`:

```
gicv3: test: not enabling the ICI on cpu 37
gicv3: cpu 37 has interrupt 0 disabled: isenabler0 0x0, gicr_ctlr 0x4
PANIC: gicv3: interrupt 0 is disabled on 1 of 64 cpus, first cpu 37
```

Filtering is the same as in run 1 (see Files below). After run 2, every instance, the test AMI and its snapshot were deleted.

## Acceptance run 1: PR #1223 head `15c58201ef` (pass rule: SSH login)

All three artifacts were built from `fix/1219-c8g-metal-hang` at `15c58201ef`, with zstd in the package set:

- loader `fbb05d1db2c99137…`
- `kernel_arm64`
- `haiku.hpkg` `c75e583f329bade1…`

They were installed into the canonical AMI `ami-0883fe98dbcfd649d` on a c8g.large. The hpkg was copied to a temporary name and then `mv`ed over the live package. That box was imaged into the test AMI `ami-0f2c6b4645750513f`, and every other box below was launched from it with `--ami`.

A boot counts as **good** when:

- its serial reaches app_server; and
- an SSH login (`echo LOGIN-OK` over EICE) succeeds.

`rwp-lines` counts `GICR_CTLR.RWP` timeout lines in that boot's serial. `guard-lines` counts these lines: `gicv3: cpu N …`, `is disabled on`, `call_all_cpus_early:` and `gicv3: test:`.

**Boot time** is measured from the loader banner to the first app_server line.

The **trunk** baseline is `0aff58efc2`, installed on the same box after the PR boots with the same method.

| type | host | PR boots (how) | hangs / panics | RWP / guard lines | boot time PR | boot time trunk |
|---|---|---|---|---|---|---|
| c8g.metal-24xl | i-01ea4e1b754a091da | 10 (1 launch, 4 reboot-instances, 3 in-guest `shutdown -r`, 2 stop/start) | 0 / 0 | 0 / 0 | 96.2–97.2 s | — |
| c8g.metal-24xl | i-029aaeb5871d5b96d | 10 (same mix) | 0 / 0 | 0 / 0 | 96.3–97.0 s | 96.9, 97.0 s |
| c8g.metal-24xl | i-03aecfa382a24d926 | 10 (same mix) | 0 / 0 | 0 / 0 | 96.1–97.3 s; first boot 99.1 s | — |
| c8g.metal-24xl | i-0950de10338df7384 | 4 (launch, reboot, in-guest, stop/start) | 0 / 0 | 0 / 0 | 95.8–97.2 s; first boot 103.1 s | — |
| c9g.metal-48xl | i-05be081ba9c18e931 | 7 (1 launch, 2 reboot-instances, 2 in-guest, 2 stop/start) | 0 / 0 | 0 / 0 | 276.3–277.6 s | 277.5, 277.4 s |
| c7g.metal | i-08255eb9e99d7659d | 4 (launch, reboot, in-guest, stop/start) | 0 / 0 | 0 / 0 | 29.0–29.9 s | 29.9, 29.6 s |
| c8g.large (Nitro) | i-0abd431c50418e8c1 | 3 (in-guest, reboot, stop/start) | 0 / 0 | 0 / 0 | 23.4, 23.7 s | 24.1, 22.5, 23.6 s |
| c8g.16xlarge (Nitro, 64 vCPUs) | i-09b1b316850ff927f | 4 (launch, reboot, in-guest, stop/start) | 0 / 0 | 0 / 0 | 27.1, 27.8 s | 27.8, 27.7 s |

**Totals:** c8g.metal-24xl, 34 boots on 4 hosts; c9g.metal-48xl, 7; c7g.metal, 4; Nitro VMs, 7. That is 0 hangs, 0 panics, 0 RWP timeouts and 0 guard lines.

The earlier guard-only trunk serials on c8g.metal-24xl took 96.0–99.1 s, which matches the PR.

### Boots without a complete loader-to-login serial

On these boots the EC2 serial console attached after the loader banner, so no boot time is given for them:

- the launch boot of i-01ea4e1b754a091da, i-029aaeb5871d5b96d, i-05be081ba9c18e931, i-08255eb9e99d7659d and i-09b1b316850ff927f;
- the stop/start boots of the c9g (boots 4 and 7, which reattached 5–8 s after start);
- the stop/start boots of both Nitro VMs.

The kernel's GIC and ITS bring-up and the app_server and login checks are in the capture for every boot except the Nitro stop/start ones. Those were classified from `get-console-output --latest` plus the SSH login. The launch boots of i-03aecfa382a24d926 and i-0950de10338df7384 have the full serial from the loader on.

### Guard test hook

`…_testhook-skip-ici-cpu57-serial.txt`: `gicv3_test_skip_ici_cpu 57` was written to `/boot/home/config/settings/kernel/drivers/kernel` on i-01ea4e1b754a091da, followed by `reboot-instances`. The same boot is also the **last boot in that box's run 1 serial** (`20261215T0651Z_i-01ea4e1b754a091da_c8g.metal-24xl_pr1223-15c58201ef_serial-filtered.txt`, from the loader banner at 07:52:12 to the end of the file). It is an 11th boot, after the 10 PR boots in `…_boots.txt`, and it is not one of them: its panic is the test hook working, not a failed boot. The boot printed:

```
gicv3: test: not enabling the ICI on cpu 57
gicv3: cpu 57 has interrupt 0 disabled: isenabler0 0x0, gicr_ctlr 0x6
PANIC: gicv3: interrupt 0 is disabled on 1 of 96 cpus, first cpu 57
```

### Files

Each box has two files:

- `*_serial-filtered.txt`: the whole capture, with these lines removed: the pre-existing USB allocator spam (`vm_page_allocate_page_run`, `PMA`, `usb error stack`, `loading dependent module bus_managers/usb`) and `Last message repeated`. `# sercap connect` lines mark where the console attached again. Trunk baseline boots, where present, are at the end. Their `Haiku revision:` line reads `g0aff58efc2`, where the PR boots read `g15c58201ef`.
- `*_boots.txt`: the per-boot classification lines for the PR boots.

After the runs, every instance, the test AMI and its snapshot were deleted. These files carry no `_ssm_` tag in their names.
