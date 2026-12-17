# #1283 hardware acceptance (PR #1284)

Box `1283-fix-a` i-07212f09558918b78, c9g.large, us-east-2, AMI
ami-0301c8dd88ca14cbf (hrev59996, KDEBUG), stock kernel_arm64 `e5fb6be3...`.
Script: `graviton/scripts/fatmkdir1283.sh` at 21793ea4ba (sha256 `3faf51aa...`).

| file | arm | what it shows |
|---|---|---|
| T1-stock-setup.log | T | stock kernel and fat sha256 (fat `cb3c6f6a...`) |
| T2-stock-sanity-nonpanic-cases.log | T | new, lookup, twice pass; mkfs FAT12 at 64 MiB is refused and the script exits 1 |
| T3-stock-minimal-kdl-console.txt | T | `minimal` FAT16 512 MiB: `PANIC: put_vnode(..., 1280): not found!`, frame `dosfs_mkdir + 0x42c` |
| T4-stock-after-reboot-check.log | T | after the EC2 reboot, `check` exits 2 (RUNNING marker left), then 0 |
| T5-shadowed-stock-fat12-minimal-kdl-console.txt | T | a second trunk data point: the stock fat panicked again on `minimal` FAT12 8 MiB (id 896). The patched add-on was in `system/non-packaged` but the boot loader preloads `system/add-ons/kernel/file_systems/*` (`src/system/boot/loader/loader.cpp:266`), so the stock copy ran |
| T6-shadowed-check-and-blockedentries-install.log | T/F | `check` exits 2 after that panic; stock fat blocked via `/boot/system/settings/packages` `BlockedEntries` |
| F1-patched-addon-loaded.log | F | packaged fat gone; `listimage 1` shows `/boot/system/non-packaged/add-ons/kernel/file_systems/fat`, sha256 `73731895...` (PR build) |
| F2-patched-all.log | F | `all`: 21/21 ok on FAT12 8 MiB, FAT16 512 MiB, FAT32 512 MiB; every exists case gives EEXIST; remount lists the name exactly once; `SUMMARY: PASS`, rc 0 |
| F3-patched-console-markers.txt | F | console markers of the patched runs, 0 PANIC lines |
| F4-patched-kept-images.log | F | minimal, sub, file on each FAT type again with KEEP_IMG=1 |
| F5-fsck-fat-linux.log | F | the 9 kept images, rebuilt from the first 16 MiB plus zero padding, match the box's sha256; `fsck.fat -n` (dosfstools 4.2) is clean (rc 0) on all 9 |

checkfs: FAT has no checker, so the script reports it as skipped on every case.
