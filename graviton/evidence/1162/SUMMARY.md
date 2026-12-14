# #1162 hardware runs (PR #1163: baa0b3f519, then merged head 875d4105f7)

us-east-2, canonical AMI `ami-079d827ec4e1989ea`, transport SSM (`graviton/scripts/ssm-run`) and SSH over EICE.

Method: on each box I replaced the haiku package's `kernel_arm64` and all 107 kernel add-ons with one tree's build (`package extract`, overwrite, `package create`). I also replaced the ESP's `EFI/BOOT/BOOTAA64.EFI` with that tree's `haiku_loader.efi`, then rebooted.

- **Arm A** is trunk `c9d830faaa`. Its loader is byte-identical to the AMI's (`530d6d29…`).
- **Arm B** is `kvm/m0-1162` at `baa0b3f519`: kernel `41ce0df2…`, loader `2a92e07c…`.
- Arm B also puts a ramfs whose site table labels are renamed into `/boot/system/non-packaged`. The checker reports it as `FAIL` (3 unrecorded accesses).

Both trees use `HAIKU_REVISION=hrev59996` with the zstd build feature. Without zstd, packagefs cannot read the canonical packages.

Instances (all terminated):

| Instance | Type | Ran at |
|---|---|---|
| `i-0594277a16829c02c` | c8g.large, Neoverse-V2 | EL1 |
| `i-07d6d4c2ebbf18626` | c7g.metal, Neoverse-V1, 64 CPUs | EL2 (VHE) |

## Acceptance (arm B)

| Check | c7g.metal (EL2) | c8g.large (EL1) |
|---|---|---|
| boot, SSM | yes | yes |
| syslog | `VHE host, thread pointer in TPIDR_EL2 (702 kernel sites patched)` | `thread pointer in TPIDR_EL1` |
| `arm64_hyp_check all` | 64 CPUs at EL2, every check PASS: TPIDR_EL2 = thread, TPIDR_EL1 = 0, VBAR, CNTHCTL_EL2 = 0xc02 and CNTVOFF_EL2 = 0, ICC_SRE_EL2 = 0xf and ICH_HCR_EL2 = 0, erratum active, vector self-test 64/64, one forwarded exception per CPU | 2 CPUs at EL1, all PASS, self-test SKIP (not EL2) |
| self-test, 8 repeats | 8/8 PASS on 64/64 CPUs | SKIP |
| add-on without a site table | refused at boot and on mount, with a "Rebuild it with the arm64 kernel add-on glue" message. The mount still succeeds through the packaged, glued ramfs | loads (EL1, no change) |
| external abort / panic in syslog | none | none |
| pkgman refresh/install/uninstall | OK | OK |
| SSH (EICE) | not run | OK |
| ena/NVMe soak | not run | 5 × 1 GiB S3 download sha OK, 4 GiB NVMe write/copy/read-back OK, no ena/nvme errors, 1042 s |

## Before/after (wall clock, medians of per-series medians)

Each `arm64_hyp_bench` series is `-r 7`; each `ctxsw988` series is `-r 15`.

| Box | Metric | A trunk | B branch | B vs A |
|---|---|---|---|---|
| c8g.large | syscall | 175.1 ns | 175.1 ns | 0 |
| c8g.large | sem ping-pong | 15295 ns | 15480 ns | +1.2% |
| c8g.large | ping-pong cpu0 | 9277 ns | 9388 ns | +1.2% |
| c8g.large | ctxsw988 ping-pong | 15229 ns | 15385 ns | +1.0% |
| c8g.large | ctxsw988 yield | 1035546/s | 1032122/s | −0.3% |
| c7g.metal | syscall | 199.4 ns | 198.3 ns | −0.6% |
| c7g.metal | sem ping-pong | 7205 ns | 7108 ns | −1.3% |
| c7g.metal | ping-pong cpu0 | 2630 ns | 2629 ns | 0 |
| c7g.metal | ctxsw988 ping-pong (9 series) | 6907 ns | 6988 ns | +1.2% |
| c7g.metal | ctxsw988 yield (9 series) | 520157/s | 512866/s | −1.4% (noise, see below) |

On c8g there are 3 series per metric; on metal, 3 per `arm64_hyp_bench` metric.

- **Metal yield.** Each arm has 9 series (3 from the bench run, 6 extra); they range 436k–665k/s on A and 441k–662k/s on B. The medians are 520k/s (A) and 513k/s (B), a −1.4% difference, well inside the spread.
- **c8g ping-pong.** B is about 1% slower than A. Arm B also enables the erratum 4118414 workaround on V2 (repeated broadcast TLBI), which trunk lacks.

## Merged head (arm C, 875d4105f7)

After these runs, #1168 (the fix for #1167: zero the empty TTBR0 table, reserve ASID 0) landed on `graviton` and conflicted in `arch_cpu.cpp`. I merged `graviton` into the branch, keeping both per-CPU calls. I then reran on two fresh boxes from the canonical AMI with the same method: kernel `45ad7fea…`, loader unchanged (`2a92e07c…`).

Instances, both terminated: `i-0cc39f64e2161ec72` (c8g.large) and `i-06806760b7bc9754b` (c7g.metal).

| Check | c7g.metal (EL2) | c8g.large (EL1) |
|---|---|---|
| `arm64_hyp_check all` | 64 CPUs at EL2, every check PASS, self-test 64/64 | 2 CPUs at EL1, all PASS |
| self-test, 8 repeats | 8/8 PASS on 64/64 | SKIP |
| ramfs without a site table | refused | loads |
| external abort / panic | none | none |
| pkgman | OK | OK |
| SSH (EICE) | not run | OK |
| ena/NVMe soak | not run | 5 × 1 GiB sha OK, 4 GiB read-back OK, no driver errors, 960 s |

Bench, medians of 3 series. These are fresh boxes, so compare them loosely with the A columns above.

| Box | syscall | sem ping-pong | ping-pong cpu0 | ctxsw988 ping-pong | ctxsw988 yield |
|---|---|---|---|---|---|
| c8g.large | 174.2 ns | 15036 ns | 9284 ns | 15135 ns | 1016617/s |
| c7g.metal | 195.0 ns | 7116 ns | 2617 ns | 6850 ns | 524884/s |

Files: `*_setup-C.log`, `*_repack-C.log`, `*_checkC.log`, `*_pkgman-C.log`, `*_bench-C.log`, `*_soak-C.log`, `*_ssh-C.log`.

## Files

| File | What |
|---|---|
| `*_setup.log` | toolchain and `ctxsw988` build |
| `*_repack-A.log`, `*_repack-B.log`, `*_repack-A2.log` | installs |
| `*_bench-A.log`, `*_bench-B.log` | `arm64_hyp_bench` and `ctxsw988` |
| `*_yield-A.log`, `*_yield-B.log` | extra `ctxsw988` series on metal |
| `*_checkB.log` | acceptance |
| `*_pkgman.log`, `*_ssh.log`, `*_soak.log` | c8g extras |

## Follow-up: TTBR0 install before the EL2 per-CPU setup (kvm/1162-ttbr0-order, f3e82653bc)

On secondary CPUs, `arch_cpu_init_percpu()` now runs the #1168 empty-table install and its TLB flush before `arm64_hyp_init_percpu()`. The tree is `graviton` d4129e7aa0 plus that one change.

- **QEMU** (`*_qemu_ttbr0-order-*.log`): no FAIL, no panic, no external abort.
  - EL1: all PASS, self-test SKIP.
  - EL2 with `-cpu neoverse-n1` and with `-cpu max`: all PASS, self-test 4/4 CPUs, 8/8 repeats, ramfs without a site table refused.
- **c7g.metal** `i-076e35c60bacd1493`, now terminated (`*_checkD.log`): kernel `10427720…`.
  - `arm64_hyp_check all`: 64 CPUs at EL2, every check PASS, self-test 64/64.
  - Self-test repeats: 8/8 PASS on 64/64.
  - The ramfs without a site table is refused.
  - No external abort or panic.
