# #1254: the 8 MiB hole is #1146, written by aws-cli's CRT client

Verdict: **proved**. The pool step of the native bake downloads every hpkg with
`aws s3 sync`. The aws_cli hpkg makes the CRT transfer client the default. CRT
writes each 8 MiB part with a positional write, each part on its own thread and
fd, in no fixed order. When the part holding the tail lands first, BFS extends
the file and zero-fills the gap after it has dropped `fLock`. A lower part that
arrives during that fill gets overwritten with zeros (#1146,
`Inode::WriteAt`). On trunk, under the dirty-page pressure a bake builder runs
with, this reproduces holes of exactly the same shape as the one on the bad
image. With the #1146 BFS it does not.

## Where the hole was written

| Step | Tool | Writes the package file? |
|---|---|---|
| `haiku-native-image-bake` pool step | `aws s3 sync s3://<work>/hpkg-pool/ …` (aws-cli 2.44.0, CRT) | **yes: parallel 8 MiB parts** |
| `haiku-stage-local-packages:172` | `cp -p "$POOL/$file" "$DOWNLOAD/$file"` | sequential copy of the bytes above |
| jam / `bfs_shell` | builds the image in userland | sequential copy into the image |
| `make-gpt-image.sh`, upload | cp + truncate + sgdisk, then `aws s3 cp $RAW` | the raw, not the package |

The hole sits at 16 MiB..24 MiB *inside the package file* (issue table: one
extent, bytes 16777216..25165824). The raw and the image copy steps are not
8 MiB-part writers, and the pool object itself is intact. That leaves the
pool download as the step that wrote it.

## How CRT writes a download

`strace-aws-s3-cp.txt` traces a real `aws s3 cp` of the 36908694-byte
`amazon_ssm_agent` -11 hpkg on trunk. It shows five fds on the same temp file,
one per worker thread. The tail part (`pos 33554432`, 3354262 bytes) is written
before the parts at 8 MiB, 16 MiB and 24 MiB. That tail write is the extending
write that starts a gap fill of `[0, 32 MiB)`.

The classic client writes through a single IO thread, so it never runs an
extending write concurrently with another write
(`awscli/s3transfer/manager.py:279-283` at 2.44.0).

## Reproduction (c9g.8xlarge, DeBeOS trunk)

`cploop-pressure.sh` runs four concurrent loops of 25 `aws s3 cp` each, of the
two ~35 MB pool packages. Every copy is checked against the pool sha256. A `dd`
loop runs alongside and dirties 4 GiB at a time, standing in for a builder
that syncs ~500 MB of pool right after boot. `cploop-pressure-classic.sh` is
the same script with `preferred_transfer_client = classic`.

| Kernel | Client | Damaged copies | Log |
|---|---|---|---|
| trunk BFS | CRT (default) | **13 of 100** | `trunk-cploop-pressure-8xl.txt` |
| #1146 BFS (`bfs.fix`, PR #1271) | CRT (default) | **0 of 100** | `fix-cploop-pressure-8xl.txt` |
| trunk BFS | classic | **0 of 100** | `trunk-classic-cploop-pressure-8xl.txt` |
| trunk BFS, no pressure | CRT | 0 of 240 | `trunk-cploop-8xl.txt` |
| trunk BFS, no pressure | CRT `aws s3 sync` (the bake step) | 0 of 30 syncs | `trunk-sync*.txt`, `trunk-awscli.txt` |

The damaged trunk copies are zero runs on 8 MiB part boundaries. One `aws_cli`
copy has the bad image's exact hole, `(16777216, 8388608)`. Others zero
`(25165824, 8388608)`, `(16777216, 16777216)` or several parts. Without pressure the window is too narrow to hit in 240 copies. That
matches the field picture: one bad bake among many good ones.

## The pipeline check (`haiku-image-parity --pool-sha256`)

The bake driver now hashes every `hpkg-pool/*.hpkg` on the CodeBuild host. It
fails closed if the pool cannot be listed, is empty, or has an unreadable file.
The driver passes that list to the parity gate. A package on one image whose
sha256 differs from the pool fails the bake: `package content differs from the
pool: A: system/packages/<f> (image X, pool Y)`.

A package that differs on *both* images was rewritten by the bake itself (for
example `gcc_syslibs` bootstrap, re-stamped by revendor). It is reported as
information only.

- `parity-native-1797445913.txt`: the checker on a good native raw. PASS, 13
  checked, `gcc_syslibs` listed as rewritten. This log is from before the last
  PASS-wording change.
- `parity-bad-vs-clean.txt`: the bad raw (1797367132) against a clean one
  (1797363963), with the pool list plus the `amazon_ssm_agent` -10 digest. It
  FAILs on `amazon_ssm_agent-3.3.3270.0-10-arm64.hpkg` on A (image
  `0143897a…`, pool `5e4d7144…`). A had 25 packages checked and 1 differing;
  B had 13 checked and 0 differing. The bad raw was mounted through
  `diskimage` on trunk (#1141 does not apply there). Its other differences
  are the aws_cli closure that bake force-added (#1190); they are expected
  and are not content damage.
- `haiku-image-parity-selftest` (25 cases) and `haiku-native-bake-driver-selftest`
  cover the new paths.
- Packages the pool does not carry, and pool packages the bake rewrites, are
  covered by a zero-run scan of every package: `zero-runs.md`.

## Defence in depth: the pool step uses the classic client

`haiku-native-image-bake` now runs its `aws s3 sync` with
`preferred_transfer_client = classic`, through a private `AWS_CONFIG_FILE`. The
#1146 fix only helps once a builder AMI carries it, and a builder keeps the
kernel it was baked with until it is rebaked. The classic client is a single
writer, so the race cannot happen whatever the kernel (0 of 100 above). It is
also the faster client for downloads on DeBeOS: CRT downloads take about twice
the wall time and ten times the sys CPU (`evidence/1203`). The parity check is
still what catches damage from any source.
