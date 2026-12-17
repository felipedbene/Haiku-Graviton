# #1254: zero-run scan of every package in the parity gate

The pool check (`--pool-sha256`, PR #1272) compares a package with the pool
copy. Two groups of packages have no pool copy to compare with:

- packages the bake builds itself (`haiku`, `haiku_loader` and others). On a
  good native raw this is 13 of 27 (`parity-native-1797445913.txt`);
- packages the bake rewrites on purpose, such as `gcc_syslibs`. These differ
  from the pool on both images, so the pool check reports them as "rewritten"
  and does not fail them (#1274 item 7).

The #1254 hole has a shape that needs no reference: 8 MiB of zero bytes inside
an hpkg. `haiku-image-parity` now scans every package on both images in the
same pass that hashes it (`file_scan`). A run of 1 MiB (`ZERO_RUN_MIN`) or more
fails the gate, naming the package and the byte range.

## Is the threshold safe? (false positives)

An hpkg heap is stored in 64 KiB chunks, each compressed when that makes it
smaller, so a compressed package has no long zero runs. `haiku_loader` is built
uncompressed (`build/jam/packages/HaikuLoader:11`). It has the one run of
64 KiB or more found anywhere: 178925 bytes at offset 346083, about a sixth of
the threshold.

| Set | hpkgs | runs >= 1 MiB | longest run >= 64 KiB | Log |
|---|---|---|---|---|
| oven `hpkg-pool/` | 92 | 0 | none | `20261217T0000Z_linux_pool-zero-scan.txt` |
| builder AMI `ami-08d98825dd913c94c` `/boot/system/packages` | 92 | 0 | 178925 (`haiku_loader`) | `20261217T0000Z_i-034c5d61fc1b8ef59_c9g.large_builder-ami-08d98825dd913c94c_zero-scan.txt` |
| bake image `ami-0301c8dd88ca14cbf` (2026-12-16, its root snapshot attached read-only) | 27 | 0 | 178925 (`haiku_loader`) | same log |

On the same box the whole checker ran the bake image against itself and
passed: `27 scanned, 0 with a run` on each side.

## Does it catch the real hole? (true positive)

The holed `amazon_ssm_agent-3.3.3270.0-10` was read out of the bad raw
(`1797367132`) with ranged GETs: GPT entry 1 at byte 37748736, BFS block size
2048, the inode's single extent at block 1660725, stream size 36907960. Its
sha256 is `0143897a…`, the issue's on-image digest, so these are the bytes the
bad image carried. `file_scan` reports `[[16777216, 8388608]]`, the issue's
hole exactly. The good -11 pool copy reports no run
(`20261217T0000Z_linux_bad-raw-ssm-10-zero-scan.txt`).

`zero-scan.py <checker> <dir>` produces the scan tables above.

## Request size

The parity checker travels inline in the parity host's SSM request
(`ssm-run`, `kInlinePayloadMax` 65536 bytes of base64). Uncompressed, the
checker with the scan plus a real 92-entry pool list comes to 66928 bytes of
base64. That would push the request into ssm-run's S3 staging, and the parity
host has no S3 client to fetch it. The driver now gzips the checker as it
already gzips the pool list. The request with a 92-entry pool is 29580 bytes,
and `haiku-native-bake-driver-selftest` checks that with a 92-hpkg pool
(#1274 item 9).

## Why the check sits in the parity gate and not on the bake box

The gate runs on a separate host, before `Import_and_Register`. It writes the
raw the native bake uploaded (`RAW_S3_KEY`, the same key Register imports) into
a throwaway snapshot and mounts its BFS partition read-only
(`haiku-native-bake-driver`, `parity` mode). The #1254 hole was already in that
uploaded raw. The gate therefore reads the bytes the AMI would boot, after every
copy step on the bake box. A check on the bake box would have to run before the
upload and would miss anything that happens after it. The gate already hashes
every package, so the scan adds no second read.
