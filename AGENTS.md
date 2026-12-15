# DeBeOS — ARM-first OS (AGENTS.md)

Guidance for AI agents and human contributors working in this tree.

## What this is

**DeBeOS**, an independent operating system project descended from
[Haiku](https://www.haiku-os.org/) and BeOS (see [README.md](README.md)). Haiku and
BeOS are the **historical lineage** and the bulk of the code is still Haiku's, under
its own licence — but DeBeOS **does not track or merge from upstream Haiku**. A
read-only `haiku-upstream` remote exists for reference and lineage only, and is never
merged.

Practically, that means: **work here is DeBeOS's own implementation, not a patch
meant for Haiku.** Frame driver and kernel changes that way. Several bugs fixed in
this tree are generic Haiku bugs affecting every architecture; they are fixed here and
documented plainly, and that is the end of the obligation. If something is genuinely
upstream-worthy for Haiku itself, say so as a separate, explicit, optional path —
never as the default (Haiku's contribution policy rules out most AI-assisted patches
anyway).

DeBeOS is **ARM-first**: AWS Graviton / ARM64 EC2 is the current flagship, with
Raspberry Pi 5, Raspberry Pi 3 and RISC-V on the roadmap. The active work
concentrates in two areas:

- **arm64 kernel** — `src/system/kernel/arch/arm64/`
  - GICv3 ITS interrupt controller: `gicv3_its.cpp`, `gicv3_its.h`, `gicv3_regs.h`
  - MMU / page tables: `VMSAv8TranslationMap.cpp`
- **ENA network driver** (AWS Elastic Network Adapter) —
  `src/add-ons/kernel/drivers/network/ether/ena/` (`ena.cpp`, `ena.h`,
  `ena_plat.cpp`, and the vendored `ena-com/` common layer)
  - Fault-injection tester: `src/bin/ena_fault/`

When touching these, prefer keeping the vendored `ena-com/` layer close to its
upstream shape; Haiku-specific glue lives in `ena_plat.cpp`/`ena.cpp`.

## Repository layout

- `src/` — all source (kernel `system/`, drivers `add-ons/`, `apps/`, `kits/`,
  `servers/`, `bin/`, `libs/`, `tests/`)
- `headers/` — public (`os/`), private (`private/`), and POSIX headers
- `docs/` — developer and API docs (`docs/develop/`, `docs/user/`)
- `graviton/docs/archive/` — resolved/superseded design notes kept for history only; it is **not** current context, do not plan or cite from it as live state
- `build/jam/` — Jam build logic and user build config docs
- `3rdparty/` — third-party integrations and helper scripts
- `configure`, `Jamfile`, `Jamrules` — top-level build entry points

Each git commit maps to one logical change; kernel-arch and driver changes are
kept in separate commits.

## Build system — Jam (not make, not Brazil)

Full details are in `ReadMe.Compiling.md`. Quick reference:

Configure a build for ARM64 into a `generated.*` directory (from a non-Haiku
host, cross-compiling with the `buildtools` checkout beside this repo):

```bash
mkdir generated.arm64 && cd generated.arm64
../configure --cross-tools-source ../../buildtools --build-cross-tools arm64
```

`configure` writes `BuildConfig` under `generated/build/`. Re-run it only if you
change `configure` itself or update the cross-tools; otherwise just re-run `jam`.

Common `jam` invocations (run from the repo root or from inside a `generated.*`
dir; `-q` = quit on first error):

```bash
jam -q @nightly-anyboot      # bootable anyboot image (haiku-nightly-anyboot.iso)
jam -q @nightly-raw          # raw disk image (haiku.image)
jam -q <Target>              # build one component, e.g. `jam -q kernel_arm64`
jam -qa <Target>             # force rebuild of a component
```

To build a single component from its source dir when your output dir isn't the
default `generated/`:

```bash
jam -q -sHAIKU_OUTPUT_DIR=<path to generated dir> <Target>
```

Building for ARM/ARM64 also needs `mkimage` installed (see `ReadMe.Compiling.md`
→ "Haiku for ARM"). See `build/jam/UserBuildConfig.ReadMe` and
`UserBuildConfig.sample` to customize a build.

> Note: builds are large and slow. Redirect `jam` output to a log and inspect
> the tail rather than streaming everything:
> `jam -q @nightly-anyboot > build.log 2>&1; tail -n 40 build.log`

## Coding style

- Indentation: **tabs**, width 4 — for `.c`, `.cpp`, `.h` (see `.editorconfig`).
- Follow the
  [Haiku Coding Guidelines](https://www.haiku-os.org/development/coding-guidelines/)
  and match the style of the surrounding file.
- Use inclusive terminology (allowlist/denylist, primary/replica, etc.).
- Keep comments at the density of the file you're editing; explain *why*, not
  *what*, for non-obvious kernel/driver logic.

## Testing & verification

- There is no fast unit-test loop for kernel/driver changes — verify by
  building the relevant target, then booting an image under an emulator
  (QEMU is the usual choice for ARM64) or on real Graviton hardware.
- The ENA driver has a fault-injection path (`ena_fault`, driven by an ioctl)
  used to exercise reset/error-unwind and race conditions — use it when
  touching device lifetime, reset, or descriptor-reclaim code.
- After any change, always build the affected target before considering the
  work done.

### AWS Graviton test target

Booting is verified on real AWS Graviton (arm64) EC2 instances in **us-east-2**
(Ohio), DeBeOS's home region. The canonical and candidate AMIs, the SSM-managed
test nodes, the bake pipelines and the package repo bucket
(`haiku-graviton-hpkg-<acct>-us-east-2`, behind packages.debene.dev) all live
there, and the in-tree scripts default to it when `AWS_REGION` is unset.
**us-west-2 is retired** (2026-11-06): no waves, no publishes, no bakes, and
the package-state table is gone from it. Never build, publish or test there.
A Claude Code session on Bedrock exports `AWS_REGION=us-west-2` for the model
endpoint; that value is not DeBeOS's region, so pass `--region us-east-2` (or
set `AWS_REGION=us-east-2` per command) for every DeBeOS AWS call.

- Each build is baked into an AMI named `haiku-<feature>-<ts>` and tagged
  `Project=haiku-graviton`. The **golden** image is whichever AMI carries the
  tag **`canonical=true`** — find it by that filter, never by newest date.
- `graviton/scripts/haiku-canonical` maintains the invariant *exactly one AMI
  is canonical*: `haiku-canonical check` guards it; `haiku-canonical promote
  <ami-id>` atomically moves the tag to a freshly baked image. Call `promote`
  as the last step of the bake loop.
- Test instances are **SSM-managed nodes** — inspect/drive them with
  `aws ssm` (e.g. `describe-instance-information`, `send-command`,
  `start-session`) rather than SSH. This works because the image ships a port of
  the official amazon-ssm-agent (`graviton/go-arm64/ssm-agent/`, fork
  [felipedbene/amazon-ssm-agent](https://github.com/felipedbene/amazon-ssm-agent)),
  which registers a native Haiku arm64 instance as an SSM node (`PlatformName`
  reports `Haiku`). The older interim
  [haiku-mgmt-agent](https://github.com/felipedbene/haiku-mgmt-agent) is legacy
  and no longer owns SSM registration.
- **Building HaikuPorts packages for arm64** (SDL2, glib2, harfbuzz, …) is done by
  running `haikuporter` **natively on a Graviton Haiku EC2 instance driven over SSM**,
  provisioned from the DeBeOS repo with `pkgman`. This is the current path — **not** the
  metal + QEMU-guest fleet, whose bootstrap-seeded images produce false "blockers" (a
  half-wired `python3.14`, bootstrap-only `freetype`) that a real native install does not.
  Full method and reproduction: `graviton/docs/native-ec2-builds.md`. HaikuPorts ships no
  arm64 repo, so building is required. Never ship feature-capped builds — fix the blocker.
- Credentials: obtain admin credentials for the test account through your
  organisation's credential tooling (the exact command is in the maintainer's
  local, unpublished notes). Keep to describe/list unless a change is intended.

## Contributing / workflow

- `origin` is DeBeOS: `github.com/felipedbene/Haiku-Graviton` (repository not yet
  renamed). `graviton` is the working branch and DeBeOS's own trunk. The `master`
  branch is a historical mirror of upstream Haiku and is **no longer updated**.
- **`haiku-upstream` is read-only and is never merged.** Historical
  `Merge branch 'haiku:master'` commits predate the split and stay as-is for lineage
  credit; there will be no more of them. `.gitreview` (haiku.git / Gerrit) has been
  removed — it was inherited config and was never the push target.
- Work lands via topic branches merged into `graviton`. **Never commit directly to
  `graviton`.**
- Follow upstream code style; the C++ style guide still applies:
  <https://www.haiku-os.org/development/coding-guidelines/>.
- Do not commit or push unless asked. When you do, keep unrelated changes in
  separate commits and write focused, imperative commit subjects (see
  `git log` for the house style, e.g. `arm64: ...`, `ena: ...`).

## Issue tracking

The tracker is **this repo's GitHub issues** (`gh issue …`), and it is the source of
truth for what is open. The rule is **deduplicate, not suppress** — the backlog looking
long is never a reason to swallow a real defect.

Before filing, search **open and closed** issues for the same symptom *and* the same
code site:

```bash
gh issue list --state all --search "<symptom keywords>"
gh issue list --state all --search "<file or function name>"
```

A fix that landed under a different title still makes the finding a duplicate, so search
by code site as well as by wording.

- **A match exists** → comment on it with the new evidence. Never open a second issue
  for a defect that already has one.
- **No match, and the finding is substantiated** (a named reproduction, or `file:line`
  evidence that the defect is real) → **file it.** One issue per defect: do not split one
  defect across several, and do not bundle several into one.
- **No match, but the finding is unsubstantiated** — a suspicion, a style nit, or
  something noticed in passing while fixing something else and not run down → it does
  **not** become an issue. Put it in the PR body under incidental observations, where it
  stays attached to the evidence without claiming to be a tracked defect.

**Closing is as much of the job as opening.** When a fix lands and is verified, close the
issue with the evidence. Note that this repo squash-merges, so a merged topic branch's
tip is **never** an ancestor of trunk — `git merge-base --is-ancestor` will wrongly say
the work is unmerged. Verify by content instead:

```bash
git show origin/graviton:<path> | grep <symbol>
```

## Useful references

- Source browsers: <https://git.haiku-os.org/> and
  <https://grok.nikisoft.one/opengrok/>
- API docs: <https://api.haiku-os.org>
- DeBeOS issue tracker: this repo's GitHub issues (`gh issue list`) — see
  "Issue tracking" above. <https://dev.haiku-os.org/> is **upstream Haiku's** tracker
  and is reference only; DeBeOS defects are never filed there.
