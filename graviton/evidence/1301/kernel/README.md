# #1301 PR 2: hardware acceptance for the kernel default fd limit (256 -> 1024)

This was run on 2026-12-18 in us-east-2 on the canonical AMI ami-0fed2eac2fa3876b4 (haiku-oven-1797612749). Each box ran both arms in turn on the same instance. Only `kernel_arm64` changed between the two arms.

| Box | Instance | CPUs |
|---|---|---|
| c9g.large (Nitro, EL1) | i-01e27bcd66e775c12 (`1301-k-large`) | 2 |
| c9g.metal-48xl (metal, EL2) | i-06b876b459853c6b3 (`1301-k-metal`) | 192 Neoverse-V3 |

Both instances are terminated. The staging prefix `s3://haiku-graviton-<ACCOUNT_ID>-us-east-2/s1301k/` is deleted. The test copies were removed after each round.

## Arms

| Arm | Built from | `kernel_arm64` sha256 |
|---|---|---|
| trunk | `origin/graviton` 039f825880 (the same tree with trunk's `vfs.h`) | a18803fa3ea4c4f604cb1bd84951c8731e761e4731b0157b2a59b3517d2411f4 |
| fix | PR head (kernel source identical from 89885f652e onward) | af98e930b3e0e1fd830f2d2946a3eab28cad50e97323d4a8c66984a8881ac17c |

Both kernels come from the same worktree and toolchain with `jam -q kernel_arm64`. [repack.sh](repack.sh) puts each kernel into a pristine copy of `haiku-r1~beta6_hrev59996-1-arm64.hpkg`, using the method of `graviton/evidence/1279`, and then `reboot-instances`. Each log shows the sha256 of the kernel inside the active package.

[tests.sh](tests.sh) ran in the SSM shell after each boot:
- the readings and the non-root shell, via [asuser1301.c](asuser1301.c) as uid 999, the image's only other account (`sshd`);
- [fdmax1301.c](fdmax1301.c);
- three runs of 10 000× fork+exec of `/bin/true` ([forkexec1301.c](forkexec1301.c));
- three runs of 1000× Python `subprocess.run(["/bin/true"])`;
- kernel-team heap and slab areas from `listarea 1`;
- on metal, 5 rounds of aws_cli: 430 MB up, then down with a sha256 check;
- `checkfs -c /boot`.

[ssh-timing.sh](ssh-timing.sh) read the limit in a `haiku-ssh` login shell and timed 10 logins through EICE.

The trunk-arm run used an earlier `tests.sh`. Two of its lines failed (`uptime` does not exist on Haiku, and an awk area total). Those lines are dropped from the current script, and no other test line changed. The account id in the bucket name is now `$ACCOUNT_ID`. The tests used gcc, binutils and haiku_devel installed with `pkgman`, and `aws_cli-2.44.0-5` from green, which is the hpkg from before PR 1.

## Results

| Check | trunk large | fix large | trunk metal | fix metal |
|---|---|---|---|---|
| SSM shell `ulimit -n` / `-Hn` | 256 / 8192 | **1024 / 8192** | 256 / 8192 | **1024 / 8192** |
| `haiku-ssh` login shell (parent `sshd`, a launch_daemon service) | 256 / 8192 | **1024 / 8192** | 256 / 8192 | **1024 / 8192** |
| non-root shell (uid 999) | 256 / 8192 | **1024 / 8192** | 256 / 8192 | **1024 / 8192** |
| uid 999: soft to 8192 / hard above 8192 | OK / denied | OK / denied | OK / denied | OK / denied |
| root: hard 2048, then back to 8192 | OK | OK | OK | OK |
| fdmax: highest fd, then EMFILE | 255 | **1023** | 255 | **1023** |
| `select(1024)` on fd 1023 (pipe write end, then read side) | n/a | **n=1, set; read 1** | n/a | **n=1, set; read 1** |
| fdmax as uid 999 | FAIL (255) | **PASS** | FAIL (255) | **PASS** |
| `getdtablesize()` / `sysconf(_SC_OPEN_MAX)` | 256 / 256 | 1024 / 1024 | 256 / 256 | 1024 / 1024 |
| aws_cli-2.44.0-5, 430 MB, default limit | not run | not run | **0/5 up** (`AWS_ERROR_SYS_CALL_FAILURE`) | **5/5 up, 5/5 down with sha256 match** |
| `ssm-run` output upload through `aws` | ok | ok | **WARNING, upload failed** | no warning |
| `checkfs -c /boot` (not allocated / already set / could be freed) | only the last 6 lines (attr. dirs, indices, block-run counts) captured; the error counts were not | 0 / 0 / 20099 | only the last 6 lines (attr. dirs, indices, block-run counts) captured; the error counts were not | 0 / 0 / 20099 |

### Cost A/B (same instance; mean of 3 runs, raw values in the logs)

| Measure | trunk large | fix large | delta | trunk metal | fix metal | delta |
|---|---|---|---|---|---|---|
| fork+exec `/bin/true`, us each (10 000×) | 1107 | 1207 | **+9.0 %** | 1507 | 1613 | **+7.0 %** |
| Python `subprocess.run`, us each (1000×) | 4761 | 4978 | +4.6 % | 9679 | 9889 | +2.2 % |
| `haiku-ssh` login incl. EICE tunnel, median ms (10×) | 1936 | 1995 | +3.0 % | 1945 | 1990 | +2.3 % |
| kernel heap + slab areas, allocated KiB, about 4 min after boot | 51052 | 50512 | -540 | 215756 | 223640 | +7884 |

- **Fork+exec cost.** The per-slot walks in fork, exec and exit (`vfs.cpp:5162-5165`, `:5195`, `:5256`) now cover 1024 slots instead of 256. That adds about 100 us to each fork+exec. The cost is 7-9 % in a fork+exec loop. It is 2-5 % in Python `subprocess`, and within EICE noise for an ssh login.
  - The designer's optional follow-up still applies: take the context write lock once in `vfs_exec_io_context` instead of once per slot. I did not do it in this PR.
- **Heap.** Each figure is a single boot reading of a whole-system number. The PR adds 12 KiB per team, which is about 0.4 MiB for 28-33 teams. That is smaller than the boot-to-boot noise: large moved -0.5 MiB and metal moved +7.7 MiB.
- **checkfs note.** Both fix-arm runs report `0 blocks not allocated, 0 blocks already set`. The trunk-arm runs used `checkfs -c /boot | tail -n 6`, which captured only the attr. dirs, indices and block-run lines. Their error counts were not captured, so this README makes no claim about them.
  - Both fix-arm runs show `20099 blocks could be freed`. At 2 KiB per block that is 40.2 MB, almost exactly two copies of the 20.1 MB `haiku` hpkg.
  - Each box replaced that hpkg twice with `mv` while packagefs had it mounted, once per arm. The space appears to be the replaced packages' blocks, which were never released.
  - For the same reason, the trunk-arm `could be freed` count was not captured.
  - The bake runs, which do not repack, show 1 block. This is an incidental observation about the test method. It is not caused by the kernel change.
- **Tracker child.** Not checked. These boxes have no remote-desktop session. The selftest covers the raise-only conversion in Tracker and FilePanel, and the code paths are the same.

## Files
- c9g-large-trunk.txt, c9g-large-fix.txt, c9g-metal-trunk.txt, c9g-metal-fix.txt: tests.sh output. checkfs progress lines are removed from the fix logs.
- c9g-*-trunk-ssh.txt, c9g-*-fix-ssh.txt: ssh-timing.sh output.
