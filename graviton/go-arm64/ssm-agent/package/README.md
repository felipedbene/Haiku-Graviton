# amazon_ssm_agent hpkg — the real SSM agent, packaged for DeBeOS (M7)

This directory packages the real upstream **`amazon-ssm-agent`** (v3.3.3270.0,
Apache-2.0), cross-built for DeBeOS/Haiku arm64 (M0–M6, see `../README.md` and
`../../README.md`), as an installable Haiku `.hpkg` with a `launch_daemon` job
that starts it **EC2-native** on every boot. It is the productionization step of
issue #302: moving the fleet SSM agent from the interim custom `debeos-ssm-agent`
to the real agent.

## The native-registration gate — CLEARED (hardware-proven)

Before the real agent can be the baked fleet default it had to register
**EC2-native via the instance role over IMDS** — as an `i-…` managed node, with
**no hybrid activation code** — not the `mi-…` hybrid path M5/M6 used. Proven on
a real Graviton `c7g.large` (`i-0d26a99b645b6ab8b`, canonical
`ami-04493ac7c3fe0d304`, Haiku hrev59996):

1. Launched from canonical with the default `ssm-instance-profile`
   (AmazonSSMManagedInstanceCore). The baked `debeos-ssm-agent` came up first and
   owned the instance's `i-` node (AgentVersion 0.4.0).
2. `launch_roster disable` + `stop x-vnd.debeos-ssm-agent` freed the identity, and
   the real agent was started with **no OnPrem vault present**, so its identity
   selector logged *"Checking if agent identity type OnPrem can be assumed" →
   "Agent will take identity from EC2"* — i.e. it read instance-id/region from
   IMDS and used the instance role.
3. `aws ssm describe-instance-information` for the `i-` node then reported:

   | field | value |
   |---|---|
   | InstanceId | **i-0d26a99b645b6ab8b** (the `i-` node, not an `mi-`) |
   | PingStatus | **Online** |
   | AgentVersion | **3.3.0.0** (the real agent; debeos is 0.4.0) |
   | **ResourceType** | **EC2Instance** (an EC2-native node, not `ManagedInstance`) |
   | PlatformName / Version | Haiku / R1~beta6+development |
   | PlatformType | Linux (closed-enum, B2) |

4. `AWS-RunShellScript` against that `i-` node returned **Status Success, RC 0**
   with real stdout (`whoami=baron`, `arith=42`, `uname … arm64`), reproduced
   **n=2** (`run2-distinct-token-91`, `SSM Agent version: 3.3.0.0`).

That is the gate: **EC2-native (IMDS, instance role, `i-` node) registration and
Run Command work** with the real agent on DeBeOS/arm64.

## The package

Current: `amazon_ssm_agent-3.3.3270.0-11-arm64.hpkg`, **zlib-compressed**
(36,908,887 bytes; `package create -z zlib`, sha256
`1c2ae43bff0b69064729a4c43bd5acfb08a02b7d522d6ccd8df6fec53640397c`, stamped
`DeBeOS-Source-Digest: sha256:1fe6e7d0f8fd4aeacda0aeddf87246185daaad1b014a5021c0d5e055078ec14a`),
built from fork tag `3.3.3270.0-haiku.2` and staged at
`s3://haiku-graviton-668984504585-us-east-2/staging/ssm-agent/` with its
`SOURCE-MANIFEST`. On Haiku it runs the Linux-gated steps of
`AmazonCloudWatch-*` documents and still skips every other document's
`platformType`-gated steps (#1260; see "Step preconditions" in `../README.md`).
`-10` rebuilt the agent with toolchain patch `0006` (#1211).

`-9` (36,861,884 bytes; sha256
`39060002169a38b7a4f5f6dc199821bfd8393972a2067428642a2e66ea2f8888`, stamped
`DeBeOS-Source-Digest: sha256:632817262b4f8d3912c3dbb757d517f7a49374c540c053c0ee690340fe23eec8`).
Staged at `s3://haiku-graviton-668984504585-us-east-2/staging/ssm-agent/`,
with its `SOURCE-MANIFEST`. `-9` is the first build from the fork
(`felipedbene/amazon-ssm-agent` tag `3.3.3270.0-haiku.1`, see "Where the port
lives" in `../README.md`) and the first that reports the real AgentVersion
`3.3.3270.0` instead of upstream's placeholder `3.3.0.0` (#1177). Apart from
the version string (and the Go build ID and layout shift that follow from it)
its binaries are the `-8` binaries: built from the fork commit before the
version commit, all 8 are byte-identical to `-8`.

`-8` (36,861,620 bytes, sha256
`88f73a5d5e42784e0090dacb0ce21f28e72b9434234293f41af0e17ed3909257`, stamped
`DeBeOS-Source-Digest: sha256:d7e988f0ec13fafeb46079fafb1f0a3ca371b6879425ca97337ef92168ad41c8`)
checks step preconditions as `platformType`
`haiku`, so Linux/Windows/MacOS-gated document steps are skipped instead of
failing (#1170; see "Step preconditions" in `../README.md`).

`-7` (36,861,526 bytes, sha256
`892604e25a15873936fdef2ade2c92f72d31a1f3371a8cb6ee70ddf7384fd5c1`, stamped
`DeBeOS-Source-Digest: sha256:cbd5efc219fb63e3b0553fd19eb8ce424d07803b865f9792db4cf09ce6854d92`)
adds a native hpkg provider to the `AWS:Application` gatherer (#1165), so the
agent reports the installed packages that PVRE reads (see "Application
inventory" in `../README.md`). `-5` and `-6` were review iterations and were
never merged or pooled. `-4` was a rebuild of `-3` from trunk's source (#894).

`-3` (36,848,167 bytes, sha256
`25eaabcb443f7a6b152220d5a79b9e56b0d1c11d6836db9eb5573ff69a6026cf`, stamped
`DeBeOS-Source-Digest: sha256:38d71b5057788931e6163bcb828d4b5d0faee613978526aea2eb1c11c8b4955f`)
carries the fsnotify polling backend (#847: Run Command and session completion
drop from ~65 s to under 2 s) and is the first agent built with toolchain patch
`0005` (the #843 signal-`g` fix), hardware-verified as described in
`../README.md`.

`-2` (36,811,697 bytes, sha256
`c602566a190024308b2dda4aa0e7722f3508bfc3804c809e3d2e6068726d3727`) is the
first build carrying the interactive Session Manager fix (#553: the ssm-user
short-circuit plus the creack/pty Haiku backend) and is what canonical
`ami-058776e58bd902fba` ships. `-1` (36,814,905 bytes, sha256
`3871b026cdf2b2919e9970580582168ec07fdf0cde96f7e61693596725786187`, binaries dated
2026-09-18) predates both and is what the earlier canonical `ami-06f217c8b8ce37c9e`
shipped.

**A source change to the agent needs a revision bump and a rebuild.** Nothing
rebuilds this package automatically. The bake pools hold a prebuilt hpkg that
`cross-build.yml` syncs as-is, so a merged change to the agent source (the fork
pin in `../SOURCE`; before #1177, the agent patch) reaches no image until someone rebuilds
the hpkg, bumps `version` in `amazon_ssm_agent.PackageInfo`, and replaces the
file in the pools. The #553 fix sat in source for 25 days that way.
`build-hpkg.sh` takes the version from `.PackageInfo`, so the file name and the
package inside it can no longer disagree.

**Provenance (#846).** That gap now fails loudly. `build-hpkg.sh` stamps
`DeBeOS-Source-Digest: sha256:<hex>` into the package description, and ships the
manifest itself as `data/amazon_ssm_agent/source-manifest`. The digest is the
sha256 of what `graviton/scripts/hpkg-source-manifest amazon_ssm_agent` prints:
the upstream tag, the fork pin (`../SOURCE`: repo, tag, commit) and
`../cross-build.sh`, the launch job and every Go toolchain `patches/0*.patch`. The bake (`cross-build.yml`) runs
`haiku-hpkg-provenance check-pool`. That fails when the pool's agent digest is
not trunk's, and when the pool holds anything other than exactly one
`amazon_ssm_agent-*`. `haiku-hpkg-provenance-selftest` also fails a branch that
changes those inputs without bumping `version`. A pre-stamping build is accepted
only through a record in `../../provenance-legacy/`. There is none today: the
`-2` record was deleted once every pool carried a stamped build (#894).

**Replace, don't add, in a bake pool.** `graviton/ssh/UserBuildConfig` bakes the
first `amazon_ssm_agent-*-arm64.hpkg` its Glob returns (readdir order, not
version order). A pool holding both `-1` and `-2` may bake either, so the old
file has to come out of `hpkg-pool/` when the new one goes in.

Layout (package root maps to `/boot/system`):

```
bin/amazon-ssm-agent          bin/ssm-agent-worker     bin/ssm-document-worker
bin/ssm-session-worker        bin/ssm-session-logger   bin/ssm-cli
bin/updater                   bin/ssm-setup-cli
data/launch/amazon_ssm_agent               # launch_daemon service (static PATH)
data/licenses/Apache-2.0                    # bundled (not a Haiku system license)
data/amazon_ssm_agent/source-manifest       # what it was built from (#846)
.PackageInfo
```

**zlib is mandatory, not cosmetic.** The lean image's packagefs has no zstd
reader; a zstd hpkg (Haiku's `package create` default) lands in
`system/packages` but *fails to activate at first boot* ("Failed to decompress
chunk data: Operation not supported"). zlib activates in both the lean image and
the full system — the same constraint that governs `debeos_ssm_agent` and the
OpenSSH package.

The agent resolves its worker binaries relative to its own path (`os.Args[0]`),
so with the core at `/boot/system/bin/amazon-ssm-agent` and the workers beside
it, `DefaultProgramFolder` becomes `/boot/system/bin` (verified: packagefs files
are root-owned, which the agent's relative-path check requires). No
`amazon-ssm-agent.json` is needed for EC2-native — the built-in defaults apply.

### Launch job (EC2-native + PATH)

`data/launch/amazon_ssm_agent` is a `legacy service` that launches
`/boot/system/bin/amazon-ssm-agent` with a **static** `env { PATH … }` block that
puts `/boot/system/bin` on PATH. Without the shell dir on PATH the (healthy)
fork+exec of `ssm-document-worker` reaches `execve` and returns "sh not found in
$PATH" — the M6 deploy note, now baked into the job.

PATH is inlined statically rather than sourced from a script. An earlier revision
used `env { from_script data/amazon_ssm_agent/agent-env.sh }`; launch_daemon
evaluates a `from_script` source by spawning `sh -c '. <script>; export -p'` and
reading its output with an unbounded read early in boot (#376), which hangs
before the network/desktop come up — the job stayed `enabled=true` but
`launched=false` and the agent never started at boot (it only ran when started by
hand). The static block sets exactly what the removed `agent-env.sh` exported
(`PATH=/boot/system/bin:/bin:/boot/system/non-packaged/bin`), so run-time
behaviour is unchanged and the job now launches on every boot.

## Building the hpkg

`package create` runs on Haiku, not on the Linux cross-host, so the hpkg is
assembled **on a Graviton DeBeOS box**. `build-hpkg.sh` does it:

```sh
# On a DeBeOS/Haiku arm64 instance, from a copy of this package/ directory on
# the box, with the 8 cross-built binaries in $BINDIR. PKGDIR defaults to the
# directory build-hpkg.sh lives in, so it needs no setting here.
BINDIR=/boot/home/ssm-real/bin \
OUTDIR=/boot/home \
    sh ./build-hpkg.sh
# -> /boot/home/amazon_ssm_agent-<version from .PackageInfo>-arm64.hpkg  (zlib)
```

The eight binaries are produced on the Linux cross-host by `../cross-build.sh`
(see "How to reproduce" in `../README.md`). With the korli/go fork carrying
all of `../../patches/0001..0006` first on PATH:

```sh
# BINDIR plays the same role as build-hpkg.sh's BINDIR, whose default on the
# Haiku box is /boot/home/ssm-real/bin; copy the files there afterwards.
sh graviton/go-arm64/ssm-agent/cross-build.sh "$PWD/ssm-bin"
```

It clones the fork pinned in `../SOURCE` at its tag, refuses to build unless the
tag is the pinned commit and the fork's `VERSION` and `agent/version/version.go`
carry the PackageInfo's upstream version, builds the eight `makefile` targets
(`GOOS=haiku GOARCH=arm64 CGO_ENABLED=0`, `-ldflags "-s -w" -trimpath`,
`-mod=vendor`), checks the version string in `amazon-ssm-agent` and
`ssm-agent-worker`, and writes `SOURCE-MANIFEST` (what
`graviton/scripts/hpkg-source-manifest amazon_ssm_agent` prints) next to the
binaries. Send that file over with them. Up to `-8` the binaries were built from
the upstream tarball + `git apply` of the agent patch with the same flags.

`build-hpkg.sh` then checks the agent version again on the box:
`amazon-ssm-agent -version` must print the PackageInfo's upstream version
(`3.3.3270.0-9` -> `3.3.3270.0`) and `ssm-agent-worker` must carry it, or no
hpkg is written (it prints `agent version: 3.3.3270.0`).

`build-hpkg.sh` refuses to package binaries whose `SOURCE-MANIFEST` disagrees
with the checkout it runs from. Without the file it stamps the checkout's
manifest and prints a warning.

The build is reproducible. Two cross-builds from the fork tag gave byte-identical
binaries, and the fork commit before the version commit rebuilds the `-8`
binaries byte for byte (#1177).

The lean image has no `tar`, `gzip` or `curl`. To get the binaries onto the
Haiku box, stream each file over `haiku-ssh` (`haiku-ssh … 'cat > <path>' <
<file>`, through an EICE tunnel). That moves about 20 MB in 20 s.

## Baking it into the image (wiring plan — NOT done here)

Baking is a separate integration step. It mirrors exactly how `debeos_ssm_agent`
is baked today (`graviton/ssh/UserBuildConfig`, the `AddPackageFilesToHaikuImage`
pattern) — deliberately **`AddPackageFilesToHaikuImage`, not
`AddHaikuImageSystemPackages`**: the lean arm64 image has no DeBeOS repository as
a `HAIKU_REPOSITORIES` member, and `package_repo create` rejects a DeBeOS-vendored
package ("unexpected vendor 'DeBeOS'"). Dropping the hpkg straight into
`system/packages` skips the solver and the vendor check, and packagefs still
activates it and runs its bundled launch job.

Wire it by adding, next to the existing `debeos_ssm_agent` glob block in
`graviton/ssh/UserBuildConfig`:

```jam
if $(HG_POOL_DIR) {
    local ssmGlob = [ Glob $(HG_POOL_DIR) : amazon_ssm_agent-*-arm64.hpkg ] ;
    if $(ssmGlob) {
        local ssmName = $(ssmGlob[1]:G=:D=) ;
        local ssmPackage = <hg-pool>$(ssmName) ;
        SEARCH on $(ssmPackage) = $(HG_POOL_DIR) ;
        AddPackageFilesToHaikuImage system packages : $(ssmPackage) ;
    }
}
```

and add `--include "amazon_ssm_agent-*"` to the lean pool `aws s3 sync` in
`graviton/pipeline/buildspecs/cross-build.yml` (beside the existing
`--include "debeos_ssm_agent-*"`). The version-agnostic glob means a newer hpkg
needs no edit. Runtime prerequisite unchanged: the launch template must attach an
instance profile carrying AmazonSSMManagedInstanceCore (the AMI cannot supply its
own IAM role).

### CRITICAL: exactly one SSM launch job may be active (measured)

**Do not co-activate both agents.** On the gate box, after installing this hpkg
and rebooting, `launch_roster disable` did **not** persist across the reboot, so
*both* packaged launch jobs ran — `debeos_ssm_agent` (0.4.0) and
`amazon_ssm_agent` (3.3.0.0). Both then heartbeat the **same** `i-` node
(last-writer-wins on the reported AgentVersion) and contend for its MDS command
stream, which **wedges Run Command** (commands sit `Pending`). A fleet image must
ship only one active SSM launch job.

> **Correction (#376).** An earlier draft here read the post-reboot `3.3.0.0`
> Online ping as proof the package's *launch job* started the agent at boot. A
> later staging-RC boot-test disproved that: with the `env { from_script … }`
> block, `launch_roster info x-vnd.debeos-amazon-ssm-agent` showed
> `enabled=true, launched=false, running=false` on first boot and after reboot
> (even `launch_roster start` refused it), because launch_daemon's `from_script`
> evaluation hangs on an unbounded read early in boot. The agent only ran when
> started by hand, so the earlier "Online from the launch job" reading was
> confounded. The launch job now sets PATH **statically** (this revision), which
> is what makes it actually launch at boot.

So the bake must make the switch a **replacement**, not an addition:

- **Primary path (recommended):** bake `amazon_ssm_agent` as the *only* SSM launch
  job. Stop pooling/baking `debeos_ssm_agent` (drop its `--include` and its
  `UserBuildConfig` glob block) so its `data/launch/debeos_ssm_agent` job is not
  present in the image at all. One agent, one `i-` node, no contention.
- **Fallback / rollback:** keep the last-known-good `debeos_ssm_agent` hpkg in the
  DeBeOS repo (not baked-active). If a fleet `amazon_ssm_agent` bake regresses,
  roll back by re-baking with the `debeos_ssm_agent` block and dropping the
  `amazon_ssm_agent` one — or, on a live box, `pkgman install` the
  `debeos_ssm_agent` hpkg and remove `amazon_ssm_agent`, then reboot. Because both
  are plain `AddPackageFilesToHaikuImage` drops, the swap is a one-block edit in
  `UserBuildConfig` + the matching pool `--include`.
- Do **not** rely on `launch_roster disable` to keep the losing agent down: it is
  in-memory for the running `launch_daemon` and does not survive a reboot. The
  durable control is which `data/launch/*` job is present in the image.

Validate any bake candidate on a fresh `c7g.large` before promoting: exactly one
SSM package present, `describe-instance-information` shows the `i-` node Online at
AgentVersion 3.3.x with ResourceType EC2Instance, and an `AWS-RunShellScript`
returns real stdout — then promote via `haiku-canonical promote` as usual. This
task does **not** touch canonical/pipeline/green.
