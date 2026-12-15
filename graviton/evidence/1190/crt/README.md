# aws_cli CRT-transfer-client evidence (#1190 part 3+5, #1203)

The CRT-default rebuild of the aws_cli hpkg (`2.44.0-2`), built from the pinned
poll() event-loop backend and proven on a canonical DeBeOS arm64 box
(`i-0a7e91b267a41bb27`, us-east-2). This sits beside the earlier classic
evidence in the parent directory (`../verb-results.txt`, `../sync-timings.txt`,
`../source-manifest.txt`) -- the classic-vs-CRT comparison is the point; nothing
there was overwritten.

## The package

- `aws_cli-2.44.0-2-arm64.hpkg`, zlib, **34,609,426 bytes**,
  sha256 `9990dfa9dc9ba740bed06cb0eb3eead1b2a725286fe939e83f3532fa5791b773`,
  source digest `sha256:40ab04a6dab09f2150b0c9d8fe0cf3c99dcdb58e8a99f0ff0a367b89de3564e1`.
- Pins: aws-cli `haiku/2.44.0` (3c84704), aws-crt-python `haiku/build-poll`
  (b782d30), aws-c-io `haiku/poll-event-loop` (c7ad2fe). See `source-manifest.txt`.
- Installed via `pkgman` (upgrade 2.44.0-1 -> 2.44.0-2); `activated-packages`
  holds exactly one aws_cli hpkg.

## Files

1. `verb-results.txt` -- the full verb list with the CRT client active, every
   verb `rc=0`, `s3 cp` sha256 round-trip MATCH.
2. `crt-active-proof.txt` -- proof CRT is genuinely used (0 per-part botocore
   requests vs 3 when forced to classic) and runs on the Haiku poll() event
   loop (`Initializing level-triggered poll() event-loop`).
3. `source-manifest.txt` -- the build's SOURCE-MANIFEST and the hpkg digest.
4. `publish-path.txt` -- `haiku-repo-add` end to end on CRT into a scratch repo.
5. `../benchmark-crt-vs-classic.md` -- CRT vs classic, small-file + multipart.

## Bottom line

CRT works for the whole verb list and the publish path on Haiku with the poll()
backend. It is faster than classic for many-small-file sets and a wash at the
~34 MiB hpkg size; classic is faster for large single objects (512 MiB+). The
package ships CRT as the default (per the owner's decision); classic stays a
one-line fallback. See the benchmark for the full picture and the
default recommendation.
