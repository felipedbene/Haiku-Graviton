# #1301 PR 1 hardware acceptance: aws_cli 2.44.0-6 (CRT loop cap + launcher fd raise)

Run on 2026-12-18 on the canonical AMI `ami-0fed2eac2fa3876b4`, us-east-2:

- `1301-p1-metal`, `i-00633c20597f8c978`, c9g.metal-48xl (192 CPUs);
- `1301-p1-large`, `i-01d46c419d32a8887`, c9g.large (2 CPUs).

Both boxes are terminated. The baseline was `aws_cli-2.44.0-5` from green (`pkgman install aws_cli`). The `-6` build was the staged file `staging/aws-cli/aws_cli-2.44.0-6-arm64.hpkg`, sha256 `fca374b2…286c`, installed by hand with `pkgman install <file>`. It was not published to green.

Every test object was a 430 MiB random file. The shared A/B object was `ref430`, sha256 `a447b9da…13aa`. The scratch S3 prefix (`scratch-1301-acc/`) was emptied afterwards.

## Files

- `metal-results.txt`, `large-results.txt`: every `R <key> ...` result line, per run.
  - Runs: `acc-old` (-5), `acc-oldpeak`, `acc-new` (-6), `acc-stress`, `acc-ab2`, `acc-ab3`.
  - `rc/peak/s=<rc> <peak fds> <seconds>`. The peak is the maximum fd count of the CLI's `python3.14 -s -m awscli` team, sampled with `fdinfo` every 50 ms.
  - `loops=` counts `Starting event-loop thread` lines in `--debug`.
- `acc.sh`, `stress.sh`, `ab3.sh`: the on-box scripts.
  - "direct" runs `/boot/system/data/aws_cli/dist/aws` with the packaged config. That bypasses the `bin/aws` launcher, so there is no fd raise.
  - "launcher" runs `/boot/system/bin/aws`.
  - Each run sets its soft limit first (`ulimit -Sn`).
- `ssm-run-metal-old-5.txt`, `ssm-run-metal-new-6.txt`: ssm-run output on metal, before and after.

## Results

| check | box | result |
|---|---|---|
| -5 at the default 256, direct | metal | **rc 255** `AWS_ERROR_SYS_CALL_FAILURE`, failed at 125 loops (the bug reproduces) |
| -5 at 4096 | metal | 200 loops, peak **441** fds on a 430 MiB get |
| -6 at 256, direct, `--debug` | metal | **40 loops** (16 + 16 + 8), rc 0 |
| -6 at 256, direct, `--debug` | large | 3 loops (unchanged from -5, which also shows 3) |
| -6 peak fds, 430 MiB get/put at 256, direct | metal | get **121** in 11 of 16 gets, 208 in 5, put 115-117 |
| -6 peak fds | large | get 40, put 39 |
| -6 1 MiB up + down at 256, direct | metal | rc 0, sha256 match |
| -6 5/5 430 MiB up, then down of the uploaded object, at 256, direct | metal | **5/5 up rc 0, 5/5 down rc 0, 5/5 sha256 match** |
| same | large | 5/5, 5/5, 5/5 |
| -6 `s3 sync` of 500 x 8 KiB, up and back, at 256, direct | metal, large | rc 0 both ways. The 500 per-file sha256 sums are identical (`sync_sums identical-500`). The `new_sync_diff DIFFERENT` line is a false alarm: the image has no `diff`. |
| ssm-run output upload | metal | -5: `WARNING: could not upload the output through /boot/system/bin/aws: ... AWS_ERROR_SYS_CALL_FAILURE`. -6: 3/3 runs `output from the wrapper copy`, **0 warnings** |
| `target_bandwidth = 100GB/s`, launcher, from 256 | metal | get rc 0, sha256 match, peak 149. Put rc 0, peak 137 |
| 100GB/s, direct at 256 | metal | rc 0, peak 149 |
| stress `target_bandwidth` 400GB/s / 1000GB/s | metal | rc 0 direct at 256 (peak **236** / 149) and through the launcher (154 / 149) |

## Throughput A/B (`ab3`, like for like)

Both trees were extracted with `package extract` and run from `/boot/home`. The two clients alternate within each round, using the same object, 5 rounds.
- Old -5 runs at `ulimit -n 4096` on metal (it cannot run at 256 there) and at 256 on large.
- New -6 runs at 256 on both boxes.

| box | op | -5 median (s) | -6 median (s) | delta |
|---|---|---|---|---|
| c9g.metal-48xl | get 430 MiB | 8.44 | 8.85 | +4.9% |
| c9g.metal-48xl | put 430 MiB | 3.29 | 2.91 | -11.6% (faster) |
| c9g.large | get 430 MiB | 10.46 | 10.82 | +3.4% |
| c9g.large | put 430 MiB | 2.87 | 2.95 | +2.8% |

All medians are within 10%; the metal put is faster. All samples are in `*-results.txt` (`ab3_*`).
- On large the code path is identical (3 loops both ways), so the large rows measure the noise floor.
- The first sample of a run is often fastest (EC2 network burst), which is why the clients alternate.
- `ab2` compared an extracted -5 against the installed -6. It is kept for the record but is not used here. It is confounded: on large, where the cap changes nothing, the extracted tree was about 0.9 s faster per put than the installed one.
- `acc-old` against `acc-new` (installed against installed, run one after the other) also agrees: metal get 9.83/9.88/10.06 s against 9.93/9.75/10.57 s, put 4.24/4.14/4.08 s against 3.95/3.84/3.88 s.

## Notes

- The peak of 121 matches the review's prediction of 121-125. 5 of 16 gets peak at 208, and one 400GB/s get at 236. These are still under 256 without the launcher raise, but the margin is small for a single 430 MiB object. Many objects at a high `target_bandwidth` would go further, so the launcher's raise to 1024 is the headroom.
- A single 430 MiB object is about 54 parts, which bounds the connection count. Raising `target_bandwidth` from 100 to 1000 GB/s therefore did not raise the peak, and no run here needed more than 256 fds.
