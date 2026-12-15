# aws_cli transfer client: CRT vs classic on Haiku/arm64 (#1190, #1203)

Measured on the canonical DeBeOS arm64 build box `i-0a7e91b267a41bb27`
(c8g/Graviton, us-east-2), against `s3://haiku-graviton-668984504585-us-east-2`
(same region), with the installed `aws_cli-2.44.0-2` hpkg. CRT is the packaged
default (`preferred_transfer_client=crt`); classic was forced with an explicit
`~/.aws/config`. Each cell is wall-clock seconds for one run (`time.monotonic`
around the `aws` process), `rc=0` for every cell. Content was random (small
set, hpkg) or zero-filled (large set) -- S3 does not compress on the wire, so
fill does not affect transfer time.

## Results

| transfer | CRT up | CRT down | classic up | classic down | winner |
|---|---|---|---|---|---|
| 500 x 128 KiB (64 MiB, `s3 sync`) | **3.87** | **4.43** | 5.12 | 5.20 | **CRT** (~24% up, ~15% down) |
| 1 x 34 MiB hpkg (`s3 cp`, the publish unit) | 2.84 | **2.64** | **2.70** | 3.31 | ~tie (CRT faster down, classic faster up) |
| 4 x 128 MiB (512 MiB, `s3 sync`) | 14.87 | 11.49 | **7.74** | **10.76** | **classic** (up ~1.9x) |
| 1 x 512 MiB (`s3 cp`) | 8.10 | 14.63 | **6.16** | **9.24** | **classic** |
| 1 x 2 GiB (`s3 cp`, multipart) | 84.99 | 68.72 | **24.40** | **37.27** | **classic** (up ~3.5x, down ~1.9x) |

For reference, the interim `debeos-aws` client (one object at a time) did the
500-file set in 24.6 s up / 35.0 s down: both aws-cli clients are far faster
than debeos-aws regardless of which one is picked.

## Reading

- The CRT client wins for **many small files** -- the shape the earlier
  classic evidence (`sync-timings.txt`) and #1203's small-file benchmark
  measured, and the ~21% class of win the owner set out to capture.
- At a single **~34 MiB** object -- the real publish unit (`haiku-repo-add`
  uploads hpkgs of this size) -- the two clients are within noise of each
  other.
- For **large single objects** (hundreds of MiB to GiB), classic is markedly
  faster, and the gap grows with size (2 GiB upload: classic 24 s vs CRT 85 s).
  The Haiku `poll()` event-loop backend runs a single level-triggered loop
  thread; it drives the many-small-connection workload well but does not match
  classic's throughput on a few large multipart streams.

## Recommendation on the default

The packaged default is `preferred_transfer_client=crt` (this PR, per the
owner's decision). That is the right call for the DeBeOS **publish path**, whose
traffic is hpkgs (<=~35 MiB, a wash) plus many small repo-metadata/index files
(CRT wins), and `haiku-repo-add` runs end-to-end on CRT (see
`crt/publish-path.txt`).

The one caveat, now measured: if a workload moves **large single objects**
(hundreds of MiB or more -- e.g. staging a raw image or a multi-GiB artifact),
classic is substantially faster. classic remains one config line away
(`preferred_transfer_client = classic` in `~/.aws/config`, which overrides the
packaged default). If such large-object transfers become part of the publish
path, revisit the default -- AWS CLI has no per-command transfer-client switch,
so it is a config-file choice.
