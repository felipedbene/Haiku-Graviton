# #1278 evidence: userland can no longer grow a file over deleted blocks

## Setup
- **Boxes:** c9g.large `i-0815275bbfd6769ca` (Nitro, EL1) and c9g.metal-48xl `i-0a35755f5c4c70b08` (metal, EL2, 192 CPUs). Region us-east-2. Both are now terminated.
- **Image:** canonical `ami-0301c8dd88ca14cbf` (`debeos-r70959-gbc3ed45726`, hrev59996).
- **Arms:** every arm ran on the same box, in the same directory (`/boot/home/t`, BFS) and at the same size (64 MiB, 5 rounds).
  - **C** is the stock canonical kernel. Its `vfs.cpp` is identical to trunk's.
  - **F** is the fix: `bc3ed45726` plus this PR's `vfs.cpp` and `File.cpp`. Kernel sha256 `6bac61ea…`.
  - **M** is the mutation: F with the `statMask &= ~B_STAT_SIZE_INSECURE;` line removed. Kernel `dd78a774…`.
  - F and M are built on the image's own source commit, so the kernel is the only part that changes. Trunk has moved on since that commit (vm_page and ITS work).
- **Swapping arms:** `repack-arm.sh` replaces only `kernel_arm64` inside the box's `haiku.hpkg`, removes `/var/swap`, and reboots. The `== running kernel file` line in each run shows the sha256 of `/boot/system/kernel_arm64` after the reboot.
- **libbe:** the fixed `libbe.so` was never installed system-wide. Only the "fix libbe" lines load it, through `LIBRARY_PATH`.
- **Probe:** `graviton/scripts/setsize1278.cpp`, driven by `run-arm.sh` and `fat-arm.sh`.

## BFS (`setsize1278 /boot/home/t 5 64`): rounds that read back stale data
| mode | c9g.large C | F | M | c9g.metal-48xl C | F | M |
|---|---|---|---|---|---|---|
| 0 `BFile::SetSize()`, system libbe | **5/5** | 0/5 | **5/5** | **5/5** | 0/5 | **5/5** |
| 1 `_kern_write_stat` on an fd, with INSECURE | **5/5** | 0/5 | **5/5** | **5/5** | 0/5 | **5/5** |
| 2 `_kern_write_stat` on a path, with INSECURE | **5/5** | 0/5 | **5/5** | **5/5** | 0/5 | **5/5** |
| 3 SetSize shrink to 16 MiB, then regrow to 64 MiB, system libbe | **5/5** | 0/5 | **5/5** | **5/5** | 0/5 | **5/5** |
| 0 with the fixed libbe | 0/5 | 0/5 | 0/5 | 0/5 | 0/5 | 0/5 |
| 3 with the fixed libbe | 0/5 | 0/5 | 0/5 | 0/5 | 0/5 | 0/5 |

What the leaks looked like:
- **Modes 0-2:** each leaking round read 7667712 of 8388608 words, and all of them were the deleted poison file's pattern. The rest were zeros.
- **Mode 3:** each leaking round read 6291456 bad words, the whole regrown 48 MiB. These were the file's own old pattern, not zeros.

So the clean F runs sit next to leaking C and M runs on the same box. The kernel strip on its own closes every mode (F with the system libbe). The `File.cpp` change on its own closes `SetSize()` (C or M with the fixed libbe). The F arm on c9g.large ran twice, at 16:15 and 17:03, after separate reboots: `large-F-fix.txt` and `large-F-fix-2.txt`.

## FAT (c9g.large, a 512 MiB image via `diskimage`, mounted at `/fat1278`)
| mode, in run order | M (`large-M-fat.txt`) | F (`large-F-fat.txt`) |
|---|---|---|
| 1 fd | 0/3 (first on a fresh volume: no reused clusters yet) | 0/3 |
| 2 path | **3/3** (8388608 poison words) | 0/3 |
| 0 bfile | **3/3** | 0/3 |
| 3 shrink/regrow | **3/3** | 0/3 |
| 1 fd, run again once clusters are being reused | — | 0/3 |

The first mode on a fresh FAT volume gets clusters nobody has written yet, because the allocator moves forward. That makes it a no-reuse slot, so its clean result means nothing either way. An earlier M run in the opposite order leaked on fd and path, 3/3 each, but its log was overwritten by the panicking run described below. On F, all five slots are clean, including fd once clusters were being reused.

## Swap: the kernel path still grows `/var/swap`
Each repack removed `/var/swap` before rebooting. After every boot the file was back, with a timestamp from that boot. No boot logged `Failed to resize` or any other swap message (the dprintfs are at `VMAnonymousCache.cpp:1787-1806`). Boots stayed fast: on c9g.large, SSM answered 65-131 s after the reboot command.

| box / arm | `/var/swap` after boot |
|---|---|
| large C (first boot) | 4155572224 bytes, 16:11 |
| large F | 4155572224 bytes, 16:15 |
| large M | 3195719680 bytes, 16:19 |
| large F (second boot) | 2290763776 bytes, 17:02 |
| metal C | 5313643008 bytes, 16:11 |
| metal F | 3950321152 bytes, 16:24 |
| metal M | 2957506560 bytes, 16:49 |

The size follows free disk space, which `VMAnonymousCache.cpp:1770-1778` caps on. The probe's files and the FAT image change free space between boots.

## A separate bug found here: #1283
On M, `mkdir` in the root of a fresh FAT16 volume panicked twice: `PANIC: put_vnode(..., 1280): not found!` from `dosfs_mkdir+0x42c`. The consoles are `large-M-fat-mkdir-kdl-console*.txt`. The FAT add-on is stock and this PR does not change it. Filed as #1283. `fat-arm.sh` therefore runs the probe in the volume root, which needs no `mkdir`.

## Files
- **Scripts:** `run-arm.sh`, `repack-arm.sh` (`__ARM__`/`__RMSWAP__` are substituted per run), `fat-arm.sh`.
- **BFS runs:** `large-{C-trunk,F-fix,F-fix-2,M-mutation}.txt` and `metal-{C-trunk,F-fix,M-mutation}.txt`.
- **FAT runs:** `large-M-fat.txt`, `large-F-fat.txt`.
- **Repacks:** `*-repack-*.txt`.
- **KDL consoles:** `large-M-fat-mkdir-kdl-console*.txt`, with `\r` and escape bytes stripped.
