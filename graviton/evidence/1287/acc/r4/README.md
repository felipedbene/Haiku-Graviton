# #1287 / PR #1290, round 4: the fault page-in race (`faulttrunc1287 cold`)

The delta review (point A) asked for a test that reaches the new page-in branch in `vm_soft_fault()`. It is `faulttrunc1287 cold <dir> 3`, three passes. Each pass:
- writes a 256 MiB file, fragmented by a second file written in between;
- writes a 6 GiB evictor (about 1.5x RAM) and deletes it, so the file's pages leave the cache;
- has four readers fault in still-cold pages just below the cut while the main thread shrinks the file in 64-256 KiB steps, never growing it.

The box was `i-0e949854c589244a2` (`1282-r4-large`, c9g.large, us-east-2), now terminated. It used the same kernels as `../README.md` (`../../../1282/acc/kernels.sha256` in the #1289 branch), the same repack, and `drive5.sh`. `drive5.sh` is `drive4.sh` plus the `cold` test, a 1500 s limit, and the `touch` + SSM probe at 120 s.

| Arm | Kernel | Result |
|---|---|---|
| L (B + counters) | `59fc0b85…` | **pass**: 3 passes, 4900 shrinks. `fault page-in removed by truncate` reached **15300** (the counter logs every 100th; every logged one says "1 in a row, reservation 6"). 8847 / 10044 / 9068 slow touches (over 50 us) per pass, so the pages were cold. |
| B (#1289 + #1290) | `487d70ae…` | **pass**: 3 passes, 4882 shrinks. `touch` and SSM worked during the run (`TOUCH-OK` at 120 s). |
| A (#1289 alone, = trunk + #1289) | `7dad651b…` | **deadlock** in the first 10 shrinks of pass 1 (the serial marks every 10th step; the last mark is step 0). The `touch` + SSM probe hung (`status Pending`). The watchdog entered KDL after 90 s. |
| M2 (B with the page-in page not `busy_io`) | `6149e4f9…` | **deadlock** in the first 10 shrinks of pass 1, with the same stacks as A. |

The deadlock stacks are in `kdl-r4large.txt`. They match the review's description:
- **Truncater** (A: 457; M2: 460): `bfs_write_stat` -> `Inode::SetFileSize` -> `file_cache_set_size` -> `_FreePageRange`. It is `waiting other <page>` on the page shown by the KDL `page` dump: `busy 1`, `busy_io 0`. That is at cache offset 65528 for A and 65501 for M2, in the last 1 MiB of the 65536-page file, the range that the first shrinks remove.
- **Readers** (all four): `vm_soft_fault` -> `VMVnodeCache::Read` -> `bfs_io` -> `_rw_lock_read_lock`. All of them wait on the inode's rw_lock, which the truncater holds for writing.

Files:
- `table-r4large.md`: the runs.
- `results/`: each run's output, with the page counts before and after.
- `serial-marks-r4large.txt`: the counter, panic and watchdog lines.
- `drive-r4large.log`: the driver log.
