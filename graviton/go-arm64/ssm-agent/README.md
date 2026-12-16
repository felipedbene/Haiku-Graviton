# amazon-ssm-agent — haiku/arm64 port (M3 + M4 + M5 + M6 + M7)

## Where the port lives (issue #1177)

The port is **not** a patch in this repo any more. It is a branch in a public
fork of upstream, one commit per concern, each linking its Haiku-Graviton
issue/PR:

| | |
|---|---|
| Fork | <https://github.com/felipedbene/amazon-ssm-agent> |
| Branch | [`haiku/3.3.3270.0`](https://github.com/felipedbene/amazon-ssm-agent/tree/haiku/3.3.3270.0) (off upstream tag `3.3.3270.0`) |
| Tag, commit | [`SOURCE`](SOURCE) (the tags are listed at <https://github.com/felipedbene/amazon-ssm-agent/tags>) |
| Branch docs | [`HAIKU.md`](https://github.com/felipedbene/amazon-ssm-agent/blob/haiku/3.3.3270.0/HAIKU.md) (commit list, build, tests, rebase) |

[`SOURCE`](SOURCE) pins the repo, tag and commit. [`cross-build.sh`](cross-build.sh)
clones the fork at that tag and refuses to build unless the tag resolves to the
pinned commit, the tree is clean, and the fork tag is `<upstream>-haiku.N` for
the PackageInfo's upstream version. `SOURCE` and `cross-build.sh` are manifest
inputs (`hpkg-source-manifest`), so moving the pin needs a revision bump
(`haiku-hpkg-provenance check-bump`) and a rebuilt hpkg (`check-pool`). The
single `amazon-ssm-agent-haiku-arm64.patch` that the sections below talk about
was deleted in #1177. The fork commit before the version commit (`ff3e556`) is
byte-identical to upstream `3.3.3270.0` + that patch, and binaries built from
it are byte-identical to the `-8` binaries.

**Agent version.** Upstream's tag carries the placeholder `3.3.0.0` in
`VERSION` and `agent/version/version.go`. Before #1177 every DeBeOS agent
reported AgentVersion `3.3.0.0`. The fork's version commit sets both to the
upstream version (output of upstream's `agent/version/versiongenerator`).
`cross-build.sh` fails unless `VERSION`, `version.go` and the
`amazon-ssm-agent` and `ssm-agent-worker` binaries all carry the PackageInfo's
upstream version (`3.3.3270.0-9` -> `3.3.3270.0`). `package/build-hpkg.sh`
runs `amazon-ssm-agent -version` on the Haiku box and fails on a mismatch.
Offline test: `graviton/scripts/haiku-ssm-agent-version-selftest` (and
`--mutate`).

**Changing the port** (fork PR, then tag, then recipe bump):
1. Open a PR against `haiku/<upstream>` in the fork. Its commit message says why
   and links the Haiku-Graviton issue. Upstream files change only as far as the
   port needs.
2. After merge, tag the tip `<upstream>-haiku.<N+1>` (annotated) and push the tag.
3. In Haiku-Graviton: set `tag` and `commit` in `SOURCE`, bump the revision in
   `package/amazon_ssm_agent.PackageInfo`, rebuild (`cross-build.sh BINDIR`, then
   `build-hpkg.sh` on a Haiku box), and stage the hpkg. Merge and swap the bake
   pools in the order in `graviton/ops/SOPs.md` 13.12 "Merge order", or every
   bake's `check-pool` fails on the new digest.

**Rebasing onto a new upstream release** (e.g. 3.3.6133.0, issue #1178). The
same recipe is in the fork's `HAIKU.md`, "Moving to a new upstream tag":
1. `git checkout -b haiku/<new> <new>` (upstream tag).
2. Cherry-pick the port commits only: `git cherry-pick <old>..<version commit>^`
   (for 3.3.3270.0: `3.3.3270.0..11c7fe3^`), then the port fixes made after the
   version commit, in order (for 3.3.3270.0: `9848dcf` then `3785350`, #1260; `3785350`
   narrows `9848dcf` to `AmazonCloudWatch-ManageAgent`, so pick both, never
   `9848dcf` alone). Leave out the
   old version commit and the `HAIKU.md` commits.
3. Write `<new>` into `VERSION`, run
   `go run agent/version/versiongenerator/version-gen.go`, keep only `VERSION`
   and `agent/version/version.go` (revert `RELEASENOTES.md`), commit as the
   version commit.
4. `git checkout haiku/<old> -- HAIKU.md`, update it, commit.
5. Run the tests in `HAIKU.md`, tag `<new>-haiku.1` (annotated), push branch
   and tag.
6. Here: step 3 of "Changing the port" with PackageInfo `<new>-1`, merged in the
   order in SOPs 13.12 "Merge order".

> **Step preconditions (issue #1170): in `amazon_ssm_agent-3.3.3270.0-8`,
> hardware-verified 2026-12-14 on pvre-monitor (`graviton/evidence/1170/`).** SSM documents gate steps with
> `"precondition": {"StringEquals": ["platformType", "Linux"]}`. The agent
> compares that value with `platform.PlatformType`, which is `linux` on Haiku
> (`agent/platform/platform_unix.go`), so Linux steps ran on DeBeOS and failed
> (`EpoxyChronicleInstallationDocument`'s `InstallChronicleOnLinux`:
> `python3: command not found`, NON_COMPLIANT).
>
> - **Change:** `evaluatePreconditions`
>   (`agent/framework/runpluginutil/runpluginutil.go`) now calls
>   `preconditionPlatformType` (`precondition_platform.go`), which returns
>   `haiku` when `runtime.GOOS` is `haiku` and `platform.PlatformType`
>   everywhere else. Steps gated on `Linux`, `Windows` or `MacOS` are skipped
>   on Haiku. A document whose steps are all skipped reports Success.
> - **Unchanged:** `platform.PlatformType` stays `linux`. Its only other
>   caller is Session Manager's `OpenControlChannel`
>   (`agent/session/controlchannel/controlchannel.go`), which still sends
>   `linux`. The PlatformType reported to SSM (`agent/ssm/service.go`) stays
>   `Linux`, because SSM's enum has no Haiku value. Steps without a
>   precondition still run, so the PVRE inventory document
>   (`aws:runShellScript` + `aws:softwareInventory`) is unaffected.
> - **Trade-off:** `AWS-RunPatchBaseline` (steps `PatchWindows`, `PatchLinux`,
>   `PatchMacOS`, each `platformType`-gated) shows Success with every step
>   skipped on Haiku instead of failing. That is green with no patching done.
>   A future Haiku patch path has to replace this, not rely on it.
> - **Exception, `AmazonCloudWatch-ManageAgent` only (issue #1260, from
>   `amazon_ssm_agent-3.3.3270.0-11`).** For the document named exactly
>   `AmazonCloudWatch-ManageAgent` (bare, as an ARN, or with a `:<version>`
>   suffix; case-sensitive) `preconditionPlatformType` returns `linux`, so its
>   `ControlCloudWatchAgentLinux` step runs against the DeBeOS
>   `amazon-cloudwatch-agent-ctl` (#1205) and its Windows and MacOS steps are
>   still skipped. The list is `linuxPreconditionDocuments` in
>   `precondition_platform.go`. SSM reserves the `Amazon` name prefix
>   (CreateDocument refuses it), so only the Amazon-owned document matches.
>   The executers pass `DocumentInformation.DocumentName` through
>   `RunPluginsForDocument` (`basicexecuter.go`, the document worker's
>   `main.go`); `RunPlugins` keeps its signature and passes no name.
>   Sub-documents run by `aws:runDocument` have no name, so their gated steps
>   are still skipped. Every other document behaves as above, so
>   `AWS-RunPatchBaseline` and `EpoxyChronicleInstallationDocument` are
>   unchanged.
> - **Why only that name:** the other Amazon `AmazonCloudWatch-*` documents
>   (`aws ssm list-documents --filters Key=Owner,Values=Amazon
>   Key=Name,Values=AmazonCloudWatch-`) stay skipped.
>   `AmazonCloudWatch-NetworkFlowMonitorManageAgent`'s only step is
>   Linux-gated and runs `systemctl`, which DeBeOS does not have, and
>   `AmazonCloudWatch-MigrateCloudWatchAgent` gates every step on Windows. A
>   new Linux-gated step added to `AmazonCloudWatch-ManageAgent` itself would
>   run on Haiku without a change here.
> - **Tests** (`precondition_platform_test.go`,
>   `controlchannel_platformtype_test.go`, and since #1260 the two
>   `documentname_test.go`): `Linux`/`Windows`/`MacOS`-gated
>   steps skip on Haiku, in either argument order; an ungated step runs;
>   Linux behaviour is unchanged; `OpenControlChannel` sends `linux`. For
>   `AmazonCloudWatch-ManageAgent` only the Linux step runs; the other
>   `AmazonCloudWatch-*` documents stay skipped; the name parser is
>   table-tested (ARN, version suffix, case, near-miss names); and on Haiku the
>   basicexecuter and document-worker runners are checked to pass the
>   document name. They run
>   on the Linux cross-host and, as test binaries, on a DeBeOS box, where they
>   also check that the real `preconditionPlatformType` is `haiku` while
>   `platform.PlatformType` is `linux`.

> **Application inventory (issue #1165): in `amazon_ssm_agent-3.3.3270.0-7`,
> hardware-verified 2026-12-14 on pvre-monitor (`graviton/evidence/1165/`).** The upstream `AWS:Application` gatherer
> (`agent/plugins/inventory/gatherers/application/dataProvider_unix.go`)
> queries dpkg, rpm or snap. None exists on Haiku, so it reported zero
> packages, and PVRE, which reads only `AWS:Application`, saw the host as
> not reporting. The port adds a native hpkg provider,
> `dataProvider_hpkg.go`, which runs when `platform.PlatformName` is `Haiku`
> (the name `platform_haiku_details.go` reports):
>
> - **Which packages:** for `/boot/system/packages` and
>   `/boot/home/config/packages`, the names in `administrative/activated-packages`.
>   If that file is missing, every `*.hpkg` in the directory. This is
>   packagefs's own rule (`src/add-ons/kernel/file_systems/packagefs/volume/Volume.cpp:768-801`).
> - **Per package:** one `package list -i <hpkg>` (meta info only,
>   `src/bin/package/command_list.cpp`; format in
>   `src/bin/package/PackageInfoPrinter.h`), run as
>   `/boot/system/bin/package` with `/boot/system/bin` first on PATH and a
>   30 s timeout. A whole scan is capped at 5 min. On the canonical image it
>   takes about 1 s for 58 packages.
> - **Mapping to `model.ApplicationData`:**
>   - `Name` comes from `name`.
>   - `Version`/`Release` come from `version`, split on its last `-`
>     (`r1~beta6_hrev59996-1` gives `r1~beta6_hrev59996` and `1`).
>   - `Publisher` is `vendor`, or `packager` when there is no vendor.
>   - `Architecture` and `URL` (the first one) are copied.
>   - `Summary` gets upstream's dpkg/rpm cleanup: first line only, at most
>     100 bytes.
>   - `Epoch` is `"0"` and `ApplicationType` is `"Unspecified"`.
>   - `PackageId` is the hpkg file name.
>   - `InstalledTime` is the hpkg's mtime, RFC 3339 UTC.
> - **Duplicate keys:** the first line of each key wins. `description`,
>   `copyright` and `license` are printed raw, so a multi-line one could
>   otherwise overwrite fields printed before it.
> - **AWS component:** `amazon_ssm_agent` is tagged as an AWS component,
>   so it also reaches `AWS:AWSComponent`, as `amazon-ssm-agent` does on Linux.
> - **Fails soft:** a package whose exec or parse fails is logged and
>   skipped, and the error includes the tool's stderr. A missing directory
>   contributes nothing. If there is no `package` tool at
>   `/boot/system/bin/package` or on PATH, the scan logs one error and returns
>   nothing.
>
> `pkgman search --installed-only -D` was not used: it prints only repository,
> name, version and arch (`src/bin/pkgman/command_search.cpp`, the `details`
> table). The tests (`dataProvider_hpkg_test.go`) run on the Linux cross-host
> against `package list -i`, `activated-packages` and `pkgman` output captured
> from a DeBeOS box (`testdata/haiku/`):
> `go test ./agent/plugins/inventory/gatherers/application/`.

> **IPC completion latency (issue #847): hardware-verified 2026-10-19 in
> `amazon_ssm_agent-3.3.3270.0-3`.** Every Run Command took ~65 s to report and
> every interactive session left `ipc messaging received timedout signal!`
> behind, although the work finished in milliseconds.
>
> **Cause.** The agent-worker talks to `ssm-document-worker` /
> `ssm-session-worker` through files (`common/filewatcherbasedipc`): the sender
> writes `tmp/<seq>` and renames it into the channel directory, and the
> receiver's `watch()` loop consumes it on an fsnotify `Create` event. The
> vendored fsnotify had only an idle stub on Haiku, so the master never saw the
> worker's `complete` message. It sat on disk until the worker had exited and
> `WaitForProcess` had run out `defaultZombieProcessTimeout` (60 s, `master.go`).
> The stop timer then made `Close()` drain the directory, which is how the
> result still arrived, correct but late. Measured on `-2`
> (`i-0df3578e6d6c771f9`, fresh from canonical `ami-058776e58bd902fba`): the
> worker logged `sending document complete response` at 22:39:15.576 and
> `document worker closed` at .576; 15 s later no `ssm-document-worker` was
> running, and the channel directory still held the unread
> `worker-20261019223915-000` (`reply`) and `-001` (`complete`). The master
> logged `ipc messaging received timedout signal!` at 22:40:18.580 and only then
> `sending document ... complete response`. The master's own message that
> starts a run still reached the worker, because the worker's `watch()` drains
> the directory once at startup, before it waits for events.
>
> **Fix.** `vendor/github.com/fsnotify/fsnotify/haiku.go` is now a polling
> backend. Every 100 ms it lists each watched directory (or stats each watched
> file) and diffs the result against the last snapshot. A new name gives
> `Create` (which covers a rename into the directory), a missing name gives
> `Remove`, a size or mtime change gives `Write`, and a mode change gives
> `Chmod`. Removing the watched path itself gives `Remove` and drops the watch,
> as with inotify. Directory watches are not recursive, and a new batch is
> emitted in name order, which is the IPC sequence order. Only the haiku build
> sees this file; the inotify/kqueue backends are untouched. A `watch_node`
> backend would remove the poll, but it needs a KMessage parser in pure Go
> (`CGO_ENABLED=0`).
>
> **Hardware A/B** (same instance, `c7g.large`; `-2` as baked, then `-3` via
> `pkgman install -y` and `launch_roster stop/start x-vnd.debeos-amazon-ssm-agent`):
>
> | measurement | `-2` (as baked) | `-3` |
> |---|---|---|
> | Run Command, `send-command` to `Success`, client-side poll every 0.5 s | 65.2 / 65.2 / 65.2 s (n=3; a 4th, from the agent log, 63 s) | 1.6 / 1.6 / 1.6 s (n=3; 1.6–1.7 s, n=4, on the unstamped build of the same binaries) |
> | worker `complete` sent to master `complete` (agent log), Run Command | 63.0 s | 66 / 65 / 68 ms |
> | same, interactive session after `exit` | 63.0 / 63.0 / 63.0 s | 25 / 62 / 48 ms |
> | session probe (`echo MARK_$((6*7))`, `ps`, `exit` under `script -qfc`) | PASS 3/3 | PASS 3/3: `MARK_42`, `sh` a child of `ssm-session-worker` (e.g. `SELF=1075 PARENT=1065`), `exit` ends it |
> | new `ipc messaging received timedout signal!` lines | one per run and session | none |
> | channel directories left under `channels/` | one per run | none |
> | `ssm-document-worker` / `ssm-session-worker` left running (`ps`, `top -n 1 -d`) | none | none |
> | idle CPU of `amazon-ssm-agent` + `ssm-agent-worker`, 60 s window | 0.3–0.4 ms/s (n=2, a second fresh `-2` box) | 3.7–4.0 ms/s (n=2) |
>
> The polling costs about 3.5 ms of CPU per second at idle, ~0.35% of one
> core. `-3` is also the first agent built with toolchain patch `0005`
> (`../patches/`, issue #843), so it no longer carries the signal-`g` livelock.
> No spinning worker was seen on either build in this run, so that signature is
> still unconfirmed for the agent.

> **Interactive Session Manager (issue #553): hardware-verified 2026-10-19 in
> `amazon_ssm_agent-3.3.3270.0-2`.** `aws ssm start-session --target <id>` with no
> document (the default `Standard_Stream` shell) never gave a shell. Two layers had
> to be fixed, and the second only showed up once the first was on hardware:
>
> 1. **ssm-user model** (`agent/session/shell/shell_unix.go`, landed in PR #555).
>    The shell layer reused the Linux path build-tag-only, so a root session tried
>    `useradd -m ssm-user` and then `id -u ssm-user`. Both exit 1 on Haiku (its
>    `useradd` has no `-m`, there is no ssm-user, and `getUserCredentials` rejects
>    uid 0 anyway), so the worker died with `Unable to start command: exit status
>    1`. On `runtime.GOOS == "haiku"` the shell now runs as the current user with
>    no privilege switch. Haiku is single-user, so RunAs is ignored rather than
>    failing the session. Because `runtime.GOOS` is a constant, the compiler drops
>    the ssm-user branch from the haiku binary entirely: the `-2`
>    `ssm-session-worker` does not contain `please set the RunAs default user` or
>    `Failed to retrieve uid for`, and the `-1` one does.
> 2. **No pty backend** (`vendor/github.com/creack/pty`, added for `-2`). With layer
>    1 on hardware the session got one step further and failed with `Unable to
>    start command: Failed to start pty: unsupported`. creack/pty v1.1.11 has no
>    Haiku backend, so `pty.Start` returned `ErrUnsupported`. Its raw
>    `syscall.Syscall(SYS_IOCTL, ...)` form cannot work on Haiku either: the fork's
>    `syscall.Syscall` goes through `_kern_generic_syscall`, which reads its first
>    argument as a subsystem name. The earlier "the pty path is already proven on
>    Haiku" note here was wrong. `pty_haiku.go` now opens `/dev/ptmx`, does
>    libroot's `grantpt` (`B_IOCTL_GRANT_TTY`) and `ptsname_r`
>    (`B_IOCTL_GET_TTY_INDEX` -> `/dev/tt/<letter><hex>`), and opens the tty
>    (replica) side.
>    `ioctl_haiku.go`/`asm_haiku.s` route the package's `ioctl` helper, which also
>    backs `Setsize`, through the syscall package's libroot `ioctl` trampoline.
>    `util.go`'s `windowRectCall` now calls that helper, which on every other OS is
>    the same raw syscall it made before (later creack/pty releases do the same).
>
> **Hardware A/B** (`c7g.large` instances launched fresh from canonical
> `ami-06f217c8b8ce37c9e`, scripted `aws ssm start-session` under `script -qfc`
> sending `echo MARK_$((6*7))`, `echo SELF=$$ PARENT=$PPID; ps`, `exit`):
>
> | instance | package | runs | result |
> |---|---|---|---|
> | `i-00c19d0572ed8d744` | `-1` (as baked) | 2 | **FAIL** 2/2: `Unable to start command: exit status 1`, `createLocalUser`/`getUserCredentials` errors in `errors.log` |
> | `i-00c19d0572ed8d744` | `-2` (`pkgman install`, agent restarted) | 3 | **PASS** 3/3: `MARK_42` echoed, `sh` is a child of `ssm-session-worker` (e.g. `SELF=463 PARENT=453`, `ps` shows team 453 = `ssm-session-worker`), `exit` ends the session (`Exiting session with sessionId`), no new errors |
> | `i-070c87925e61a6976` | layer 1 only | 3 | **FAIL** 3/3: `Failed to start pty: unsupported` (found layer 2) |
>
> Run Command on the same `-2` box still returns `Success`/RC 0 (n=3). It takes
> about 65 s to report, but that is the same on `-1` (measured n=2 on a separate
> fresh `-1` instance), so it is not a regression from this change.

> **M7 (2026-09-18): EC2-native registration gate CLEARED + packaged as an hpkg.**
> The real agent registered **EC2-native** (an `i-` node via IMDS + instance
> role, *no* hybrid activation) on a real Graviton `c7g.large`, reported
> AgentVersion `3.3.0.0` / ResourceType `EC2Instance`, and served
> `AWS-RunShellScript` (Status Success, RC 0, real stdout, n=2). It is packaged as
> a zlib `amazon_ssm_agent-3.3.3270.0-1-arm64.hpkg` whose bundled `launch_daemon`
> job starts it EC2-native on cold boot (proven). Full detail, the build script,
> and the bake-wiring + `debeos-ssm-agent` fallback plan are in
> [`package/`](package/). This is the productionization step toward baking the
> real agent as the fleet SSM agent (issue #302).


M3/M4/M5 of the "Go on DeBeOS/arm64" arc (see `../../docs/archive/go-arm64-bringup-scope.md`).
M3/M4 got the real upstream `amazon-ssm-agent` to *compile + link* for
haiku/arm64; **M5 got it to RUN and reach `Online` as an SSM managed node.**

**M5 update (2026-09-18): the real agent registered and reached
`PingStatus=Online` on real Graviton (Haiku arm64), reporting its own version
`3.3.0.0`, `PlatformName=Haiku`.** It ran as a hybrid-activation `mi-` node
(distinct identity from the box's baked `debeos-ssm-agent`). Everything up to
and including the SSM control channel and health heartbeat works; **command
execution (Run Command / Session Manager / association documents) is blocked by
one toolchain bug — `fork`+`exec` faults on haiku/arm64** (blocker **B1**). Full
runtime-blocker ledger and evidence: [`../logs/M5-proof.txt`](../logs/M5-proof.txt)
and the "M5 — runtime" section at the end of this file. The single combined
`amazon-ssm-agent-haiku-arm64.patch` now also carries the M5 agent-side arms
(platform-type enum, exec-free platform/hostname/fingerprint, UDP-dial IP).

**M6 update (2026-09-18): B1 is FIXED — Run Command executes.** The fork+exec
fault was a latent arm64 bug in the *fork's* `runtime.pipe1` (the return address
is spilled at `0(RSP)`, which `pipe()` then overwrote with a file descriptor;
the `RET` jumped to it and faulted). Fixed in the toolchain by routing
`syscall.Pipe` through the generic libroot dispatcher instead of the `pipe1`
shim (`../patches/0004-haiku-arm64-M6-pipe-forkexec.patch`). With that toolchain,
the same agent binaries reach Online *and* the core spawns `ssm-agent-worker`
(fork+exec), and an `AWS-RunShellScript` to the `mi-` node returns
**Status Success, RC 0** with real stdout — the functional milestone M5 could not
reach. Proof: [`../logs/M6-proof.txt`](../logs/M6-proof.txt). Deployment note:
launch the agent with a PATH that includes `/boot/system/bin` (Haiku's `sh`),
else the now-healthy fork+exec of `ssm-document-worker` reaches `execve` and
returns a clean "sh not found in $PATH".

**M4 update (2026-09-18):** the three genuine toolchain gaps M3 surfaced
(`syscall.Flock`, `syscall.Statfs`, and an `Uname` for the detailed-info
gatherer) are now wired into the Haiku Go port (fork patch
`../patches/0003-haiku-arm64-M4-flock-statfs-uname.patch`), and the agent's
degraded stubs are replaced with the real syscalls. `go build ./...` still exits
0. Full M4 ledger and proof: [`../logs/M4-proof.txt`](../logs/M4-proof.txt) and
the "M4 — gaps closed" section at the end of this file.

## Result

**`GOOS=haiku GOARCH=arm64 CGO_ENABLED=0 go build ./...` exits 0** for the full
`amazon-ssm-agent` module, and all **eight** release binaries link as AArch64
Haiku ELF executables (`interpreter /system/runtime_loader`, `NEEDED
libroot.so`):

`amazon-ssm-agent`, `ssm-agent-worker`, `updater`, `ssm-cli`,
`ssm-document-worker`, `ssm-session-logger`, `ssm-session-worker`,
`ssm-setup-cli`.

Evidence: [`../logs/M3-proof.txt`](../logs/M3-proof.txt).

This is a **compile + link** milestone. On-hardware start / registration /
Run Command are the next milestones (M5/M6) and are not claimed here.

## How to reproduce (from a Linux host)

```sh
# 1. A haiku/arm64 gc Go toolchain (the korli/go fork + the M0/M2 patchset in
#    ../patches/). "go version" must report go1.26.1; sys_haiku_arm64.s must
#    carry the M2 errno fix (MOVWU, patches/0002).
export GOROOT=/path/to/korli-go        # after GOOS=haiku GOARCH=arm64 ./make.bash
export PATH=$GOROOT/bin:$PATH

# 2. Clone the fork at the pinned tag, check the pin and the agent version,
#    cross-build the 8 release binaries, write BINDIR/SOURCE-MANIFEST.
sh graviton/go-arm64/ssm-agent/cross-build.sh "$BINDIR"
#    (or, with an existing checkout of the fork at the pinned commit:
#     sh graviton/go-arm64/ssm-agent/cross-build.sh "$BINDIR" /path/to/fork)

# 3. Whole-module check, from the fork checkout, fully offline.
GOOS=haiku GOARCH=arm64 CGO_ENABLED=0 GOTOOLCHAIN=local GOFLAGS=-mod=vendor \
    go build ./...
```

Verified (#1177): `cross-build.sh` from the pinned tag builds all 8
binaries. Before #1177 the recipe was a pristine `v3.3.3270.0` clone + `git
apply` of the patch; the fork's `ff3e556` is that tree, byte for byte.

- **Upstream tag:** `3.3.3270.0`.
- **`go.mod` floor:** `go 1.24` — satisfied by the fork's 1.26.1.
- **cgo:** off. No cgo bridge to `libroot` is needed; `crypto/tls` (pure-Go) and
  the pure-Go DNS resolver cover the network path (proven in M2).

## What the patch does — GOOS-arm ledger

(Historical, M3. These changes are now the fork commits listed in `HAIKU.md`.)

94 files. Three kinds of change; none required touching the Go toolchain for M3
(the fork already carries the OS layer and the M2 errno fix).

### 1. Reuse the existing unix path (87 files, build-tag only)

Haiku is POSIX-shaped and the fork places `haiku` in Go's `unix` build-tag set,
so the vast majority of the agent's `_unix.go` files compile unchanged. These
files only had `haiku` appended to their `//go:build … freebsd || linux || …`
constraint (and the legacy `// +build` line). They fall into: appconfig / path
constants, process control (`SysProcAttr{Setpgid}`, `syscall.Kill`,
`syscall.Sync`, `syscall.Credential`), platform-info and inventory gatherers,
session/shell (the pty itself needs a Haiku arm in the vendored creack/pty;
see section 2 and the #553 note above), TLS cert-pool, logging, the setup-cli
service/package managers, and the vendored `go-git` worktree (`_unix_other`).
The `serialport` and `startup` packages join their existing **skip/stub**
variant (the non-Linux no-op path) rather than the real one.

### 2. New Haiku arms where a unix syscall is genuinely absent (5 files)

| File | Why | Approach |
|---|---|---|
| `agent/fileutil/advisorylock/advisorylock_haiku.go` | Haiku libroot has no `flock(2)`; `syscall.Flock`/`LOCK_*` are not wrapped | **Real** impl via `syscall.FcntlFlock(F_SETLK)` + `Flock_t` (all present for haiku/arm64) |
| `vendor/github.com/go-git/go-billy/v5/osfs/os_haiku.go` | Same: `os_posix.go` uses `golang.org/x/sys/unix` `Flock`/`LOCK_EX`, which the agent's vendored x/sys/unix has no haiku port for | **Real** `FcntlFlock` locks; `rename`/`umask` identical to POSIX arm. `os_posix.go` gets `&& !haiku` |
| `agent/fileutil/fileutil_diskspace_haiku.go` (+ `..._statfs.go`) | `syscall.Statfs`/`Statfs_t` not wrapped for haiku | `GetDiskSpaceInfo` split out: statfs version keeps the old unix set; **haiku returns a 1 TiB sentinel** so pre-download space guards don't spuriously block. *Degraded* — TODO: back with `statvfs`. |
| `vendor/github.com/fsnotify/fsnotify/haiku.go` | fsnotify v1.5.1 has backends for inotify/kqueue/FEN/Windows only — none for Haiku | **Polling** `Watcher` (100 ms directory/stat diff; `Create`/`Remove`/`Write`/`Chmod` as inotify reports them). It was an idle stub until `-3`, which stalled every worker IPC exchange by 60 s (#847, see the note above). TODO: a `watch_node` backend would drop the poll. |
| `vendor/github.com/creack/pty/pty_haiku.go` (+ `ioctl_haiku.go`, `asm_haiku.s`) | creack/pty v1.1.11 has no Haiku backend (`pty.Start` returns `ErrUnsupported`), and its raw `syscall.Syscall(SYS_IOCTL, …)` cannot reach Haiku's `ioctl` | **Real** pty: `/dev/ptmx` + `B_IOCTL_GRANT_TTY` + `B_IOCTL_GET_TTY_INDEX` -> `/dev/tt/<letter><hex>`, ioctls through the syscall package's libroot trampoline. `ioctl.go`/`pty_unsupported.go` get `!haiku`; `util.go`'s `windowRectCall` calls the shared `ioctl` helper (#553) |
| `agent/plugins/inventory/gatherers/instancedetailedinformation/dataProvider_haiku.go` | The unix gatherer parses `lscpu` and calls `unix.Uname` (`golang.org/x/sys/unix`, no haiku port) | **Degraded** gatherer returns empty detailed-CPU info; not on the control path. TODO: populate from `get_system_info`. |

### 3. One pre-existing file edited in the body (1 file)

`agent/fileutil/fileutil_unix.go` — `GetDiskSpaceInfo` (and its `syscall`
import) moved out into the two split files above; `haiku` added to its tag so
the remaining portable helpers are shared.

## Genuine toolchain gaps surfaced (not blockers for M3, follow-ups for the fork)

These are absences in the **fork's** `syscall` / vendored `x/sys/unix` for
haiku/arm64. Each is worked around above; a proper fix belongs in the toolchain,
not the agent:

1. **`syscall.Flock` / `LOCK_*`** — not wrapped (libroot has fcntl locking, which
   `FcntlFlock` already exposes). Low effort to add a `Flock` shim.
2. **`syscall.Statfs` / `Statfs_t`** — not wrapped. Needs a `statvfs`/`fs_stat_dev`
   binding.
3. **`golang.org/x/sys/unix` has no `*_haiku_arm64` tables** in the agent's
   vendored copy (the toolchain's own `cmd/vendor` copy does, from M0). Anything
   importing `x/sys/unix` (`unix.Uname`, `unix.Flock`) needs those tables
   generated; only 1 agent file + 1 vendored dep hit it, both worked around.

None of these block the compile+link milestone.

## M4 — gaps closed

Gaps 1 and 2 are now **real syscalls in the fork** (patch
`../patches/0003-haiku-arm64-M4-flock-statfs-uname.patch`); gap 3's single
caller is de-stubbed via `syscall.Uname`, and the full `x/sys/unix` port is
deferred with reason. `GOOS=haiku GOARCH=arm64 CGO_ENABLED=0 go build ./...`
still exits 0; all eight binaries still link (proof:
[`../logs/M4-proof.txt`](../logs/M4-proof.txt)).

| Gap | M3 state | M4 state |
|---|---|---|
| `syscall.Flock` + `LOCK_*` | worked around with `FcntlFlock`; `LOCK_*` actually already present | **REAL.** `Flock` wraps libroot `flock(2)` (which *does* exist — the M3 "no flock(2)" note was wrong: see `headers/posix/sys/file.h`, `src/system/libroot/posix/sys/flock.c`). |
| `syscall.Statfs` / `Statfs_t` | 1 TiB sentinel | **REAL.** `Statfs`/`Fstatfs` wrap `statvfs(3)`/`fstatvfs(3)`; `Statfs_t` mirrors `struct statvfs` (88 bytes, compile-time asserted). |
| `x/sys/unix` `Uname` (gatherer) | empty stub | **REAL for the one caller.** `syscall.Uname` wraps `uname(2)`; the gatherer fills `KernelVersion`. Full `x/sys/unix` haiku/arm64 port **deferred** (a whole new-GOOS generated-table effort — `mkall.sh`/`mksyscall`/`cgo -godefs` against Haiku headers — disproportionate to the single `unix.Uname` call it was needed for). |

Agent changes made by M4 (folded into `amazon-ssm-agent-haiku-arm64.patch`):

| File | M3 | M4 |
|---|---|---|
| `agent/fileutil/advisorylock/advisorylock_haiku.go` | new `FcntlFlock` file | **deleted** — upstream `advisorylock_unix.go` now covers haiku (its build tag gains `haiku`; it uses `syscall.Flock` + `LOCK_*`) |
| `vendor/.../go-billy/v5/osfs/os_haiku.go` | `FcntlFlock(F_SETLKW)` | `syscall.Flock(LOCK_EX/UN)` — mirrors `os_posix.go` exactly |
| `agent/fileutil/fileutil_diskspace_haiku.go` | 1 TiB sentinel | real `syscall.Statfs`; bytes = count × `Frsize` |
| `agent/plugins/inventory/gatherers/instancedetailedinformation/dataProvider_haiku.go` | empty stub | `KernelVersion` from `syscall.Uname`; CPU topology still empty (no `lscpu`; deferred to `get_system_info()`) |

Still stubbed / deferred after M4:

- `vendor/.../fsnotify/fsnotify/haiku.go` — idle `Watcher` stub. Not one of the
  three toolchain gaps; needs a Haiku `watch_node` backend. Deferred. (Replaced
  by a polling backend in `-3`, #847.)
- CPU topology in the detailed-info gatherer — needs Haiku `get_system_info()`
  (no `lscpu`). Deferred.
- Full `golang.org/x/sys/unix` haiku/arm64 port — deferred (see gap 3 above).

Verified entirely by cross-build on Linux (compile + link + static struct
layout). On-hardware start / registration (M5/M6) is unchanged and not claimed.

## M5 — runtime: registered + Online on real Graviton

On a real Graviton `c7g.large` (Haiku hrev59996, arm64), the real agent
registered and reached **`PingStatus=Online`** as a hybrid-activation `mi-` node
reporting its own version. Observed via `aws ssm describe-instance-information`:

| field | value |
|---|---|
| PingStatus | **Online** |
| AgentVersion | **3.3.0.0** (the real agent) |
| PlatformType | Linux (closed-enum trick, B2) |
| PlatformName | Haiku |
| PlatformVersion | R1~beta6+development (`syscall.Uname`) |
| IPAddress | the instance's private IP (UDP-dial, B3) |

What works: binary runs; RSA identity keygen; on-prem Vault write; fingerprint;
`RegisterManagedInstance` over pure-Go TLS; OnPrem credential refresh; MGS
control-channel websocket; `UpdateInstanceInformation` health pings → Online.

What's blocked: **command execution** (Run Command documents, association
documents, Session Manager pty) and the normal **core→worker spawn** — all need
`fork`+`exec`, which faults on haiku/arm64 (blocker **B1**). To reach Online the
worker was launched directly (`./ssm-agent-worker`), which assumes the OnPrem
identity and heartbeats without spawning a child.

### M5 runtime-blocker ledger (summary; full detail in `../logs/M5-proof.txt`)

| # | What | Layer | Status |
|---|---|---|---|
| **B1** | `fork`+`exec` faults (SIGSEGV/SIGBUS) before the child execs — even for a real binary. Root: `syscall.forkAndExecInChild`→`forkx`→`runtime.syscall_forkx` (`exec_libc.go`, the shared aix/haiku/solaris path) forks via `asmcgocall`; the post-fork child state is invalid for the runtime's libc-call path on haiku/arm64. | **toolchain** | **DEFERRED** — needs a Haiku `forkAndExecInChild` (raw nosplit trampolines, or `posix_spawn`). The make-or-break for Run Command / Session Manager. Days of runtime-asm work. |
| **B2** | `UpdateInstanceInformation` rejects `PlatformType=haiku` (closed enum) → no heartbeat. | agent | **FIXED** — `haiku`→`PlatformType=Linux` in `agent/ssm/service.go`; name/version still report Haiku. |
| **B3** | `net.Interfaces()` returns 0 on Haiku → empty `IPAddress` → ping rejected. | toolchain (worked around in agent) | **WORKED AROUND** — `platformIp_others.go` resolves the egress IP by UDP `connect`+`LocalAddr` (no interface enumeration). The toolchain fix is `patches/0006` (#1211, from `golang-1.26.1-3` and agent `-10`); the workaround stays, it is still correct. |
| **B4** | `getPlatformDetails`/`Hostname` shell out (`lsb_release`, `hostname --fqdn`) → repeating B1 landmines on the health path. | agent | **FIXED** — exec-free via `syscall.Uname` + `os.Hostname()` (`platform_haiku_details.go`, `platform_unix.go`). |
| **B5** | `-register` fingerprint gatherer shells out (`dmidecode`, `ls`) → B1. | agent | **FIXED** — in-process hardware hash (`hardwareInfo_haiku.go`; hostname + net addrs/MACs). |

Notes: the advanced-instances activation tier was **not** needed (MDS accepted
the command on the standard tier; the wall was B1, not the tier). `syscall.Uname`
(compile-only in M4) is now hardware-verified here.

### How to reproduce the runtime (on a Haiku arm64 instance)

```sh
# 0. Build the 8 binaries as in "How to reproduce" above; copy them into a
#    dedicated dir on the instance, e.g. /boot/home/ssm-real/bin (the agent's
#    path logic then uses that dir as its program folder — isolated from any
#    other agent). Create a hybrid activation with an ssm.amazonaws.com-trusted
#    role carrying AmazonSSMManagedInstanceCore:
#      aws ssm create-activation --iam-role <role> --registration-limit 1 ...
# 1. Register (writes the on-prem Vault under /var/lib/amazon/ssm):
./amazon-ssm-agent -register -id <ActivationId> -code <ActivationCode> \
    -region <region> -y
# 2. Run the worker directly to reach Online (core→worker spawn hits B1):
./ssm-agent-worker
# 3. Confirm:
aws ssm describe-instance-information --filters \
    Key=InstanceIds,Values=<mi-...>
```
