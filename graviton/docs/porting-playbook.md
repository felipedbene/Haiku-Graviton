# DeBeOS arm64 porting playbook (symptom → root cause → fix)

Issue: #90 (part of #58). A living, greppable reference for porting HaikuPorts
recipes to native Graviton (arm64). Grounded in the 54+ ports actually converted
`failed → built` across the #136 waves — PRs #245/#246/#247 (keystone recipe
unblockers), #275 (a–e), #276 (m–r), #277 (f–l), #280 (s–z), and #271/#272
(source recovery). Every fix below shipped as a DeBeOS overlay recipe under
`graviton/haikuports-patches/recipes/` and was proven native `RC=0` with a
non-empty `.hpkg`.

**How to use this.** Read the exact build-log line, grep this file for a phrase
from it, jump to the failure class, apply the fix, cite the example port. When a
new port fails, triage with the [TARGET-SPEC template](#target-spec-template) at
the end and, once fixed, add a row to the class table here — this document is the
memory that keeps per-port flags from being re-derived.

**Ground rules (read once).**

- These are **DeBeOS overlay recipes, not upstream submissions.** Nothing here is
  offered back to HaikuPorts (project policy). Frame every fix as a
  portability/build-system correction for our tree.
- **Success is a harvested non-empty `.hpkg`, never an exit code.** See
  [the empty-package trap](#class-9-the-empty-package-trap) and
  [build_state=built ≠ published](#build_statebuilt--published).
- **None of the fixes below is a feature cut.** Feature-capped builds are a
  separate, discouraged category (see `haikuports-patches/README.md`); the classes
  here are missing tools, policy floors, arch guards, and portability edits that
  leave the package doing what upstream intends.

---

## Quick index (grep the symptom)

| # | Class | One-line log signature |
|---|---|---|
| 1 | [CMake 4.x pre-3.5 policy removal](#class-1-cmake-4x-pre-35-policy-removal) | `Compatibility with CMake < 3.5 has been removed` |
| 2 | [Undeclared build tool in the chroot](#class-2-undeclared-build-tool-in-the-haikuporter-chroot) | `<tool>: command not found` / `Error 127` |
| 3 | [gettext autoreconf / autopoint](#class-3-gettext-autoreconf--autopoint) | `AM_GNU_GETTEXT_VERSION` / `Can't exec "autopoint"` |
| 4 | [static/shared lib install](#class-4-staticshared-lib-install-conflict) | `rm: cannot remove lib*.a` / `prepareInstalledDevelLibs` |
| 5 | [x86-only compiler flags on arm64](#class-5-x86-only-compiler-flags-on-arm64) | `unrecognized command-line option '-msse2'` |
| 6 | [config.guess can't name arm64](#class-6-configguess-cannot-name-the-arm64-host) | `uname -m = arm64` → `cannot guess build type` |
| 7 | [LTO without a linker plugin](#class-7-lto-without-a-linker-plugin) | `LTO support has not been enabled` / `only with linker plugin` |
| 8 | [Missing / no CMAKE_BUILD_TYPE](#class-8-missing-cmake_build_type) | `invoking cmake without CMAKE_BUILD_TYPE specified` |
| 9 | [The empty-package trap](#class-9-the-empty-package-trap) | build "succeeds", `.hpkg` is ~800 B |
| 10 | [Missing autotools aux files](#class-10-missing-autotools-aux-files) | `required file 'install-sh' not found` |
| 11 | [Install target references missing files](#class-11-install-target-references-optional-outputs) | `mv: cannot stat …` / `sed: can't read …x86_64…` |
| 12 | [Source availability / checksum drift](#class-12-source-availability--checksum-drift) | `checksum` mismatch / 403 / dead DNS / HTML error page |
| 13 | [Hardcoded cross-compiler prefix](#class-13-hardcoded-cross-compiler-prefix) | `aarch64-unknown-haiku-g++: No such file or directory` |
| 14 | [Poisoned build-tool package](#class-14-poisoned-build-tool-package) | `Unhandled pheader type in parse 0x6474e553` |
| 15 | [runConfigure CFLAGS/CXXFLAGS needs -O](#class-15-runconfigure-cflags-override-without-optimization-flags) | `runConfigure: Must specify optimization flags when overriding C[XX]FLAGS` |
| 16 | [multiple definition (GCC10 -fno-common)](#class-16--fno-common-duplicate-symbols-at-link-time) | `ld: multiple definition of '<sym>'` |
| 17 | [CMake FetchContent offline fetch](#class-17-cmake-fetchcontent-wants-the-network-at-configure-time) | `FetchContent_MakeAvailable` / `Modules/FetchContent.cmake:<line>` |
| 18 | [Missing link-time library](#class-18-missing-link-time-library-ld-cannot-find--llib) | `ld: cannot find -l<lib>: No such file or directory` |
| 19 | [Build system does not recognise aarch64](#class-19-build-system-does-not-recognise-aarch64arm64) | `"Platform '' not supported"` / `unknown word-size for arch: aarch64` |
| 20 | [Prerequisite package/tool not published](#class-20-prerequisite-packagetool-not-published) | `unable to resolve (pre)required packages` / `Package 'X' … not found` |
| 21 | [Python setup.py needs setuptools](#class-21-python-setuppy-needs-setuptools--pkg_resources) | `ModuleNotFoundError: No module named 'pkg_resources'` |
| 22 | [Removed/renamed Haiku API or moved header](#class-22-removedrenamed-haiku-api-or-moved-header) | `'BSplitView' does not name a type` / `fatal error: <X.h>: No such file` |
| 23 | [Install writes to read-only /packages](#class-23-install-writes-to-read-only-packages) | `mkdir: cannot create directory '/packages/…_devel-…': Read-only file system` |
| 24 | [Source-acquisition tool missing on host](#class-24-source-acquisition-tool-missing-on-the-builder-host) | `Error: '<hg\|svn\|lha>' is not available, please install it` |
| 25 | [Wave-driver round cap (not a port defect)](#class-25-wave-driver-round-cap--not-a-port-defect) | `gave up after <N> attempts` |
| 26 | [Dependency present but unresolved (not absent)](#class-26-dependency-present-but-unresolved--not-absent) | `DEP_NO_PROGRESS [<verdict>]` |
| 27 | [C++11 narrowing conversion is an error](#class-27-c11-narrowing-conversion-is-an-error) | `error: narrowing conversion of '-1' … [-Wnarrowing]` |
| 28 | [configure's compile probe failed — read config.log](#class-28-configures-compile-probe-failed--cause-is-in-configlog) | `C compiler cannot create executables` / `could not compile test program either way` |
| 29 | [The autotools re-run itself breaks](#class-29-the-autotools-re-run-itself-breaks) | `AM_INIT_AUTOMAKE expanded multiple times` / `aclocal: error: … failed with exit status` |
| 30 | [Recipe names a patch file that is not staged](#class-30-recipe-names-a-patch-file-that-is-not-staged) | `Error: patch file "…" not found` |
| 31 | [Port has no recipe in the tree](#class-31-port-has-no-recipe-in-the-tree) | `Error: <port> not found in repository` |
| 32 | [Linux-only CPU-affinity / cpuset API](#class-32-linux-only-cpu-affinity--cpuset-api) | `CPU_ISSET_S` / `CPU_ALLOC` / `undefined reference to 'CPUSET_ZERO'` |
| 33 | [undefined reference to a symbol Haiku lacks](#class-33-undefined-reference-to-a-symbol-haiku-does-not-provide) | `undefined reference to 'WCOREDUMP'` |
| 34 | [meson invoked without `--buildtype`](#class-34-meson-invoked-without---buildtype) | `invoking meson without --buildtype` |

Classes 15–17 were surfaced by the #136 re-wave secondary-blocker triage (see
[that section](#secondary-blocker-tail-136-re-wave-of-classes-38467101113) at the end of
this document) and **reserved but never encoded in `haiku-triage-failures` until #488** —
which is why 20 + 13 + 3 ports sat in UNMATCHED with a class already written for them.
**Classes 18–24 were mined from the real UNMATCHED backlog by
`graviton/scripts/haiku-pattern-miner`** (see
[How classes 18–24 were mined](#how-classes-1824-were-mined--the-unmatched-frontier)).

**Classes 27–34 came from reading all 639 available backlog logs (#488).** Three of them
(30, 31 and — in its operator half — 28) are not port defects either: they route to
whoever stages the overlay or provisions the chroot. The same pass extended classes 5, 18
and 21 rather than minting near-duplicates, and split UNMATCHED into a *ruleset gap* and a
*no diagnostic captured* bucket — see
[The 99 that no regex can classify](#the-105-unmatched-logs-that-no-regex-can-classify).

**Classes 25–26 are not port defects at all** — they are the *wave driver's* own
failure modes, split out of Class 20 in #485/#486 once `haiku-nativebuild` started
reporting what it had measured instead of guessing. Both are ordered **before** Class 20
in `haiku-triage-failures`, because a driver-side failure stops at haikuporter's resolve
step and therefore carries Class 20's wording too.

---

## Class 1: CMake 4.x pre-3.5 policy removal

**By far the largest class this session** (opencc, polyclipping, robin_map,
recastnavigation, portsmf, primesieve, qhull, pystring, minisign, gflags,
squirrel, tidy, uchardet, zopfli, slack++, surgescript, teeworlds, toluapp,
unshield, sdl2_sound, serious_sam, vvvvvv, vc, yaml_cpp0.7, yaml_cpp0.8, cmake_haiku,
openal, libjxl — and json_c earlier).

**Symptom (configure aborts at `CMakeLists.txt` line 1-3):**
```
CMake Error … Compatibility with CMake < 3.5 has been removed from CMake.
… add -DCMAKE_POLICY_VERSION_MINIMUM=3.5 to try configuring anyway.
```

**Root cause.** The builder's CMake is 4.x. CMake 4 removed the compatibility
shim for `cmake_minimum_required(VERSION <3.5)`, so any project (or bundled
`add_subdirectory()` tree) that declares an old minimum hard-errors before it
looks at anything else.

**Fix.** Add the policy floor to the `cmake` invocation:
```sh
cmake . \
    -DCMAKE_INSTALL_PREFIX=$prefix \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5
```
(as in `recipes/opencc-1.1.4.recipe`). It only raises the floor, so projects
requesting a newer minimum are unaffected, and a duplicate `-D` of the same value
is harmless.

**The #47 caveat — where the systemic fix reaches and where it doesn't.**
`haikuporter-cmake-policy-minimum.patch` appends the flag **once** to
haikuporter's shared `cmakeDirArgs` shell variable (`HaikuPorter/Port.py`), so
every recipe that passes `$cmakeDirArgs` — and every bundled tree it pulls in,
since it's a cache variable — gets the floor for free.
- **An env var cannot do this**: `HaikuPorter/Utils.py:filteredEnvironment()`
  strips everything but `PATH`/`LIBRARY_PATH`/`LC_ALL`/`TERM`, so exporting
  `CMAKE_POLICY_VERSION_MINIMUM` is dropped before `cmake` runs.
- **It does NOT reach a recipe whose `BUILD()` calls `cmake` with its own
  explicit arg list** (never interpolating `$cmakeDirArgs`). That is most of the
  #280 ports, and is why the per-recipe `-D` is still needed there.
- `serious_sam` needed the flag on **all three** of its `cmake` subdir calls.

---

## Class 2: Undeclared build tool in the haikuporter chroot

The #27 "coreutils" class — the single most common non-CMake failure.

**Symptom:** a common utility dies mid-build even though it exists in the base
image:
```
gzip: command not found            (Error 127)
unzip: command not found
which: command not found
msgfmt: No such file or directory  (Error 127)
configure: tar utility not found
```

**Root cause.** For its in-chroot phases (`BUILD()`, `INSTALL()`, `TEST()`)
haikuporter mounts **only the recipe's declared `BUILD_PREREQUIRES`** plus a fixed
base set into the build chroot. A recipe that shells out to a tool it never
declared dies with `command not found`, regardless of whether the tool is
installed on the builder host.

**A phase nuance that decides the fix.** `PATCH()` (and `downloadSource`/
`unpackSource`) run on the builder **HOST**, *before* the build chroot exists —
`Main.py` calls `port.patchSource()` ahead of `port.build()`, and only `build()`
enters `ChrootSetup`. So a tool used in `PATCH()` must be on the **host**, and a
`cmd:` in `BUILD_PREREQUIRES` will not help it (that reaches only the chroot).
`hexcompare` is the trap: its recipe already declares `cmd:dos2unix`, yet its
`PATCH()` (`dos2unix general.h …`) still failed `command not found` because the
lean builder host had no dos2unix. Its host provisioning was the fix, not the
recipe.

**Fix — two shapes; pick by whether the tool is universal or feature-specific.**

1. **Systemic (universal build utilities).** `gzip`, `tar`, `unzip`, `which` are
   the coreutils-tier tools any `make install` / configure / autogen.sh assumes.
   They are seeded into **every** chroot via haikuporter's own base set,
   `HaikuPorter/ShellScriptlets.py:scriptletPrerequirements` (which already carries
   coreutils/bash/sed/grep/…), patched idempotently by
   `graviton/scripts/haiku-provision-native-builder` — see
   `haikuports-patches/haikuporter-scriptlet-build-tools.patch` (#136). No
   per-recipe edit is needed for these, and it reaches ports never touched. The
   same four (plus dos2unix) are also added to the provisioner's host install list
   so host-side `PATCH()` has them too. This is the analogue of the CMake-policy
   systemic fix (#47/#136) and clears the whole recurring class on a rebake.
2. **Per-recipe (feature-specific tools).** A tool only some ports use stays a
   declared `cmd:` prerequisite in the overlay recipe — putting it in every chroot
   would over-broaden (gettext is a 16 MB package):
   ```
   BUILD_PREREQUIRES="
   	haiku_devel
   	cmd:msgfmt
   	cmd:pkg_config
   	"
   ```

**Tool → provider map (measured against the #136 Class-2 wave logs).** All
providers confirmed present in the DeBeOS arm64 pool.

| Missing tool | Fix shape | Declare / provider | Example ports |
|---|---|---|---|
| `gzip` (manpage compress on `make install`) | **systemic** | scriptletPrereq → `gzip` | atari++, convmv, djvu, kakoune, libtermkey, mdate, unibilium |
| `tar` (install step / `configure` "tar utility not found") | **systemic** | scriptletPrereq → `tar` | instead, mm_common |
| `unzip` (unpack a bundled archive) | **systemic** | scriptletPrereq → `unzip` | betterspades |
| `which` (autogen.sh / pkg-config probe) | **systemic** | scriptletPrereq → `which` | autotrace |
| `dos2unix` (used in host-side `PATCH()`) | **host provision** | provisioner TOOLS → `dos2unix` | hexcompare (recipe already declared it) |
| `msgfmt` | per-recipe | `cmd:msgfmt` (+`cmd:pkg_config`) → gettext | blobwars |
| `msgattrib` | per-recipe | `cmd:msgattrib` → gettext | neverball |
| `perl` (dcgen / generated headers) | per-recipe | `cmd:perl` | coreutils (#27) |
| `yacc` / bison-generated parser | per-recipe | `cmd:yacc` (bison provides it) | tmux |

**Not this class — do not mis-tag as auto-recoverable.** A bare `Error 127` also
appears when: a `configure` conftest binary fails to build then "runs" (`cdrtools`:
`OBJ/.../align_test: No such file or directory`); an empty cross-prefix expands to
`-gcc` (`gdb`, really a Class-13/toolchain issue); a `*-config` probe returns `no`
and the shell tries to run it (`libassuan`, whose real error is `libgpg-error was
not found` — a missing dependency); a Makefile hardcodes a secondary-arch compiler
that does not exist on arm64 (`protrekkr`: `g++-x86`); or an `autogen.sh` demands a
version-pinned tool the pool does not carry (`libmypaint`: `automake-1.16`, a
Class-3 autoreconf fix). These need per-port judgement, not a `cmd:` add.

**Note on coreutils' second symptom.** `ln: failed to create hard link …:
Operation not allowed` is a **non-fatal** gnulib configure probe ("whether rename
manages hard links correctly"): Haiku returns EPERM for that same-name hard-link
test, configure records it and continues. Only the missing `cmd:perl` was fatal.
Don't chase the hard-link message.

---

## Class 3: gettext autoreconf / autopoint

**Symptom (autoreconf phase):**
```
configure.ac: error: possibly undefined macro: AM_GNU_GETTEXT_VERSION
      AC_LIB_* / AM_GNU_GETTEXT undefined
autoreconf: Can't exec "autopoint" … autopoint failed
configure: error: Internationalization tools missing
```

**Root cause (two parts).** A port that regenerates its build system with
`autoreconf` and whose `configure.ac` uses the gettext macros fails because
(a) `cmd:autopoint` is not in the chroot — the recipe never declared it, so even
though `gettext` is installed on the builder **host** (#293) it is not mounted
into the per-port chroot — **and** (b) even with autopoint present, gettext's m4
macros (`gettext.m4`, `nls.m4`, `lib-prefix.m4`, `lib-link.m4`, …) install under
`/boot/system/data/gettext/m4`, **not** the default aclocal dir, so `aclocal`
cannot expand `AM_GNU_GETTEXT` / `AM_GNU_GETTEXT_VERSION` / `AM_NLS` / the
`AC_LIB_*` helpers unless that dir is on `ACLOCAL_PATH`.

**Why the fix is per-recipe, not systemic (contrast with Class 2).** Class 2 put
`gzip`/`tar`/`unzip`/`which` into every chroot by appending to
`scriptletPrerequirements`. That lever **cannot** solve Class 3: both halves of
the fix are `BUILD()`-body actions — an `export ACLOCAL_PATH=…` and running
`autopoint --force` **before** `autoreconf` — and `scriptletPrerequirements` only
*mounts packages*; it can neither set an env var inside a recipe's `BUILD()` nor
reorder that recipe's own `autoreconf` call. Mounting `gettext` into every chroot
(the only systemic option) would still leave part (b) unfixed — `aclocal` would
not look in `/boot/system/data/gettext/m4` — while re-broadening the exact 16 MB
gettext package #293 deliberately kept per-recipe (and, because `autopoint` ships
in the *same* package as `msgfmt`/`msgmerge`, a systemic `cmd:autopoint` is a
systemic `cmd:msgfmt` — the thing #293 scoped out). `autopoint` is also
consistent with its sibling autotools (`autoconf`/`automake`/`libtool`), which
are themselves declared **per-recipe**, not in the base set. So Class 3 is fixed
with a per-recipe overlay per port.

**Systemic enabler that IS required (already landed).** The overlays only resolve
because #293 installs the full `gettext` package on the builder **host**: a
`cmd:autopoint` prerequisite is mounted into the chroot only if it is resolvable
against the host pool. On a pre-#293 AMI `cmd:autopoint` was unresolvable, which
is why the 2026-09-15 wave failed even for ports whose overlay already declared
it (e.g. libexif). **Class 3 overlays therefore clear only on a rebake that
includes #293 + these overlays, then a re-wave.**

**Fix** (from `recipes/libcddb-1.3.2.recipe`):
```sh
BUILD_PREREQUIRES="
	…
	cmd:autopoint       # provided by the gettext package (host-installed by #293)
	cmd:gettext         # same package; declare where the recipe had neither
	"

BUILD()
{
	export ACLOCAL_PATH="/boot/system/data/gettext/m4${ACLOCAL_PATH:+:$ACLOCAL_PATH}"
	autopoint --force        # MUST precede autoreconf; refreshes the m4 macros
	libtoolize --force --copy --install
	autoreconf -fi
	runConfigure ./configure --disable-static
	make $jobArgs
}
```
`autopoint --force` must run **before** `autoreconf -fi`. For a port driven by
`./autogen.sh`, export `ACLOCAL_PATH` before the script (it runs `aclocal`
itself); autopoint is invoked inside.

**Tool → provider map.** One package covers the whole class:

| Needed in chroot | Provider (arm64 pool) | Reaches chroot via |
|---|---|---|
| `cmd:autopoint`, the `gettext.m4`/`nls.m4`/`lib-*.m4` macros | `gettext` | per-recipe `BUILD_PREREQUIRES` (host-installed by #293 → resolvable) |
| `cmd:msgfmt` / `cmd:msgmerge` (configure-time i18n probes) | `gettext` (same package) | same declaration — no extra line needed |

**The 11 Class-3 ports (measured against the wave logs).** All get a per-recipe
overlay in `haikuports-patches/recipes/`; 10 use the ACLOCAL_PATH+autopoint
pattern, 1 (rpcsvc_proto) is a deeper variant. All 11 are expected to clear on
**rebake (#293 + overlays) + re-wave**.

| Port | Exact log signature | Fix |
|---|---|---|
| aiksaurus | `undefined macro: AM_NLS` | declare `cmd:autopoint`+`cmd:gettext`; ACLOCAL_PATH + `autopoint --force` before `./autogen.sh` |
| axel | `undefined macro: AM_GNU_GETTEXT_VERSION` (m4/gettext.m4) | had `cmd:gettext`; add ACLOCAL_PATH + `autopoint --force` before `autoreconf -fi` |
| dovecot | `undefined macro: AC_LIB_PREPARE_PREFIX` (+`AC_LIB_RPATH/…`) | had `cmd:gettext`; add ACLOCAL_PATH + `autopoint --force` |
| enca | `undefined macro: AC_LIB_PREPARE_PREFIX` (m4/librecode.m4) | had `cmd:gettext`; add ACLOCAL_PATH + `autopoint --force` |
| libcddb | `AM_GNU_GETTEXT_VERSION` + `AC_LIB_*` undefined | existing overlay (full pattern) — clears on rebake |
| libexif | `Can't exec "autopoint": No such file` | #52 overlay declared `cmd:autopoint`; **strengthened** here with ACLOCAL_PATH + `autopoint --force` |
| libggz | `checking for msgmerge... no` → `Internationalization tools missing` | existing overlay: `cmd:autopoint`→gettext also supplies msgmerge; clears once resolvable (#293) |
| libhangul | `AM_GNU_GETTEXT` + `AM_GNU_GETTEXT_VERSION` + `AC_LIB_*` undefined | existing overlay (full pattern) — clears on rebake |
| libmtp | `undefined macro: AC_LIB_PREPARE_PREFIX` | had `cmd:gettext`; add ACLOCAL_PATH + `autopoint --force` |
| xcftools | `AM_GNU_GETTEXT` + `AC_LIB_*` undefined | declare `cmd:autopoint`+`cmd:gettext`; add ACLOCAL_PATH + `autopoint --force` |
| rpcsvc_proto | `autopoint: *** found more than one invocation of AM_GNU_GETTEXT_REQUIRE_VERSION` | **deeper variant** — see below |

**Deeper variant — rpcsvc_proto.** Here autopoint *is* present but aborts: the
port's `configure.ac` carries an old-gettext compat shim
(`m4_ifndef([AM_GNU_GETTEXT_REQUIRE_VERSION], …)`) *plus* the real
`AM_GNU_GETTEXT_REQUIRE_VERSION([0.19.2])` *plus* a redundant
`AM_GNU_GETTEXT_VERSION([0.20.2])`, so the string appears more than once and
autopoint's textual scan rejects it. DeBeOS ships a modern gettext where the
macro is always defined, so the overlay's `PATCH()` deletes the dead `m4_ifndef`
block and the redundant `AM_GNU_GETTEXT_VERSION`, leaving a single invocation.
The `libmetalink`/`libspectrum` case (needing `AM_PATH_XML2`, libxml2's macro, on
the aclocal path) is the same *mechanism* (macro dir off the default path) with a
different provider.

---

## Class 4: static/shared lib install conflict

**Symptom:**
```
rm: cannot remove '…/libfoo.a': No such file or directory
```
or `prepareInstalledDevelLibs` fails because both a shared and a static lib are
present.

**Root cause.** Upstream `makefile.shared` (or a shared-only build) installs only
the `.so`, so a recipe `INSTALL()` that does `rm $libDir/libfoo.a` fails because
the `.a` was never produced. Conversely, some builds emit both and
`prepareInstalledDevelLibs` chokes on the static one.

**Fix.** Make the removal tolerant, and drop the static lib **before**
`prepareInstalledDevelLibs`:
```sh
rm -f $libDir/libtomcrypt.{a,la}      # tolerant: rm -f, not rm
…
rm -f $libDir/liblinenoise.a          # drop static before:
prepareInstalledDevelLibs liblinenoise
```

**Example ports:** libtomcrypt, libtommath, libvterm (`rm`→`rm -f`); linenoise
(drop static before `prepareInstalledDevelLibs`).

---

## Class 5: x86-only compiler flags on arm64

**Symptom:**
```
c++: error: unrecognized command-line option '-msse2'
cc1plus: … '-mfpmath=sse' / '-msse3'
```

**Root cause.** The recipe or upstream Makefile hardcodes x86 SIMD flags
(`-msse2`, `-msse3`, `-mfpmath=sse`) that aarch64 gcc rejects.

**Fix.** Gate the flag on `x86`/`x86_64` (use `$effectiveTargetArchitecture` for
CMake toggles, `$targetArchitecture` for Makefile seds):
```sh
# CMake toggle (recipes/libsquish-1.15.recipe)
case "$effectiveTargetArchitecture" in
	x86|x86_64) SSE2="-DBUILD_SQUISH_WITH_SSE2=ON" ;;
	*)          SSE2="-DBUILD_SQUISH_WITH_SSE2=OFF" ;;
esac

# Makefile sed (recipes/nesalizer-1.0~git.recipe)
case "$targetArchitecture" in
	x86|x86_64) ;;
	*) sed -i 's/-mfpmath=sse//g; s/-msse3//g' Makefile ;;
esac
```

**Example ports:** libsquish (`-DBUILD_SQUISH_WITH_SSE2=OFF`), nesalizer (sed the
Makefile — also Class 7 and Class 9).

**Not every `-msse2` port is a flag gate — know when the signature lies.** The
Class-5 fix only works when there is a **non-SIMD (or NEON) code path to fall back
to.** `embree` 3.12.2 fails with the same `unrecognized command-line option
'-msse2'` line, but embree ≤ 3.12 has **no ARM/NEON ISA at all** — SSE2 is baked
into its only backend, and `-DEMBREE_MAX_ISA=DEFAULT` has nothing to select on
aarch64. Gating the flag would just yield a library with no working kernel. NEON
support only arrived in embree 3.13, so embree is a **version-bump / real port,
not a Class-5 one-liner — deferred-hard** (see the deferred list at the end).

**Catch this (and the related x86 assumptions) up front.**
`graviton/scripts/haiku-port-lint` (see [port-hygiene.md](port-hygiene.md), #341) greps a
source tree / recipe for x86-only flags and preprocessor arms, x86 SIMD intrinsics with
no NEON path, IFUNC, `char`-signedness, and CPU-string blind spots — the mechanical,
before-the-build companion to this reactive playbook. When SSE/AVX intrinsics have no
NEON equivalent, build-depend on **SIMDe** (`devel:simde`,
`haikuports-patches/recipes/simde-0.8.2.recipe`) rather than cutting the feature.

---

## Class 6: config.guess cannot name the arm64 host

The #71 class.

**Symptom:**
```
uname -m = arm64
configure: error: cannot guess build type; you must specify one
      -- or, from CMake --
GetHostTriple.cmake:54 (message): Failed to execute … /cmake/config.guess
```

**Root cause.** Haiku's `uname -m` reports **`arm64`**; GNU `config.guess`/
`config.sub` expect **`aarch64`**. An old vendored `config.guess` can't match,
exits non-zero, and the caller aborts.

**Two sub-cases with different fixes:**

1. **Autotools port that runs both `config.guess` and `config.sub`.** `config.sub`
   already canonicalises `arm64-unknown-haiku` → `aarch64-unknown-haiku` on our
   box, so the fix is just to route through `runConfigure` (which supplies the
   host triple) instead of a bare `./configure $configureDirArgs`:
   ```sh
   runConfigure ./configure --program-suffix=-$portVersion
   ```
   *Example:* autoconf2.71 (mirrors the working sibling autoconf-2.72).

2. **LLVM-style consumer that reads `config.guess` RAW (never runs
   `config.sub`).** Here `-DLLVM_HOST_TRIPLE=` does **not** help, because
   `get_host_triple()` still runs the vendored script and still aborts. Replace
   the vendored `config.guess` outright, scoped to arm64
   (`recipes/llvm21-21.1.8.recipe`, #71):
   ```sh
   if [ "$effectiveTargetArchitecture" = arm64 ]; then
       printf '#!/bin/sh\necho aarch64-unknown-haiku\n' > llvm/cmake/config.guess
       chmod +x llvm/cmake/config.guess
   fi
   ```
   *Example:* llvm21 (and via it, mesa). `llvm12-12.0.1-config-guess-arm64.patch`
   is the same fix applied as a `config.guess` `PATCHES` hunk for the older tree.
   **Any LLVM-derived tree hits this**, at whatever path it vendors the script —
   confirm it from the log line (`Failed to execute …/config.guess`) and replace
   that exact path: `haiku_format` reads `llvm/cmake/config.guess` (it builds
   clang-format from a full llvm-project tree via `-S llvm`), and `keystone` reads
   `llvm/cmake/config.guess` from its bundled LLVM MC subset. Both took the
   identical arm64-scoped `printf … config.guess` block in `BUILD()` before the
   `cmake` call.

---

## Class 7: LTO without a linker plugin

**Symptom:**
```
cc1plus: error: LTO support has not been enabled in this configuration
lto1: … '-fno-fat-lto-objects' … only with linker plugin
```

**Root cause.** The recipe requests LTO (`-flto`,
`-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON`, `-fuse-linker-plugin`) but our gcc is
built without the LTO linker plugin.

**Fix.** Drop LTO — turn the CMake flag off, or sed `-flto`/`-fuse-linker-plugin`
out of the Makefile (same sed block as Class 5):
```sh
-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF        # draco
sed -i 's/-flto//g; s/-fuse-linker-plugin//g' Makefile   # nesalizer
```
The CMake toggle catches the common case where a project's own `CMakeLists.txt`
runs `check_ipo_supported()` and turns interprocedural optimisation on by default:
`unarr` failed with `cc1: error: LTO support has not been enabled in this
configuration` on every object until `-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF`
was added to its `cmake` line, exactly as for draco.

**Example ports:** draco, unarr (CMake `IPO=OFF`); nesalizer (Makefile sed).

---

## Class 8: Missing CMAKE_BUILD_TYPE

**Symptom:**
```
invoking cmake without CMAKE_BUILD_TYPE specified!
      -- or --
cmake … -DCMAKE_BUILD_TYPE=RelWithDebInfo without debug info packages specified
```

**Root cause.** The message is **not** CMake's own — it comes from haikuporter's
`cmake` wrapper (`HaikuPorter/ShellScriptlets.py:cmake()`), which shadows `cmake`
in every `BUILD()` shell and `exit 1`s when the configure invocation either omits
`CMAKE_BUILD_TYPE` entirely, or passes `RelWithDebInfo` without a matching
`_debuginfo` subpackage. Two sub-signatures:

- `invoking cmake without CMAKE_BUILD_TYPE specified!` — no type at all.
- `-DCMAKE_BUILD_TYPE=RelWithDebInfo without debug info packages specified` — a
  type, but the wrong one for a recipe with no debug-info subpackage.

**Fix (systemic — preferred, #136).** Default the build type in the wrapper
itself, on the native builder, via
`graviton/scripts/haiku-provision-native-builder` (section 2a-4; see
`graviton/haikuports-patches/haikuporter-cmake-build-type-default.patch`). It
rewrites only the wrapper's two `exit 1` branches: a missing type becomes
`-DCMAKE_BUILD_TYPE=Release`, and `RelWithDebInfo`-without-`_debuginfo` is
rewritten to `Release` — both are exactly the wrapper's own printed advice. This
clears the whole class on a rebake, reaching every CMake port regardless of how it
spells the `cmake` call.

**Why not the Class-1 channels.** Unlike `CMAKE_POLICY_VERSION_MINIMUM`, this
cannot ride an environment default: the wrapper inspects the command line only,
and CMake reads `CMAKE_BUILD_TYPE` from `-D`/cache, never the env. And a blanket
`-DCMAKE_BUILD_TYPE=Release` on `cmakeDirArgs` would *regress* known-good ports —
a library passing its own `RelWithDebInfo` **with** a `_debuginfo` subpackage would
then trip the wrapper's "`Release` **with** debug info packages specified" guard
and start aborting. Patching only the two always-fail (`exit 1`) branches has a
**zero** no-regression surface — no port that built successfully ever traversed
them — and leaves the `Release`/`_debuginfo`-mismatch guard byte-for-byte intact.

**Fix (per-recipe — fallback).** Set the type on the recipe's own `cmake` call
(usually alongside the Class 1 policy flag):
```sh
cmake . … -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5
```
Note this path is *fragile* for this class: a per-recipe overlay reaches the
builder only through the input-source-package path, which haikuporter silently
re-extracts (reverting the edit) unless the recipe mtime is pinned forward of the
source package (see `recipes/README.md`). Four Class-8 ports carried a correct
per-recipe overlay yet still failed the wave for exactly this reason — which is
why the systemic wrapper fix is preferred.

**Example ports (all 10 #136 Class-8):** `invoking cmake without
CMAKE_BUILD_TYPE`: cmake_haiku, freegish, lensfun, libmirage, nogravity, sais,
sawteeth, superfreecell. `RelWithDebInfo` without debug info: epoll_shim, flac13.

---

## Class 9: The empty-package trap

**The most dangerous class — the build "succeeds" and ships nothing.**

**Symptom.** haikuporter exits 0, but the harvested `.hpkg` is ~800 B and
contains no binary. nesalizer shipped an **804 B** hpkg this way.

**Root cause.** Upstream's Makefile has **no `install` target**, so the recipe's
`make … INSTALL_DIR=` no-ops. Nothing lands in `$binDir`, but nothing errors.

**Fix.** Install the built artifact explicitly
(`recipes/nesalizer-1.0~git.recipe`):
```sh
INSTALL()
{
	mkdir -p $binDir
	install -m0755 build/nesalizer $binDir/nesalizer
}
```

**Detection rule.** Never trust the exit code. After a build, assert the `.hpkg`
is non-trivial in size **and** `listAttr`/unpack shows the expected `bin/…`.
This is the operational form of "success is a harvested non-empty hpkg."

---

## Class 10: Missing autotools aux files

**Symptom:**
```
configure.in: error: required file 'install-sh' not found
try running autoreconf --install
```

**Root cause.** The recipe runs a bare `autoreconf` (or `./configure` on a tree
lacking the aux scripts), so `install-sh`/`missing`/`depcomp` are never copied in.

**Fix.** Use `autoreconf -fi` (force + install aux files):
```sh
autoreconf -fi        # was: autoreconf
```
This also covers ports whose `BUILD()` calls a vendored **`./autogen.sh`** that
regenerates `configure` without installing the aux scripts: `screen` (which does
`cd src; ./autogen.sh`) aborted with `required file 'install-sh' not found — try
running autoreconf --install`; replacing `./autogen.sh` with `autoreconf -fi` (and
declaring `cmd:autoreconf`) fixed it.

**Example ports:** bonnie++ (was `autoreconf`), screen (was `./autogen.sh`).

---

## Class 11: Install target references optional outputs

**Symptom:**
```
mv: cannot stat 'share/doc/mpc': No such file or directory
sed: can't read …/lvp_icd.x86_64.json: No such file or directory
```

**Root cause.** `INSTALL()` references a path that only exists in some
configurations — an optional doc dir the build didn't emit, or an
architecture-named file hardcoded to the x86 spelling (mesa names its Vulkan ICD
manifest `lvp_icd.aarch64.json` on arm64, not `lvp_icd.x86_64.json`).

**Fix.** Guard the optional move, or resolve arch-named files by glob:
```sh
[ -d share/doc/mpc ] && mv share/doc/mpc …          # musicpc: guard
lvpIcd=$(ls …/lvp_icd.*.json)                        # mesa: glob, not hardcoded
```
**Example ports:** musicpc (guard doc move), mesa (glob the ICD manifest).

---

## Class 12: Source availability / checksum drift

The #271/#272 source-recovery class. See also `graviton/docs/download-mirror.md`.

**Symptom:** the fetch fails **before** any compile:
```
Expected: CHECKSUM_SHA256=…   Got: …        (checksum mismatch)
HTTP 403 / 404 / HTTP 300 "Multiple Choices"
served a 3266-byte HTML error page (not a tarball)
Cloudflare "Just a moment…" challenge
```

**Root causes (distinguish them — the fix differs):**

| Sub-cause | What happened | Fix |
|---|---|---|
| **Benign recompression drift** | Forge (codeberg/bitbucket/github) regenerates the tag tarball non-deterministically; bytes drift, tree is unchanged | Update the recipe `CHECKSUM_SHA256` **after the integrity gate**; seed the verified tarball to the mirror. e.g. quicklaunch, samedi, uploadit, windowtailor, lnlauncher |
| **Version removed upstream** | The pinned version is gone (HTTP 300/404) | Version-bump to the current release; also fix any hardcoded `SOURCE_DIR`. e.g. libdsk 1.5.8→1.5.22, libfossil rev bump |
| **Provenance changed** | Mirror re-imported (cvs2git), top-dir + bytes differ | Move `SOURCE_URI` to the canonical distfile, fix `SOURCE_DIR`. e.g. mksh → MirBSD distfile |
| **Recipe bug (not drift)** | `SOURCE_URI_2` used `$SOURCE_FILENAME_2` before it was defined → fetched a directory-listing HTML page | Reorder so the filename is defined first. e.g. png2ico |
| **Egress-blocked** | Cloudflare challenge / unreachable port | **Not fixable by recipe** — needs a browser-solved fetch or maintainer-supplied tarball. e.g. speed_dreams, retro |

**THE INTEGRITY RULE (non-negotiable).** Never bump a checksum on trust. Fetch the
tarball, confirm its sha256, **extract it and verify the in-tree version matches
the pinned tag/version** (`configure.ac` `AC_INIT`, a `.rdef` `app_version`, a
`manifest.uuid`, `MKSH_VERSION`, …) **before** updating the recipe or seeding the
mirror. A blind bump pins garbage or content of unknown provenance. The recovery
agents correctly **rejected** ports where the gate failed (mksh's re-import,
libfossil's HTML page) rather than bump them.

---

## Class 13: Hardcoded cross-compiler prefix

**Symptom:**
```
make: aarch64-unknown-haiku-g++: No such file or directory (Error 127)
```

**Root cause.** A recipe (or raw Makefile) hardcodes the `aarch64-unknown-haiku-`
cross prefix. On a **native** builder only unprefixed `gcc`/`g++` exist.

**Fix.** Pass native `CXX=g++`/`CC=gcc`. Class-wide this is cleared by #186
(`16fcbe5dda`), which puts the arm64 triplet compilers on the in-chroot PATH — so
a recipe that goes through `runConfigure`/`$cmakeDirArgs` inherits the working
compiler and needs nothing. **A raw Makefile that picks `CC`/`CXX` out of the
environment does not**: `freeimage` builds with `make -f Makefile.gnu`, the env
`CXX` resolves to `aarch64-unknown-haiku-g++`, and it dies `No such file or
directory (Error 127)`. Force the native compiler on the make command line —
command-line assignment overrides both the environment and the Makefile — gated to
the primary arch so an x86 secondary build keeps haikuporter's compiler:
```sh
case "$targetArchitecture" in
	x86_gcc2|x86) ;;
	*) nativeCC="CC=gcc CXX=g++" ;;
esac
make -f Makefile.gnu $nativeCC …
```
**Example ports:** re2 (#52), freeimage (raw-Makefile variant).

---

## Class 14: Poisoned build-tool package

**Symptom:**
```
runtime_loader: /boot/system/bin/bison: Unhandled pheader type in parse 0x6474e553
```

**Root cause — NOT the loader.** `0x6474e553` is `PT_GNU_PROPERTY`, which Haiku's
`elf.h` doesn't define — a true statement, but a red herring. The real problem:
`bison-3.8.2_bootstrap` and `bison_bootstrap-3.8.2` ship a **Linux x86-64 / aarch64
ELF** as `bin/bison` inside an `-arm64` hpkg. It can never run. Worse,
`3.8.2_bootstrap` **sorts above** the genuine `3.8.2`, so haikuporter resolves
`cmd:bison` to the poisoned one even when the good package is present.

**Fix.** Quarantine the poisoned packages out of the pool (the good one being
present is not enough). Diagnose with `readelf -l <bin> | grep interpreter`: a
genuine Haiku binary has **no `INTERP` segment**. Any port whose build runs
`bison` fails until the bad packages are gone (`sys-devel/jam` exposed this).

---

## Class 15: `runConfigure` CFLAGS override without optimization flags

**Reserved in #309, encoded in #488 — 20 ports, the largest single unclassified class in
the 639-log backlog census.** Haiku's `runConfigure` wrapper refuses to run when a recipe
overrides `CFLAGS`/`CXXFLAGS` without an `-O` level, because autotools' own default `-g
-O2` is dropped the moment the variable is set. Rather than silently build an unoptimized
package, the wrapper aborts.

**Symptom:**
```
runConfigure: Must specify optimization flags when overriding CFLAGS.
	(autotools configure will not use the default ones in that case.)
```

**Note the spelling.** The guard fires for **`CXXFLAGS` too**, with the variable name
substituted. Two of the 20 ports (`farmhash`, `libnpupnp`) only ever log the `CXXFLAGS`
form, so a `CFLAGS`-only signature silently misses them — the classifier keys on
`C(?:XX)?FLAGS` and the selftest has a fixture for each spelling.

**This class is largely self-inflicted by the earlier fix waves.** The class-3/BSD
overlays that prepend `CFLAGS=-Wno-error` or `CFLAGS=-D_BSD_SOURCE` to `runConfigure`
regressed exactly here. Recipes that `export CFLAGS=...` are unaffected — the wrapper
guards `runConfigure` only.

**Fix.** Put `-O2` in the override: `CFLAGS="-O2 -Wno-error" runConfigure ...`. Before the
next bake, grep the overlays for `CFLAGS=.*runConfigure` lacking `-O`.

**Example ports:** aranym, bind_utils, calcurse, cronie, dfu_util, dmtx_utils,
dosfstools, erlang, es, expect, farmhash, gpart, lcdproc, libnpupnp, libtorrent, libxo,
minicom, mosh, pkcs11_helper, tnftp (plus axel and dovecot, fixed in #316).

**Ordering.** First in the ruleset, with the other refusals our own tooling emits before
any compiler runs (classes 30, 31, 34). A pre-build abort log still carries the chatter of
the `autoreconf`/`automake` run that *succeeded* (`+ Running automake: configure.ac:358:
installing './compile'`), one reword away from looking like a class-3 or class-10 failure —
so the guard sits ahead of the autotools classes. Be honest that this is a **guard**: no
cached log needs it, and the selftest pins it with a synthetic fixture for that reason.

---

## Class 16: `-fno-common` duplicate symbols at link time

**Reserved in #309, encoded in #488 — 13 ports.** Pre-C99 sources declare a global in a
header without `extern` (a *tentative definition*), every translation unit that includes
it emits its own, and `-fcommon` used to merge them. GCC 10 flipped the default to
`-fno-common`, so they now collide at link.

**Symptom (link step):**
```
ld: windows.o:/sources/nethack-3.6.2/src/windows.c:863: multiple definition of `WIN_STATUS';
    decl.o:/sources/nethack-3.6.2/src/decl.c:273: first defined here
collect2: error: ld returned 1 exit status
```

**Not an arm64 bug and not a Haiku bug.** It is a compiler-default change; the same 13
ports would fail identically on x86 with the same toolchain. Say so when filing — this
class is *not* evidence of a porting gap.

**Fix.** `-fcommon` in the recipe's `CFLAGS` clears it class-wide. Where the source is
short, the better fix is to patch the header's tentative definitions to `extern` and put
one real definition in a `.c` file.

**Example ports:** aaaa, butterfly, gish, global, gophernicus, jumpnbump, kona, libfpx,
nethack, rhapsody_irc, sdlscavenger, sharutils, wput (plus freegish and libmirage, fixed
in #316).

**Ordering.** Immediately **after** class 18, the other `ld` class, and **before** class 33
(`undefined reference to`). Among link failures the one that names *which* symbol and
*why* wins; and a link whose *inputs* are missing (`cannot find -lfoo`, class 18) has not
got as far as comparing symbols, so fix the input first. Measured: none of the 13 logs
also carries `cannot find -l` or `undefined reference`, so the order is a guard for future
logs rather than a live tie — the selftest pins it with a constructed fixture.

---

## Class 17: CMake `FetchContent` wants the network at configure time

**Reserved in #309, encoded in #488 — 3 ports.** The upstream `CMakeLists.txt` pulls a
build-time sub-dependency itself, at configure time, and the sandboxed chroot has no
egress. **Distinct from Class 12:** that is the *recipe's* own `SOURCE_URI`; this is a
fetch the build system performs on its own behalf, which no checksum bump can help.

**Symptom:**
```
Call Stack (most recent call first):
  …/cmd~cmake/data/cmake/Modules/FetchContent.cmake:1609 (__FetchContent_populateSubbuild)
  …/cmd~cmake/data/cmake/Modules/FetchContent.cmake:2384 (__FetchContent_Populate)
  src/CMakeLists.txt:11 (FetchContent_MakeAvailable)
-- Configuring incomplete, errors occurred!
```
`grcompiler`'s variant is the degenerate case — `URL keyword needs to be followed by at
least one URL` from `FetchContent_Declare` — the same routing: the recipe has to supply
the source.

**Fix.** Supply the sub-dependency as a real package (`BUILD_REQUIRES`) and point
`-DFETCHCONTENT_SOURCE_DIR_<name>` at its extracted tree, or vendor it into the recipe.
`auto_recoverable=False`: which sub-dependency, and where its tree lands, is per-port.

**Example ports:** betterspades, grcompiler, openexr3.2.

**Ordering.** After Class 1. When the *fetched* subproject then trips the pre-3.5 policy
removal, `-DCMAKE_POLICY_VERSION_MINIMUM=3.5` is the fix and Class 1 must win the tie.

---

## Class 18: Missing link-time library (`ld: cannot find -l<lib>`)

**Mined class (11 ports).**

**Symptom (link step):**
```
… /bin/ld: cannot find -lmidi: No such file or directory
… /bin/ld: cannot find -lscreensaver: No such file or directory
collect2: error: ld returned 1 exit status
```

**Root cause.** The recipe or upstream Makefile links a library whose **developer
symlink** (`lib<name>.so`, unversioned, under `/system/develop/lib`) is not in the
build chroot. Two sub-cases, distinguished by whether the library is a **Haiku
system** library or a **third-party** one:

- **Haiku's own libraries** — `libmidi`/`libmidi2` (MIDI kit), `libscreensaver`
  (screensaver kit), `libgame`, etc. Their runtime `.so` is in the base image, but the
  **unversioned devel symlink** ships in a *devel* package the recipe never declared.
  `-lGL` is the same shape (provided by a `libgl`/`mesa` devel package).
- **Third-party libraries** that genuinely are not in the arm64 pool — that is
  really [Class 20](#class-20-prerequisite-packagetool-not-published) (dep unpublished),
  not this class. Tell them apart by whether `find /system/develop/lib -name 'lib<x>.so'`
  exists on a booted image: present-but-unlinked ⇒ Class 18; absent ⇒ Class 20.

**Fix.** Declare the providing **`devel:` / `lib:` build requirement** so the devel
symlink is mounted into the chroot (e.g. the midi-kit devel package for `-lmidi`), or,
for a Haiku library whose devel symlink is simply missing from the pool, add the
symlink in the recipe’s `INSTALL()`/`BUILD()` before the link step. Do **not** “fix” it
by dropping the `-l` — that silently cuts the feature.

**Example ports:** allegro, billardgl, drumcircle, fbneo, internalmidi, lite_xl,
midikeyboard, rtmidi, symetrie, textsaver, wolle (wolle is also a
[Class 22](#class-22-removedrenamed-haiku-api-or-moved-header) narrowing case).

**PASS 2 sub-routing (measured — the fix differs by which library is missing).** The 10
link failures split cleanly by the `-l<name>` in the log:

- **`-lmidi`/`-lmidi2` (allegro, drumcircle, internalmidi, midikeyboard, rtmidi) and
  `-lscreensaver` (symetrie, wolle).** These are Haiku's own MIDI/screensaver kits. **The
  evidence says the runtime library itself is ABSENT from the lean image, not merely
  missing its devel symlink**: the sibling port `edgar` fails at *runtime* with
  `runtime_loader: Cannot open file libmidi.so (needed by libSDL2_mixer)`. If the `.so`
  is genuinely absent, a provisioner "create the devel symlink" overlay (the shape used
  for the #171 gnu-header fix) would point at a **nonexistent target** and still fail — so
  **no such overlay is shipped in PASS 2**. The correct fix must be decided on a booted
  builder: `find /system/lib /system/develop/lib -name 'libmidi*.so' -o -name
  'libscreensaver.so'` → **present-but-unlinked** ⇒ a devel-symlink overlay clears it;
  **absent** ⇒ the MIDI/screensaver kits are dropped by the image build profile (an
  image-composition fix in the bake, analogous to the minimum-build translator-library
  drop) or must be built+published (Class 20). Deferred to the hardware pass.
- **`-lGL` (fbneo, lite_xl) and `-lglut` (billardgl).** Third-party OpenGL/GLUT devel not
  in the arm64 pool ⇒ **[Class 20](#class-20-prerequisite-packagetool-not-published)**:
  build+publish the `mesa`/`libglvnd` and `glut` devel packages, then re-wave.
- **textsaver** clustered here by a different salient line (no `-l` captured in the tail);
  re-triage after the PASS 2 log-capture fix lands.

---

## Class 19: Build system does not recognise aarch64/arm64

**Mined class (8 ports).** Distinct from [Class 6](#class-6-configguess-cannot-name-the-arm64-host):
Class 6 is GNU `config.guess`/`config.sub`; **this** is the project’s *own* hand-rolled
architecture switch.

**Symptom (before or early in the build, from the project’s own logic):**
```
Makefile:40: *** "Platform '' not supported".  Stop.
Make.inc:448: *** "unknown word-size for arch: aarch64".  Stop.
[ERROR!] Cannot guess host type. You must specify one with the -host option.
Your platform is unsupported
```
(often preceded by the project echoing `UNAME_MACHINE = arm64`.)

**Root cause.** The project ships its own `uname -m`/`$(ARCH)` switch that enumerates
`i386`/`x86_64`/`ppc`/… and has **no `aarch64` (or `arm64`) case**, so an empty/unknown
arch variable aborts a `Makefile`, a `Make.inc`, or a bespoke `configure`. Haiku
reporting `arm64` (not `aarch64`) from `uname -m` compounds it. `-DLLVM_HOST_TRIPLE=`
and `runConfigure` do **not** help — the switch is inside the project, not autotools.

**Fix.** Patch the project’s arch/platform detection to add an `arm64`/`aarch64` branch
(map it to the closest existing 64-bit little-endian target, usually the `x86_64`
codegen path plus `-DHAVE_*` word-size defines the project keys off), gated to the
primary arch. For a bespoke `configure` that only accepts `--host`, pass
`--host=aarch64-unknown-haiku` via `runConfigure`.

**Example ports:** glew, glew2.1, imagetoicon, jamvm, julia, ocaml, tbb2018.5,
vncserver.

---

## Class 20: Prerequisite package/tool not published

**Mined class (~30 ports).** This is the **dependency-not-published** root cause
([build_state=built ≠ published](#build_statebuilt--published)) surfacing under
haikuporter’s *native* wording rather than the literal `UNRESOLVABLE` marker — which is
exactly why these evaded the `haiku-triage-failures` `has_unresolvable` filter and
landed in UNMATCHED. **They are NOT recipe/code defects.** The fix is to build **and
publish** the dependency, or provision the host tool — never a source edit.

**Three signatures, one root cause:**
```
Error: unable to resolve required packages for build for <port>
    Reason: build-requires "devel:libsdl3" of package "<port>" could not be resolved
Error: unable to resolve prerequired packages for build for <port>
    Reason: build-prerequires "cmd:dot" of package "<port>" could not be resolved
Package 'python3', required by 'virtual:world', not found     (pkg-config, no .pc)
configure: error: libgcrypt not found on system / libgcrypt is too old
```

**Root cause & fix by sub-signature:**

| Sub-signature | What is missing | Fix |
|---|---|---|
| `unable to resolve … "devel:X"` | a library dep not built+published in the arm64 pool | build & **publish** `X` to green, then re-wave the consumer |
| `unable to resolve … "cmd:Y"` | a build **tool** not in the pool (`cmd:dot`/graphviz, `cmd:makeinfo`) | build & publish the tool package (or, for a host-only fetch tool, [Class 24](#class-24-source-acquisition-tool-missing-on-the-builder-host)) |
| pkg-config `Package 'X' … not found` | dep present but no `.pc`, or dep truly absent | publish the dep’s devel package (ships the `.pc`); `python3.pc` ⇒ publish python devel |
| `libgcrypt not found` / dropped `libgcrypt-config` | configure macro removed upstream | **deferred-hard** — needs configure-macro porting (see deferred list; libotr/gsasl) |

**Example ports:** crawl, devilutionx, ecwolf, endless_sky, eternal_lands, exiv2
(`cmd:dot`), ffmpeg6, grafx2, gst_plugins_bad, hikounomizu, libjxl, lighttpd, lugaru,
minetest, ocp (`devel:libsdl3`), python3.13, qemu, radare2, spice, vice, warzone2100
(resolve-step); bezilla, libdvdnav, lsdvd, mailnews, poezio (pkg-config); gsasl,
libaacs, libbdplus, libsigrokdecode (configure).

---

## Class 21: Python setup.py needs setuptools / `pkg_resources`

**Mined class (4 ports).**

**Symptom (packaging step, after the source is staged):**
```
Traceback (most recent call last):
  File "…/setup.py", line 18, in <module>
    import pkg_resources
ModuleNotFoundError: No module named 'pkg_resources'
```

**Root cause — CORRECTED IN PASS 2 (measured against the real logs, do not trust the
original one-liner).** The obvious reading — "the recipe forgot to declare setuptools" —
is **wrong for our builder**. The upstream `html5lib`/`pbr` recipes *already* declare
`setuptools_python310` in `BUILD_REQUIRES` and `cmd:python3.10` in `BUILD_PREREQUIRES`,
and `haiku-nativebuild` even logs `attempt 1 installing: setuptools_python310`. The build
still dies in `setup.py` with `ModuleNotFoundError: No module named 'pkg_resources'`. The
real cause is a **python-version mismatch**: these recipes pin `PYTHON_VERSIONS=(3.10)`,
but the DeBeOS native builder ships **python3.14** (see `haiku-provision-native-builder`
section 1). `setuptools_python310` installs `pkg_resources` onto **3.10's**
vendor-packages path, which is not on the **3.14** interpreter's `sys.path` — so the
import fails. The two remaining "Class 21" ports are not even setuptools: **librnp**
needs `distutils` (removed from stdlib in 3.12, now a setuptools shim) and **libplacebo**
needs `jinja2` (a real codegen dependency), so the classifier regex was broadened in PASS
2 to `No module named '[^']+'`.

**Fix (per-recipe overlay + a Class-20 publish, verify on hardware — NOT a one-liner).**
Bump the recipe's `PYTHON_VERSIONS` to `3.14` (and the `setuptools_python314` /
`jinja2_python314` build-requires to match), which requires those `_python314` packages
to be **built and published** to the arm64 green pool first (a Class-20 dependency, not a
recipe edit). Whether modern setuptools still ships `pkg_resources` importably must be
confirmed on a builder — several ports' `setup.py` use the deprecated
`from pkg_resources import parse_version` and may additionally need a source patch. This
class therefore straddles per-recipe (version bump) **and** Class 20 (publish the
`_python314` deps) and is left for the hardware pass rather than shipped as a fabricated
overlay.

**Example ports:** html5lib, pbr (pkg_resources), librnp (distutils), libplacebo (jinja2).

---

## Class 22: Removed/renamed Haiku API or moved header

**Mined class (7 ports).** Real source porting (some genuinely
[deferred-hard](#ports-deferred-as-hard-not-this-playbooks-quick-win-classes)), grouped
because the root cause is one thing: **the port targets a Haiku/BeOS API that current
Haiku renamed, removed, or moved.**

**Two symptoms:**
```
… /interface/SplitLayoutBuilder.h:30: error: 'BSplitView' does not name a type; did you mean 'SplitView'?
src/ip.cpp:165: error: 'host' was not declared in this scope
   -- or a header that moved / needs an include path --
src/MapsData.h:12: fatal error: UrlRequest.h: No such file or directory
/boot/system/develop/headers/bsd/stdlib.h:9: fatal error: stdlib.h: No such file or directory  (#include_next)
```

**Root cause.** A removed/renamed symbol (`BSplitView` → `BSplitLayoutBuilder`
semantics changed), or a header that moved into a **private** subtree
(`<UrlRequest.h>` now under `headers/private/netservices`) or needs the standard-C
include path repaired (a `makefile_engine` app that clears the default `-I` so a
`bsd/stdlib.h` `#include_next <stdlib.h>` can’t find the next header).

**Fix.** Update the source to the current API (a `PATCH()` hunk), or add the missing
include path (`CPPFLAGS+=-I/system/develop/headers/private/netservices`, or restore the
default C include dir for a makefile_engine app). Where the API delta is large, mark it
**deferred-hard** rather than half-porting it.

**Example ports:** album (`BSplitView`), mda_vst, workspacenumber, zeromq (removed
symbol); ducksaver, maps, sdl_gfx (moved/missing header). Many of the truncated-tail
`makefile_engine` legacy BeOS apps (batchrename, bemines, bescreencapture, dockbert, …)
are very likely this class — their root error scrolled off the captured log tail.

---

## Class 23: Install writes to read-only /packages

**Mined class (3 ports).**

**Symptom (packaging/harvest step, after the build succeeded):**
```
/packages/pystring0_devel-1.1.3_git-3/.self
mkdir: cannot create directory '/packages/pystring0_devel-1.1.3_git-3': Read-only file system
```

**Root cause.** The `_devel` (or another split) subpackage harvest tries to `mkdir`
directly under the **read-only packagefs mount** `/packages` instead of the recipe’s
work/install dir. Several cases carry a **malformed subpackage identifier** — note the
stray trailing space in `libu2f_server_devel-1.1.0-6 ` — which throws the harvest off
its expected path. The binary is already built; only packaging fails.

**Fix (per-port — needs a look at the recipe).** Correct the subpackage identifier
(strip stray whitespace in `PROVIDES`/version), and ensure the split/`INSTALL()` writes
under `$developInstallDir`/`$prefix`, not an absolute `/packages/...` path. Verify by
re-running the harvest, not just the compile.

**Example ports:** libu2f_server, pystring0, wrapt.

---

## Class 24: Source-acquisition tool missing on the builder host

**Mined class (4 ports).** The HOST-side analogue of
[Class 2](#class-2-undeclared-build-tool-in-the-haikuporter-chroot) (which is the
*chroot* nuance): the tool is needed to **fetch/unpack the source**, which runs on the
builder host *before* the chroot exists, so a `cmd:` prerequisite cannot help.

**Symptom (during download/unpack, before any compile):**
```
Downloading: hg+https://bitbucket.org/…
Error: 'hg' is not available, please install it
   -- or --
Downloading: https://aminet.net/dev/asm/ira.lha …
Error: 'lha' is not available, please install it
```

**Root cause.** The recipe’s `SOURCE_URI` uses a VCS or archive format (`hg+`, `svn+`,
`bzr+`, `.lha`) whose client (`hg`, `svn`, `bzr`, `lha`) is not installed on the
builder host.

**Fix.** Add the tool to the host install list in
`graviton/scripts/haiku-provision-native-builder` (exactly as `dos2unix` was added for
the Class 2 host case), **not** as a recipe `cmd:` prereq. Prefer, where possible,
moving the recipe to a static archive download with a checksum (the wave tooling already
warns `UNSAFE SOURCES … SHOULD NOT BE USED`).

**Example ports:** cube2tesseract, ira (`lha`), previous, xemacs (`hg`).

---

## Class 25: Wave-driver round cap — not a port defect

**Split out of Class 20 in #486 (22 ports).** Not a timeout and not a flake —
arithmetic. `haiku-nativebuild` builds a port in rounds: run `haikuporter`, install
whatever requirements it reports as unresolved, run it again. haikuporter aborts at its
**first** unresolved requirement, so each round clears one requirement, and
`MAX_ATTEMPTS` — then 10 — was therefore a ceiling on **dependency count**. A port with
eleven unresolved build-requires could never build, however healthy the pool was.

**Symptom (the last line the driver prints):**
```
ffmpeg6: attempt 10 installing: devel:libvorbis
ffmpeg6: gave up after 10 attempts
```
Note that each `attempt N installing:` line names a *different* requirement: the run was
still making progress when it ran out of rounds. A run that had genuinely stalled would
have stopped earlier, at the driver's no-progress check ([Class
26](#class-26-dependency-present-but-unresolved--not-absent)).

**Why it was invisible.** A capped run ends inside haikuporter's dependency resolution,
so its log also carries Class 20's `build-requires "X" … could not be resolved`. With no
signature of its own, all 22 capped ports were filed as "prerequisite not published" —
measured: the 22 `gave up after 10 attempts` logs were *exactly* the 22 Class-20 items
matched via that regex (intersection 22, symmetric difference 0), and `ffmpeg6` is one of
them and gates 13 further ports.

**Fix.** Already landed: `MAX_ATTEMPTS` now defaults to 60, and the give-up message
states that the cap — not a stall — ended the build. Genuine non-progress is detected
exactly and cheaply by the driver's own `prev_miss` comparison, so the round cap only
has to bound pathological oscillation. **For an affected port there is nothing to fix:
re-wave it.** `graviton/scripts/haiku-triage-failures-selftest` locks the signature's
position ahead of Class 20.

**Example ports:** crawl, devilutionx, ecwolf, endless_sky, eternal_lands, exiv2,
ffmpeg6, grafx2, gst_plugins_bad, hikounomizu, libjxl, librnp, lighttpd, lugaru,
minetest, ocp, python3.13, qemu, radare2, spice, vice, warzone2100.

---

## Class 26: Dependency present but unresolved — not absent

**Split out of Class 20 in #485.** This class exists because the message it replaces was
a **guess**. The driver's `install_dep` used to be
`feed | pkgman install "$1" >/dev/null 2>&1` — stdout, stderr and exit status all
discarded — and the loop then printed `UNRESOLVABLE (not in repo, build it first)`
whenever the unresolved set stopped shrinking. That is the one thing the loop had
observed (*our installs made no difference*) reported as something it had never measured
(*the repository does not have it*). Measured cost: **149 of the 350 ports** filed under
that message name a dependency that is in the live pool.

`install_dep` now keeps pkgman's combined output and exit status, and the failure path
prints a per-requirement verdict with pkgman quoted verbatim. Five verdicts, four of
which are Class 26 and one of which is Class 20:

| Verdict | What was measured | What to do |
|---|---|---|
| `ALREADY_PRESENT` | pkgman exited 0 saying the package is already installed, yet haikuporter still cannot resolve it | a resolution/sequencing problem — see the intra-wave note below |
| `CONSTRAINT_UNSATISFIED` | the versioned requirement matched nothing, but the **bare name** installed — so the package is there and the *relation* is unsatisfiable | publish a newer version, or relax the recipe's constraint |
| `NO_MATCH_BUT_CANDIDATES_EXIST` | pkgman found no match, but a case-insensitive search of every repository lists candidates | a name-form / case / multi-provider ambiguity, **not** an absence |
| `PKGMAN_ERROR` | pkgman failed for its own stated reason (solver problem, transitive absence, vendor prompt) | act on pkgman's text, which is quoted in the log |
| `ABSENT_CONFIRMED` | pkgman found no match **and** the case-insensitive search found no candidate either | [Class 20](#class-20-prerequisite-packagetool-not-published) — build and publish it. This is the only case in which the old wording was earned |

**Symptom:**
```
sdl_mixer: NO PROGRESS at attempt 2 -- installing the missing set left it unchanged.
  requirement: devel:libmikmod
    pkgman verdict: ALREADY_PRESENT (pkgman exit 0)
    pkgman said, verbatim:
      libmikmod-3.3.11-2 from repository DeBeOS-green is already installed.
sdl_mixer: DEP_NO_PROGRESS [ALREADY_PRESENT] -- …
```

**Two hazards this class exists to keep straight.**

* **Multi-provider names.** `devel:liblua` has eight providers in the pool and
  `devel:libicui18n` eight `icu*_devel`; 45 backlog ports are blocked on tokens like
  these. Several providers is an *ambiguity*, and reporting it as an absence is a
  category error. The candidate probe is deliberately one-directional for this reason:
  `pkgman search` matches case-insensitively across name, summary and provides, so it
  can **refute** absence but never confirm presence, and it says so.
* **Case.** Pool provides are lowercase; recipes write mixed case (`devel:libSDL2_2.0`,
  `devel:libX11`), and a case-sensitive comparison of the two is what made 90 ports look
  absent when only 7 were. `pkgman install` matches provides **case-sensitively** and
  the probe searches **case-insensitively** — that asymmetry is the measurement. Nothing
  in the driver folds case itself. (Measured on this backlog: 0 of the 430 requirement
  tokens haikuporter actually emitted contain an uppercase letter, so for these logs
  case is a hazard on the recipe side, not in the tokens.)

**A wave cannot consume what it just built.** `harvest()` pushes freshly built hpkgs to
an S3 staging prefix, not to the repo; the index is rebuilt only by the separate
`haiku-repo-publish*` step; and `install_dep` resolves from the configured repositories.
So every intra-wave dependency edge fails by construction — libmikmod built 14:20 and
`sdl_mixer` was attempted at 14:58 and reported unresolvable; graphviz 14:20 → `vala`
15:05; popt 14:37 → `distcc` 15:06, a run that lasted 5 seconds, i.e. no network
transaction happened at all. The driver comment that claimed intra-wave deps "are
resolved from the local packages/ dir" was false, and the false comment is how the
misdiagnosis survived. Either order waves so dependencies publish before their
consumers, or publish incrementally (still to be designed — #485).

**A note on counting.** haikuporter reports only its **first** unresolved requirement,
so clearing one layer can expose another and every unblock estimate here is a **lower
bound**.

---

## Class 27: C++11 narrowing conversion is an error

**#488, 3 ports.** C++11 made a narrowing conversion inside a braced initialiser
ill-formed, so `{ -1 }` into a `char` member — legal and idiomatic in C++03 — is now a hard
error.

**Symptom:**
```
Source/stTrackerEntry.cpp:20:18: error: narrowing conversion of '-1' from 'int' to 'char' [-Wnarrowing]
```

**The `error:` prefix is load-bearing.** `-Wnarrowing` is emitted as a **warning** far more
often than as an error, and a signature that accepts the warning form files a log by a line
that did not fail the build. Measured: two ports (`qemacs`, `colors`) show only warnings —
and in `colors`' case in a *different* translation unit from the object that actually
failed. They are deliberately left UNMATCHED, because their real diagnostic is off the end
of the truncated capture window (see
[the no-diagnostic bucket](#the-105-unmatched-logs-that-no-regex-can-classify)). The
issue's proposed regex claimed all five; the honest count is three.

**Fix.** Cast at the initialiser. As a class-wide unblock, `-Wno-narrowing` or
`-fpermissive` in `CXXFLAGS`. Arch-independent: a C++11 conformance tightening, not an
arm64 port bug.

**Example ports:** nxengine, sawteeth, sum_it.

**Ordering.** Before Class 22. `error: narrowing conversion of … [-Wnarrowing]` is strictly
more specific than Class 22's `does not name a type`, and it carries a template fix where
Class 22 means per-port source porting.

---

## Class 28: configure's compile probe failed — cause is in config.log

**#488, 3 ports.** Two wordings, one routing:

```
configure: error: C compiler cannot create executables
checking if arpa/nameser_compat.h is needed... configure: error: could not compile test program either way
```

The first means the chroot toolchain, or the default link line configure uses, cannot
produce a binary at all (`johntheripper`, `sciteco_curses`). The second is a feature probe
that fails **with and without** the header it is testing (`pkgconfig`, via its bundled
glib). In both cases configure printed a **verdict, not a cause**.

**Fix.** The cause is in `config.log` inside the chroot haikuporter keeps for inspection
(`work-*/`). `auto_recoverable=False` on purpose: the action is "go read config.log", which
no re-wave performs. This is an **environment** class, not a recipe template.

**Example ports:** johntheripper, pkgconfig, sciteco_curses.

**Ordering.** **After Class 2.** The commonest way for a C compiler to stop creating
executables is that the compiler or linker is not in the chroot at all — and *that* log
also carries `gcc: command not found`, which names the cause and has a template fix. Class
2 must win the tie. Measured: none of the three logs here matches Class 2, so the order
costs this class nothing; the selftest asserts the tie with a synthetic fixture.

---

## Class 29: The autotools re-run itself breaks

**#488, 2 ports.** The recipe's own `autoreconf` aborts, usually because the project
invokes a macro twice under a newer autoconf/automake than it was written for.

**Symptom:**
```
configure.ac:11: error: AM_INIT_AUTOMAKE expanded multiple times
autom4te: error: m4 failed with exit status: 1
aclocal: error: …/autom4te failed with exit status: 1
autoreconf: error: aclocal failed with exit status: 1
```
`fswatch`'s variant is `AC_CONFIG_MACRO_DIR can only be used once`.

**Fix.** Patch the duplicated macro invocation out of `configure.ac`, or pin the recipe to
the autotools version the source expects. Not arm64-specific.

**Example ports:** fswatch, irrxml.

**Ordering — the most important negative in the ruleset.** **After Class 10.** An
`autoreconf` that aborts *because an aux file is missing* prints both its own
`automake failed with exit status: 1` **and** Class 10's `required file '...' not found`.
`libmcrypt` is exactly that log: Class 10 names the cause, this class names only the
messenger, and putting Class 29 first would re-file `libmcrypt` under a fix (patch the
macro) that does not apply to it. Measured: 3 logs match this signature, 1 of them
(`libmcrypt`) is correctly kept by Class 10.

---

## Class 30: Recipe names a patch file that is not staged

**#488, 2 ports. An OPERATOR bug, not a port bug** — which is exactly why it gets a class
of its own rather than being folded anywhere: it routes to whoever stages the overlay.

**Symptom (haikuporter aborts before the build):**
```
Error: patch file "/boot/home/haikuports/haiku-games/criticalmass/patches/criticalmass-2.3.patchet" not found.
```
Note the filenames: `criticalmass` names `…patchet` (a typo for `.patchset`) and `veesem`
names a `.recipe`. Either the `PATCHES=` entry is wrong or the patchset never got copied
into the overlay.

**Fix.** Stage the missing file, or fix the `PATCHES=` filename. Check the overlay-sync
step before re-waving. `auto_recoverable=False`: there is no template — the missing file
has to be found.

**Example ports:** criticalmass, veesem.

**Ordering.** First block, with the other pre-build refusals our own tooling emits.

---

## Class 31: Port has no recipe in the tree

**#488, 1 port. Also an operator / wave-list issue.** haikuporter aborts at lookup: the
wave asked for a port that has no recipe in the overlay or the upstream tree.

**Symptom:**
```
Error: fpc_bootstrap not found in repository
```

**Fix.** Write the recipe, or drop the name from the wave list. It is worth its own class
(for one port) purely because it routes to the operator rather than to a recipe — filing it
as a build failure sends someone looking for a compiler error that does not exist.

**Example ports:** fpc_bootstrap.

---

## Class 32: Linux-only CPU-affinity / cpuset API

**#488, 2 ports.** glibc's `sched_setaffinity` helper macros (`CPU_ALLOC`, `CPU_ISSET_S`,
`CPU_*_S`) have no Haiku equivalent.

**Symptom, two ways:**
```
./include/cpuset.h:80:21: note: in expansion of macro 'CPU_ISSET_S'   # util_linux, at compile time
threads.c:(.text+0x70): undefined reference to `CPUSET_ZERO'          # cpuid, at LINK time
```
`cpuid`'s shape is worth dwelling on: its own patchset already tried a shim
(`#define CPU_ZERO CPUSET_ZERO`) against a name Haiku does not export either, so the
affinity gap surfaces only at link, wearing Class 33's wording.

**Fix.** Real porting work: give the source an affinity-free path under `__HAIKU__`, or a
*correct* shim. Haiku exports neither `CPU_*_S` nor `CPUSET_ZERO`. Not a template, and not
recoverable by a re-wave.

**Example ports:** cpuid, util_linux.

**Ordering.** **Before Class 33.** An understood, named porting gap beats an anonymous
missing symbol. The selftest's mutation arm proves it: disarm Class 32 and `cpuid` lands in
Class 33, which is the misfiling the order exists to prevent.

---

## Class 33: `undefined reference` to a symbol Haiku does not provide

**#488, 1 port.** A POSIX-adjacent symbol the source assumes exists — `kbuild` wants
`WCOREDUMP`.

**Symptom:**
```
src/kash/jobs.c:424:(.text+0x9f8): undefined reference to `WCOREDUMP'
collect2: error: ld returned 1 exit status
```

**Fix.** Implement or shim the missing symbol under `__HAIKU__`, or patch the source to a
supported equivalent. Check first that it is not really a missing `-l` (Class 18) or a
Linux-only API with a name (Class 32).

**Example ports:** kbuild.

**Ordering — the most generic link signature in the ruleset, so it is pinned from both
sides.** It sits **after** every class that names a reason (18 missing `-l`, 16 duplicate
symbol, 32 Linux-only affinity, 7 LTO), so `undefined reference` can only claim a log that
no more specific class explains; and **before** classes 25/26/20, so a genuine link failure
is never re-filed as a dependency-resolution problem — the mistake #486 found one class up.

---

## Class 34: meson invoked without `--buildtype`

**#488, 1 port.** haikuporter's meson analogue of Class 8's cmake guard: it refuses to run
meson with no build type, because the resulting package would be unoptimized and carry no
debug-info split.

**Symptom:**
```
error: invoking meson without --buildtype argument
note: you probably want --buildtype=release or --buildtype=debugoptimized
```

**Fix.** Pass `--buildtype=release` (or `debugoptimized`) in the recipe's meson invocation.

**Why not just fold it into Class 8?** Same shape, different build system and different
flag. Filing it under a class named "missing `CMAKE_BUILD_TYPE`" would send the reader to
the wrong recipe line. Contrast Class 21, where #488 *did* fold in the
`Cannot find Python N development headers` shape, because there the route is identical —
add the missing python build requirement.

**Example ports:** vmaf.

---

## Class 35: invalid conversion (-fpermissive)

**#505, 5 ports.** Class 27's sibling: the other C++ conformance tightening gcc reports
with `[-fpermissive]`. Pre-standard C++ allowed an implicit conversion the current standard
does not, and gcc reports it as an error while naming the flag that restores the old
behaviour. Arch-independent — this class would look identical on x86.

**Symptom** (qemacs, transcribed from an arm64 compile — note the *first* error, which the
one-line excerpt in the earlier version of this section hid):
```
qe.h:100:36: error: 'void*' is not a pointer-to-object type
  100 | #define qe_free(pp)    do { typeof(**(pp)) **__ = (pp); (free)(*__); *__ = NULL; } while (0)
haiku.cpp:332:5: note: in expansion of macro 'qe_free'
  332 |     qe_free(&s->priv_data);
haiku.cpp:332:13: error: invalid conversion from 'void**' to 'int**' [-fpermissive]
```

**Fix. Fix the conversion at the call site, and read every site individually. There is
no class-wide `CXXFLAGS` unblock** — this section used to prescribe one, and triaging the
held ports (#592) found it does not exist. `auto_recoverable` is therefore **False** for
this class, for the same reason as Class 12: recoverable in principle, per-port judgement
in practice.

### The measured triage (#592), confirmed on native arm64

All five ports have now been built with `haikuporter` **natively on a Graviton
`c7g.8xlarge` arm64 Haiku builder**, which is what #592 asked for; the earlier
cross-compile sweep is superseded wherever the two disagree, and they disagree in three
places (see "What the native build changed", below).

**Headline 1 — the precision fear is not realised.** Across every one of the five full
native build logs, grepped for `loses precision` and for `[-fpermissive]`: **zero
`loses precision`, in any port, at any point.** No class-35 site in this set is a 64→32
pointer truncation.

**Headline 2 — but one of the five sites is a real bug the flag would compile.** This is
the more important half, and it is exactly what #592 was opened to catch. `bebuilder`'s
`Kernel/FileWriter.cpp:43` reads

```cpp
FNbBytesWrite += TheBFileWriter->Write('\0',1);     // BFile::Write(const void*, size_t)
```

The character is being passed as the **buffer pointer**. `'\0'` is an integer constant
expression of value 0, so `-fpermissive` converts it to a null pointer and happily
compiles `Write(NULL, 1)` — a one-byte read from address 0. The NUL terminator every
caller of `WriteData()` expects is never written, and `BFile::Write`'s negative
`B_BAD_ADDRESS` is accumulated into the class's own byte counter. The fix is `Write("", 1)`
(a `const char[1]` whose single byte *is* the NUL).

So: *"the diagnostic family is benign on arm64"* and *"this site is benign"* are different
claims, and only the first one is true of class 35. **Never apply the flag to a site you
have not read.**

| Port | class-35 site | Diagnostic | Precision risk | Verdict | Native result |
|---|---|---|---|---|---|
| `bebuilder-0.5.2~git` | `Kernel/FileWriter.cpp:43` `Write('\0',1)` | `invalid conversion from 'char' to 'const void*'` | **none, but the site is a REAL BUG** — the char is the *buffer pointer*, so the flag compiles `Write(NULL,1)`: no terminator written, and `B_BAD_ADDRESS` summed into the byte counter | **(c) real defect.** Fix at the source: `Write("", 1)`. The flag must not be used. | **RC=0**, `bebuilder-0.5.2~git-3-arm64.hpkg` |
| `ftgl-2.1.5` | `src/FTVectoriser.cpp:169` `char* tagList = &outline.tags[startIndex];` | `invalid conversion from 'unsigned char*' to 'char*'` | none — signedness-only reinterpret of a byte pointer, same width everywhere | **(b) benign diagnostic.** `FT_Outline.tags` is `unsigned char*`; `FTContour`'s ctor takes `char*`, so cast at the one call site. | **RC=0**, `ftgl-2.1.5-3-arm64.hpkg` + `_devel` |
| `gri-2.12.23` | `src/query.cc:59` `def_word[0] = '\0';` | `invalid conversion from 'char' to 'char*'` | none — a null-pointer-constant conversion, value-preserving and identical on ILP32 and LP64 | **(b) benign diagnostic.** One-line source fix (`= NULL`) beats the flag. | compile+link **clean** (72 objects, `src/gri` linked); blocked later in `doc/` on `cmd:tex` |
| `qemacs-0.4.1~pre20170225` | `haiku.cpp:332` `qe_free(&s->priv_data);` | `invalid conversion from 'void**' to 'int**'`, **cascading from** `qe.h:100:36: error: 'void*' is not a pointer-to-object type` | none (both 64-bit pointers) | **(b) benign diagnostic**, and `-fpermissive` does not fix it. Needs a source fix. | **RC=0**, `qemacs-0.4.1~pre20170225-6-arm64.hpkg` |
| `rssavers-0.2` | `src/util/arguments.cpp:63,65,98,130` (decl `include/util/arguments.h:39`) | `invalid conversion from 'std::ios_base& (*)(std::ios_base&)' to 'std::ios& (*)(std::ios&)'` | none — function pointers, same width on every arch | **(b) benign type, but UB if forced through** (`std::ios` derives from `std::ios_base`, so the signatures disagree on the argument's base adjustment). One-line header retype. | **RC=0**, `rssavers-0.2-3-arm64.hpkg` |

### What the native build changed

Three of the cross-compile triage's conclusions did not survive contact with a real
builder. All three failed in the same direction — **the sweep compiled against the wrong
headers, or compiled files the real build never compiles** — which is the general lesson.

1. **`ftgl` is a class-35 port after all.** The sweep reported "no class-35 site, 30/30
   TUs strict-clean"; the native build reports
   `FTVectoriser.cpp:169:25: error: invalid conversion from 'unsigned char*' to 'char*'
   [-fpermissive]`. The sweep used the in-tree headers, where `FT_Outline.tags` differs
   from the real `freetype-2.14.3` the builder installs (`ftimage.h:357`,
   `unsigned char* tags`). Same bug the `tk` recipe already fixes in AndroWish's AGG.
2. **`rssavers`' "36 unrelated errors in `Microcosm/extensions.cpp`" do not exist.** They
   were the reason the recipe "stayed held". `extensions.cpp` is **not in the Haiku build
   at all** — `src/Microcosm/Makefile` compiles `Microcosm.o MirrorBox.o rsCamera.o
   Gizmo.o Texture1D.o` and nothing else. With the one-line header retype and real
   mesa + glu installed, rssavers goes straight to RC=0.
3. **`rsHaikuScreenSaver.cpp` compiles fine**, closing the sweep's other admitted gap
   ("never compiled — needs mesa's `GLView.h`, absent from this tree"). Natively it
   produces one `-Wwrite-strings` warning and no errors.

### Two further arm64 defects found while doing this

Neither is class 35; both were only visible on a native build, and both are filed
(**#701**, **#702**).

- **tecmake misdetects word size and byte order on Haiku arm64.** `tecmake.mak` derives
  `TEC_SYSARCH` from `uname -p`, which on Haiku returns the literal string **`other`**.
  That matches neither its little-endian cases (`x86*`, `arm`) nor its 64-bit cases
  (`x64`, `ia64`, `BUILD_64`), so it falls through to its defaults and compiles arm64
  with **`-DTEC_BIGENDIAN -DTEC_32`** — wrong on both counts for little-endian LP64.
  FTGL's own sources never read these macros, so FTGL is not miscompiled, but tecmake
  does (they select its `be32`/`le64` Lua-object subdirectory and `_be32`/`_le64`
  suffixes) and any tecmake port that consults them is wrong on Graviton. The `ftgl`
  recipe now passes `TEC_WORDSIZE=TEC_64 TEC_BYTEORDER=TEC_LITTLEENDIAN` on the `make`
  command line — which, unlike the `CXXFLAGS` case below, **does** override a makefile
  `=` and propagates to the recursive sub-make. Filed as **#701**; the class fix belongs
  in tecmake's own architecture detection (prefer `uname -m`, which says `arm64`).
- **`gri` needs a real TeX and the recipe never said so.** `doc/Makefile:893` has
  `all-local: refcard.ps cmdrefcard.ps`, built from `refcard.tex`/`cmdrefcard.tex` by
  `$(TEX)` + `dvips` (`:850-856`). Neither `.ps` ships in the tarball, and
  `install-data-local` installs both, so they cannot be skipped without cutting
  installed documentation. The recipe now declares `cmd:tex` + `cmd:dvips`, so
  haikuporter fails fast naming the real dependency instead of dying after a fully
  successful compile at `../missing: line 46: tex: command not found`. Nothing in the
  DeBeOS pool provides `cmd:tex` for arm64 yet — filed as **#702**, and that is the sole
  thing between `gri` and RC=0.

**Why the `CXXFLAGS` unblock is a fiction, port by port** — this is the part worth reading
before writing any `-fpermissive` recipe (and it answers #592's third "done when"):

- **`ftgl`** builds with **tecmake**, whose `tecmake.mak` does
  `CXXFLAGS = $(CPPFLAGS) $(STDFLAGS) $(INCLUDES) $(STDINCS) $(PKGINCS) $(EXTRAINCS)
  $(DEFINES) $(STDDEFS)` — a plain `=`, so a makefile assignment that **overrides the
  environment**. `export CXXFLAGS=-fpermissive` is a no-op; `make CXXFLAGS=…` does reach
  the compiler and **wipes every include path and define with it**. tecmake's C++ user-flag
  slot is `CPPFLAGS` (and `FLAGS` for C).
- **`qemacs`** compiles its only C++ TU with `g++ $(DEFINES) $(CFLAGS)` (`Makefile:343`);
  `CXXFLAGS` appears nowhere in the build. And the flag would not help if it arrived: the
  **primary** error is `'void*' is not a pointer-to-object type` from `qe_free`'s
  `typeof(**(pp))`, which is not a `-fpermissive`-family diagnostic. Measured: strict = 2
  errors, `-fpermissive` = **1 error remains**.
- **`rssavers`** hardcodes `COMPILE = gcc $(INCLUDE) -O3` / `CFLAGS = -O3 … $(INCLUDE)`
  with plain `=` in every subdir `Makefile` and never mentions `CXXFLAGS`.
- **`bebuilder`** builds through `makefile_engine`, whose `MakefileEngine` composes the
  compiler line from `CFLAGS`/`OPTIMIZER`/`DEBUGGER` and the recipe's own `make` arguments;
  the port's `V0.5.2BeBuilder/makefile` sets `COMPILER_FLAGS`/`OPTIMIZE` and never reads
  `CXXFLAGS`. Irrelevant anyway — see below, this is the port where the flag is actively
  dangerous.
- **`gri`** is the only port the flag reaches. It carries a second, independent arm64
  hazard: its bundled `config.guess` is `timestamp='2009-12-30'` and contains **no
  `aarch64` or `arm64` case at all**, so `./configure` dies with
  `configure: error: cannot guess build type; you must specify one`. Confirmed on the
  native builder, exactly as predicted: `runConfigure` supplies
  `--host=aarch64-unknown-haiku` but **not** `--build`, and autoconf derives `build` from
  `config.guess` regardless. The in-tree recipe applies the house Class 6 fix (replace
  `config.guess` on arm64); the bundled `config.sub` (2010-01-22) does accept
  `aarch64-unknown-haiku`, which is why replacing only `config.guess` is enough.

**The per-port source fixes, all verified natively.** Each was applied in the in-tree
recipe and built by `haikuporter` on the arm64 builder **with no `-fpermissive` at all**:

- `bebuilder`: `Kernel/FileWriter.cpp:43` → `Write("", 1)` (the real bug). Plus an
  independent fix for `Kernel/Object.cpp:30` / `Object.h`, where
  `TObject::ShowDebug(ostrstream)` took a non-copyable stream **by value** and so was
  never callable; retyped to a reference and the body made to print `str()`. Native
  **RC=0**.
- `ftgl`: `src/FTVectoriser.cpp:169` → `(char*)&outline.tags[startIndex]`, plus the
  tecmake word-size/byte-order overrides and a glob for tecmake's versioned
  `lib/Haiku*/` output directory (the recipe hardcoded `lib/Haiku11`). Native **RC=0**.
- `gri`: `src/query.cc:59` → `def_word[0] = NULL;` (`def_word` is `char *[]`, so `'\0'` was
  a stray). Native compile+link: 0 errors, 0 warnings, 72 objects, `src/gri` links to a
  10 MB arm64 ELF — then `doc/` stops on the missing `tex`.
- `qemacs`: `haiku.cpp:332` → `(free)(s->priv_data); s->priv_data = NULL;` — the macro
  expanded by hand, with `free` parenthesised because `qe.h` does
  `#define free do_not_use_free`. Plus `haiku.cpp:230` → `(void *)(addr_t)find_thread(NULL)`.
  Native **RC=0**; only 6 `[-Wnarrowing]` warnings remain (`haiku.cpp:643/752`,
  independently confirming Class 27's qemacs note).
- `rssavers`: `include/util/arguments.h:39` → `std::ios_base& (*f)(std::ios_base&))` —
  which is the actual type of `std::hex`/`std::dec`/`std::oct`. Native **RC=0**.

**What is landed, and what is still held.** All five recipes are in
`graviton/haikuports-patches/recipes/` — `bebuilder-0.5.2~git.recipe`,
`ftgl-2.1.5.recipe`, `gri-2.12.23.recipe`, `qemacs-0.4.1~pre20170225.recipe`,
`rssavers-0.2.recipe` (gri also carries the Class 6 `config.guess` replacement); see that
directory's README for each one's verification status. Four of the five reach native
**RC=0** with `.hpkg` artifacts and are listed in `landed-fixes.json` coverage.
**Only `gri` stays held**, and on a dependency, not on class 35: its compile and link are
completely clean, and the sole blocker is that nothing in the DeBeOS pool provides
`cmd:tex`/`cmd:dvips` for arm64 yet. It is deliberately **not** in coverage (the #560
lesson: coverage means a native RC=0, not a plausible recipe).

**Verification honesty.** Every claim in this section above the "two things this class does
not claim" is from a native `haikuporter` run on a Graviton **c7g.8xlarge** against the
DeBeOS package pool, with the full build log retained and grepped. The earlier
cross-compile sweep (`-fsyntax-only`/`-c` with the Haiku arm64 cross compiler, plus one
aarch64 **Linux** build of `gri`) is kept only where the two agree; where they disagree the
native run wins, and the three places they disagreed are listed under "What the native
build changed" above. That sweep also claimed two gaps —
`rsHaikuScreenSaver.cpp` "never compiled" and `Microcosm/extensions.cpp` "36 errors
unrelated to class 35" — and **both were artefacts of the sweep**: the first compiles fine
against real mesa, and the second file is not in the build.

**Two things this class deliberately does NOT claim, and they are the interesting part.**

1. **`loses precision [-fpermissive]` is excluded.** #505 grouped it in here as "the same
   shape". It is not. `muscle` emits 256 of them and every one reads
   `cast from 'const muscle::Socket*' to 'uintptr' {aka 'unsigned int'} loses precision` —
   a 32-bit `uintptr` typedef, i.e. a real LP64 bug. `-fpermissive` would **compile it and
   silently truncate every pointer.** An `auto_recoverable=True` class whose template
   corrupts the package is worse than no class, so `muscle` stays per-port work.
2. **A bare `[-fpermissive]` signature is wrong.** `deeperpeople` matches it 14 times and
   every match is a g++ **command line that already passes the flag** — the signature would
   prescribe the fix that is already applied. `nogravity` (Class 22) matches it too, with a
   third diagnostic ("expression list treated as compound expression in initializer").

**Example ports:** bebuilder, ftgl, gri, qemacs, rssavers — all five triaged above, each
built natively on arm64 (#592). `bebuilder`, previously the one port whose diagnostic had
only been read and never reproduced, turned out to hold the only real defect in the set.

---

## Class 36: x86 object linked into an arm64 binary

**#505, 3 ports.** Class 5's **link-time twin**. Class 5 is the arm64 *compiler* rejecting
an x86 flag or an x86 intrinsic header; this is the arm64 *linker* rejecting a whole x86
object — a prebuilt `.o` shipped in the tarball, or a `.S` that was assembled for i386.
`EM: 3` is `EM_386`.

**Symptom:**
```
ld: source/mmx_gcc.o: relocations in generic ELF (EM: 3)
ld: source/mmx_gcc.o: error adding symbols: file in wrong format
collect2: error: ld returned 1 exit status
```

**Fix.** Drop the x86 assembly / MMX / prebuilt-object path on arm64 — gate it on
`$effectiveTargetArchitecture` and build the portable C fallback. Never "fix" it by
removing the `-l` or the feature (the non-cut rule).

**Ordering.** Inside the `ld` cluster, after Class 18 (missing input) and Class 16
(duplicate symbol) and **before Class 33** (the generic `undefined reference`): among link
failures, the class that names *which input is unusable and why* wins. A wrong-format object
also leaves every symbol in it undefined, so Class 33 would otherwise re-file a fully
understood failure as an anonymous missing symbol.

**Example ports:** becasso, fasm, sdljoytest.

---

## Class 37: The source's own arch / word-size / endianness #error

**#505, 5 ports.** The **preprocess-time sibling of Class 19**. Class 19 is a configure
script or Makefile refusing the host; this is the source's own `#include` chain refusing it,
with an `#error` that says which macro it wanted.

**Symptom:**
```
prcpucfg.h:161:2: error: #error "Unknown CPU architecture"
accanna.h:235:10: error: #error You need to add SIZEOF_VOID_P
config.h:196:2:  error: #error "Undefined or invalid BYTE_ORDER"
os.hpp:258:6:    error: #error "Neither LITTLE_ENDIAN nor BIG_ENDIAN are defined."
chm_lib.c:179:2: error: #error "Please define the sized types for your platform"
```

**Fix.** Teach the source's own preprocessor switch about aarch64: define the word size,
endianness or CPU macro it is looking for. Per-port source work, `auto=False`.

**The signature is NOT a bare `error: #error`, and that narrowing corrects a misfiling.**
The message has to be *about the target*. Measured, that requirement moves `chmlib` **out of
Class 12**, which is a correction rather than a steal: `chmlib`'s window carries
`Warning: Unable to fetch source from http://www.jedrea.com/...`, which Class 12 matches —
but the next lines show the fetch **succeeding** from the DeBeOS source cache
(`Validating checksum of chmlib-0.40.tar.gz`) and the build then failing at the `#error`.
Class 12 was filing it by a warning it had recovered from. *A signature that matches a line
which did not fail the build is the same defect #505 found in the detector, one layer up.*

**Example ports:** canna, chmlib, nspr, redis, unrar.

---

## Class 38: haikuporter Invalid Argument on a source path

**#505, 3 ports (4 counting `tk`).** Not a port defect and not arm64-specific:
**haikuporter's own** extract/copy step fails with a negative Haiku status. `-2147483643` is
`B_BAD_VALUE`. Routes to the operator, like Class 30.

**Symptom:**
```
[Errno -2147483643] Invalid Argument:
  '.../sources/freebsd-src-<sha>/sys/contrib/dev/' -> '.../subdir-to-be-folded-by-haikuporter'
```

**Fix — and re-wave BEFORE investigating.** This failure is **not deterministic per port**.
`tk` failed with exactly this error on a `subdir-to-be-folded-by-haikuporter` copy and then
**built unchanged** in the #492 re-wave, while the three `sys-firmware/*` ports did not. A
per-port investigation would have been wasted on `tk`. If it recurs after a re-wave,
root-cause it in the retained chroot (path length? a name BFS rejects? a symlink?).

**Why the signature keys on the errno and not the path.** The *negative* errno is what says
"our tooling, not the build". A *positive* `[Errno N]` is a different animal —
`openboardview`'s `[Errno 7] No address associated with hostname` is a build that wants the
network from inside the chroot (Class 17's family) — and is left to the per-port frontier.

**Example ports:** intel_wifi_firmwares, ralink_wifi_firmwares, realtek_wifi_firmwares (and
`tk`, since built).

---

## Class 39: make has no makefile, or no rule for its entry point

**#505, 3 ports.** make was asked to build and has nothing to build it with.

**Symptom:**
```
make: *** No targets specified and no makefile found.  Stop.
make: *** No rule to make target 'dep'.  Stop.
make: *** No rule to make target 'all', needed by 'build'.  Stop.
```

**Fix. Read the lines ABOVE this one before touching the recipe.** There are two causes and
the fix differs: either `BUILD()` runs make in the wrong directory (no makefile there at
all), or a configure step that *looked* like it succeeded never generated one. `opensound`
is the second kind — its own configure prints `Panic: No platform` four lines earlier and
make's complaint is the consequence, so "fix the working directory" would be the wrong
route.

**The signature is narrowed to make's own entry points (`all`/`dep`/`build`/`check`/
`default`) on purpose.** The generic `No rule to make target` also claims `ffcall`
(`'avcall/avcall.lo'`) and `pnet` (`'cg_ainit.c'`), and those are a **different failure**:
make found its makefile *and* its entry point and then could not build one intermediate
**file**, which means a generator or configure step failed earlier. Same wording, different
cause, different place to look — so they stay on the per-port frontier. `'install'` is
excluded too: that is Class 9's empty-package trap.

**Ordering: last.** Every class that names a compiler, linker, configure or resolve failure
gets first refusal, because make saying "I have nothing to do" is usually the *last* thing
printed after something else went wrong.

**Example ports:** libavlduptree, opensound, slunkcrypt.

---

## Class 40: CMake 4.x removed a policy's OLD behaviour

**#505, 3 ports.** Class 1's sibling. Class 1 is CMake 4.x removing compatibility with
`cmake_minimum_required` below 3.5; this is CMake 4.x removing the **OLD behaviour of the
old policies themselves**, so a source that explicitly asks for it cannot be satisfied.

**Symptom:**
```
CMake Error at CMakeLists.txt:26 (CMAKE_POLICY):
  Policy CMP0018 may not be set to OLD behavior because this version of CMake
  no longer supports it.
```

**Fix.** Patch the source's `cmake_policy(SET CMPnnnn OLD)` / `CMAKE_POLICY(SET ... OLD)`
call out and make the source work under the NEW behaviour. **Class 1's
`-DCMAKE_POLICY_VERSION_MINIMUM=3.5` does not help here** — which is why this is a separate
class and not a note on Class 1. Per-port source work, `auto=False`. Ordered immediately
after Class 1 so that Class 1's cheap flag is still tried first when a window carries both.

### Why there is NO class on `CMake Error at`

#505 proposed one, at 9 ports — the largest single new shape in that run — and the ruleset
deliberately does not add it. `CMake Error at` is cmake's generic error **frame**, not a
cause. Measured, those 9 logs carry at least four unrelated causes behind that one frame:

| cause | ports |
|---|---|
| this policy removal (Class 40) | doxygen2docset, fish, libmysqlclient |
| a broken `FindBISON` probe (`Command "/bin/bison --version" failed`) | csound, freerct |
| `GET_TARGET_PROPERTY` on a target that does not exist | efte, libyajl |
| `Could NOT find GLUT (missing: GLUT_glut_LIBRARY)` — **Class 20's material** | partio |

A class keyed on the frame would file all nine under one fix note that fits none of them,
**and would take `partio` off the dependency route.** A rule that steals from a more
specific class is worse than no rule. The frame is still worth recognising as *evidence*,
which is why it is a `_REASON_ARMS` token in `has_captured_diagnostic()` — it is just not a
class. The three sub-shapes below 3 ports stay on the per-port frontier.

**And `Could NOT find <Pkg> (missing: …)` was NOT added to Class 20 either**, tempting as
`partio` makes it: measured, that phrase appears in `csound`'s log three times
(`CURL`, `Java`, `JNI`) as **non-fatal** optional-dependency chatter, so as a signature it
would file healthy configure output as a missing dependency. `partio` stays in the ruleset
gap with its cause named here.

**Example ports:** doxygen2docset, fish, libmysqlclient.

---

## Class 41: Builder out of disk — not a port defect

**#769.** Class 25's sibling. Class 25 is the wave driver's own round cap; this is the
builder's **volume** filling up. Neither is a fact about the recipe, and both used to be
written to the state table as `failed` against the port that happened to be building.

**Symptom** (haikuporter surfaces Haiku's `B_DEVICE_FULL` through Python's errno layer, so
the number is negative and the text is the POSIX one):
```
[Errno -2147459065] No space left on device
```
The driver's own banners, which is what the wave greps for:
```
CAPACITY ABORT: <port> -- builder out of disk
BUILD_ABORTED_ENOSPC
```

**Fix. Give the builder a bigger root volume — do not touch the recipe.** The port was
never tested. `haiku-nativebuild` now refuses to start a port with less than
`NB_DISK_FLOOR_MIB` (default 3072) free on `/boot`, exits `NB_RC_CAPACITY=9`, and stops the
run instead of walking the remaining ports into the same full volume. `run_ssm`'s wrapper
turns the banner into `VERDICT=CAPACITY`, `poll_ssm` into `error_class=capacity`, and
`record.py` puts the row back to `build_state=queued` with **no attempt counted** — so three
of these can no longer escalate a working port to `needs_human`.

**Two things this class does not cover.** A 20 GiB root is not enough for
`app-text/texlive` at all (issue 702) — that port needs a differently-sized builder, not a
retry, and `haiku-launch --disk <GiB> --no-patch-group` is now the way to get one (the §13.6 / #254
prohibition on a disk override was lifted on 2026-10-17 once verification plan T4 passed;
see `develop/bfs-auto-grow-design.md`). And a volume that fills *completely* can take the
whole instance off both SSH and SSM (issue 770), in which case there is no log to classify.

**Not in the `haiku-triage-failures` ruleset**, deliberately. The classifier reads logs for
rows that are already `failed`, and after this fix a capacity event never produces one. The
`failed=410` rows recorded before the fix would need a re-triage pass, which is a separate
job from stopping the misclassification.

**Example ports:** gri, texlive (both on i-092201b33570a801d, 2026-10-16).

---

## The 105 UNMATCHED logs that no regex can classify

**#488.** `UNMATCHED` in the census is two different things, and conflating them libels the
ruleset. Before `3371e78289` (2026-09-17) the failure path captured only `tail -20 "$log"`,
and **631 of the 639 backlog logs predate that fix**. Measured across the affected logs the
window averages **21.9 lines, of which 11.0 are haikuporter's fixed epilogue** ("cleaning
chroot", "keeping chroot folder", "Looking for stale…", the recipe box, `Error: Build has
failed`) — leaving about 11 lines of real diagnostic, which for most ports ends *before* the
line that says why.

So the classifier was never blind; it was shown half a window. **These logs are
unclassifiable by construction** — no regex can read a line that was never captured — and
they need a re-wave with the current deep capture, not a new signature.

`haiku-triage-failures` now reports them separately:

```
UNMATCHED (no class signature)             :  129
  |- ruleset gap: a reason line IS captured :   24  <- extend RULES here
  |- NO DIAGNOSTIC in the captured window   :  105  <- re-wave with the current deep capture
```

A line "states a reason" if it carries an `error:`/`fatal error:`/`configure: error:`
token, `No such file or directory`, or `undefined reference` — **unless** it only says that
something failed without saying why. Two such exclusions carry the whole split and are
mutation-tested: `Error: Build has failed - stopping.` (the last line of haikuporter's
epilogue, so it is in *every* log) and `collect2: error: ld returned 1 exit status`. The
per-port flag is `no_diagnostic_captured` in the JSON/CSV artifacts, and
`--dump-unmatched` now writes these into a `no-diagnostic/` subdirectory so the ~24
actionable logs are not buried under a hundred that are not.

### #505 correction: the DETECTOR was most of it, not the capture

The #492 re-wave gave all 105 the deep capture. Seven built; **32 still read
`NO_DIAGNOSTIC`** — with the capture demonstrably present (mean window **27.6 → 260.4
lines**, every log carrying the `---- full build log` marker). So the residual was
`has_captured_diagnostic()`, not the window. Three-arm test, same 32 logs:

| arm | detector | corpus | reads "no diagnostic" |
|---|---|---|---:|
| 1 | as shipped before #505 | new deep capture | **32 / 32** — reproduces the census |
| 2 | after #505 | new deep capture | **5 / 32** |
| 3 | after #505 | OLD `tail -20` logs | **12 / 32** — the control |

Arm 3 is the arm that matters, and it was audited line by line rather than by count: **20 of
the 32 truncated windows contained a real reason line all along** (`unzip: cannot find/open`,
`objcopy: … No such file`, `id: 'user': no such user`, `zic: … Operation not allowed`,
`[Errno -2147483643]`, `make: *** No targets specified…`), and the remaining 12 contain
nothing, so the widened lexicon is matching reasons and not epilogue. **A good part of what
was blamed on the `tail -20` capture was never a capture problem.**

Two defects, and the second is the one worth remembering:

1. **`\b(?:error|fatal error):` demanded the colon**, so `CMake Error at`,
   `error adding symbols:`, `relocations in generic ELF`, `[Errno …]`,
   `unzip: cannot find/open`, `objcopy: … No such file` (no `or directory`),
   `syntax error near`, `Can't locate … in @INC` and `Operation not allowed` were all
   invisible. Each is now a **named arm** in `_REASON_ARMS` with its own mutation test.
2. **The `^make: \*\*\*` exclusion was documented "inert today" — measured against the OLD
   corpus — and on the new one it ate the ENTIRE diagnostic** for `libavlduptree`,
   `slunkcrypt` and `opensound`, whose only reason line is one make prints itself. It now
   suppresses only make's exit-status *recursion* (`*** [target] Error N`,
   `*** Waiting for unfinished jobs`), not make's statements about the build graph.

> **An exclusion justified by a measurement on one corpus became a defect on another.
> Re-measure exclusions when the corpus changes.** "Inert" is a property of the *corpus*,
> not of the regex — and writing it in a comment is what made the defect invisible, because
> a reader takes it for a property of the pattern. The two make arms are redundant *again*
> after the narrowing (no reason token matches `*** [t] Error N`), and that fact is now
> asserted by the `nodiag-make` mutation arm instead of claimed in a comment: when it fails,
> a reason arm has started matching make's recursion and someone has to choose a side.

**Census over the cached backlog, before → after:** `NO_DIAGNOSTIC` **32 → 5**; the six new
classes 35–40 claim 22 ports; one existing filing corrected (`chmlib`, Class 12 → 37); no
other class moved. The 5 that remain are **not** truncation:

* `stockfish` and `di` — **genuinely silent, and the capture is whole.** stockfish's
  `config-sanity` target exits non-zero without printing why. `di`'s `mkconfig` prints
  `COMPILE digetentries.c ... fail` and nothing else — measured over its **complete 372-line
  log**, the compiler's own message never reaches stdout at all. These two need the *build
  tool's* private log, not a bigger tail; that is the next honest capture improvement, and it
  is a different job from raising the line cap.
* `camlp5` and `libimagequant` — **state a reason, in prose no lexicon arm recognises**:
  `You need the command ocamlc accessible in the path!` (Class 2's shape, in words) and
  `OpenMP: error ... not supported by compiler (please install a compiler that supports
  OpenMP …)` — note `error` followed by a *space*, again. Deliberately left alone: each is one
  port, and an arm fitted to one port's sentence is how a lexicon stops discriminating. Worth
  an arm if either wording recurs.
* `cmake_haiku` — **not a failure at all**: the known headless-`mimeset` false failure, whose
  `.hpkg` exists. There is no reason line because there was no reason. That is #505 §C, the
  false-failure record path, not a detector gap.

### #505 §B1: `BObjectList(int, bool)` — 11 ports, and the obvious fix is the wrong one

`batchrename bemines bescreencapture bevexed burnitnow dockbert friss runprogram scoundrel
substrate torrentor` all fail identically:

```
error: no matching function for call to 'BObjectList<StyleData>::BObjectList(int, bool)'
```

#505 proposed restoring a deprecated `BObjectList(int32, bool)` overload in our headers —
one change for 11 ports. **That fix is not possible, and this is recorded here because the
reasoning is not obvious from the error message.** `headers/os/support/ObjectList.h`:

```
:49   template<class T, bool Owning = false> class BObjectList;
:123  BObjectList(int32 itemsPerBlock = 20);          // the ONLY constructor
```

`Owning` is a **template parameter**, resolved at compile time, not a runtime argument. The
old API was `BObjectList<T>(itemsPerBlock, owning)`; the current one is `BObjectList<T, true>`.
A two-argument constructor could not set `Owning`, because `Owning` is part of the type — so
the "one header change clears 11 ports" option does not exist, and adding a constructor that
accepted and ignored a `bool` would compile these ports into **silently leaking** ones. The
current error is better than that.

**The decision: migrate per port** — `BObjectList<T>(n, true)` → `BObjectList<T, true>(n)`.
Mechanical, local to each recipe's patchset, and it keeps ownership visible in the type.
This is an API-migration class, not 11 port bugs and not a devel-header regression.

### #505 §E: the capture's middle-of-log blind spot — CLOSED (two defects, both measured)

`pnet`'s log is **416,720 lines**, so it took the `head+grep+tail` path. Measuring the 105
deep logs rather than reasoning from `pnet` alone turned one suspected defect into two, and
neither is the line cap — nor, it turns out, the discarded middle. (#505's body says the root
error was *in* the discarded middle. It was not: the September capture carries
`make[1]: *** No rule to make target 'cg_ainit.c'` at capture line 1390, inside its TAIL
block, and the `treecc` line at 1392. The line was **in the capture and invisible to the
lexicon** — which makes defect 1 below the whole of it, and is a sharper reason to keep the
two lexicons in step than "the middle was dropped" ever was.)

1. **The capture's grep lexicon was narrower than the post-#510 detector's.** 89 of the 105
   logs carry a line the fixed detector reads as a reason, and for **18 of those 89** the
   capture's own pattern could not see that line: `error adding symbols` /
   `relocations in generic ELF` (becasso, fasm, sdljoytest), `No rule to make target`
   (ffcall, opensound, **pnet**), `No targets specified and no makefile found`
   (libavlduptree, slunkcrypt), `unzip: cannot find/open` (helpviewer, yoshi),
   `objcopy: … No such file` (hwloc2), `[Errno -2147483643]` (the three `*_firmwares`),
   `syntax error near` (libeditline), `Can't locate … in @INC` (ne), `no such user`
   (privoxy), `Operation not allowed` (timezone_data). Those 18 survived only because their
   logs fit under the cap and were kept whole. **The capture decides what the detector can
   ever read**, so the two lexicons are now kept in step deliberately: `NB_DIAG_RE` in
   `graviton/scripts/haiku-nativebuild` mirrors `_REASON_ARMS`, with the measurement above
   written beside it.
2. **Even where the grep hit, it returned one line and nothing around it.** A matched line is
   frequently a consequence, and the command that produced it, its arguments and its output
   were all dropped. The bounded capture now emits a **first-error window** —
   `NB_LOG_CTX` (80) lines either side of the first match that is not boilerplate — between
   the head and the grep block.

Only **2 of the 105** captures took the bounded path at all (`pnet` 416,720 lines; `muscle`
4,585), which is why this went unnoticed: on 103 logs the cap was never reached.

The arms live in `graviton/scripts/haiku-nativebuild-selftest` and run on a **real** log:
`graviton/testdata/ffcall-wd-492-nodiag.log` is `ffcall`'s own complete 760-line inner log
from this run, and scaling the caps down reproduces `pnet`'s failure mode on content whose
true first reason line is known (line 338). Before: a 206-line capture whose grep block was
`Validating checksum of libffcall-2.5.tar.gz` plus `make: *** [Makefile:68: all-subdirs]
Error 2` — the exact two-line shape `pnet` came back with — and the diagnostic lost. After:
the window lands on 338 and the grep block lists it. `--mutate` restores the old lexicon and
drops the window, and the suite goes red.

> **Recovering the line is not diagnosing the build.** `pnet`'s recovered line is
> `make: *** No rule to make target 'cg_ainit.c'`, and that is a **symptom** — something
> that should have generated `cg_ainit.c` failed earlier. Reading it as the cause is the
> specific mistake this part of #505 exists to prevent, which is why the capture labels the
> region "first error window", not "root cause". `pnet` was re-run to get its cause; see
> "verified on hardware" below.

**Still owed, deliberately:** the unconditional backstop — upload the whole gzipped log when
it exceeds the cap (it compresses ~20x). It is a new S3 artifact nothing reads yet and no
lifecycle rule covers, it cannot be exercised without a builder, and the measured defect is
closed by the two fixes above, which are testable offline today. Ports like `stockfish` and
`di`, whose build tool keeps its reason in a private log, are not fixed by it either.

#### §C and §E verified on hardware (2026-10-15, `i-01886408618b237de`)

Both fixes had been verified only offline, against captured September logs. They were then
run on a native arm64 builder over SSM — **five ports, not a 105-port re-wave**, each chosen
to exercise one fixed path:

| port | why it was picked |
| --- | --- |
| `slunkcrypt`, `libavlduptree` | reason line `No targets specified and no makefile found` — a **new** lexicon arm |
| `helpviewer` | reason line `unzip: cannot find/open` — a **new** lexicon arm |
| `cmake_haiku` | **git-versioned**, so `have_hpkg`'s old `-[0-9]*` glob could never match its hpkg |
| `pnet` | the only port in the set that genuinely took the **bounded** path (and the one whose cause was owed) |

**§C — the success rule.** `cmake_haiku` built (`BUILD_OK (attempt 1)`, driver `rc=0`) and
produced `cmake_haiku-git-3-arm64.hpkg` (14,481 B). A/B'd on that very file: old glob
`NOMATCH`, new `have_hpkg` `MATCH`; `ftgl` and `libffi` (numeric) `MATCH` under both, so
nothing regressed; a port with no hpkg `NOMATCH` under both, so it is not a blanket yes. The
old driver would have returned 1 and the wave would have recorded `failed` **for a build that
worked**. The record half was then run against the real S3 objects with DynamoDB stubbed (the
production table was never written): old `record.py` → `failed`; new → `built`, with
`corrected_by=RecordOutcome`, `built_version=git-4`, and the `false_failure_hpkg` provenance.
Its guards hold: an 800-byte decoy stays `failed` (under `FALSE_FAILURE_MIN_BYTES`), so does
an age-limited run (`FALSE_FAILURE_MAX_AGE_SECS=1`), and `cmake_haiku_tools-*` is not matched
for `cmake_haiku`.

**§E — the lexicon and the window.** Fresh logs, caps scaled so the bounded path runs, old
pattern vs new on the same bytes:

| port | old grep block | new |
| --- | --- | --- |
| `slunkcrypt` (65 lines) | `7:Validating checksum of slunkcrypt…` only — **reason absent** | adds `54:make: *** No targets specified…`; window `34-74` around 54 |
| `helpviewer` (55) | checksum line only — **reason absent** | adds `44:unzip: cannot find/open "arm64/HelpViewer.zip"`; window around 44 |
| `libavlduptree` (63) | `4:Warning: PLEASE MOVE TO A TAG…` only — **reason absent** | adds `52:make: *** No targets specified…` |
| `pnet` (205,830) | two lines: a checksum notice and `Error 1` | `205812:make[1]: *** No rule to make target 'cg_ainit.c'` + window `205732-205892` |

**And it immediately found its own residual defect**, which is the value of running it:
`libavlduptree`'s grep block gained the reason, but the **window still centred on line 4** —
haikuporter's `Warning: PLEASE MOVE TO A TAG OR COMMIT WITH CHECKSUM ASAP!`, advice about the
recipe's unchecksummed git source, printed before anything is built and on success as much as
on failure. It reaches `NB_DIAG_RE` through the `CHECKSUM` arm and was missing from
`NB_NOISE_RE`. One port in 96 — but a *git-sourced* port, which is the class §C has only just
made buildable. Filed as #707 and fixed with one noise arm, a second real fixture
(`graviton/testdata/libavlduptree-wd-492-nodiag.log`) and two selftest arms, one of which
removes just that arm and asserts the window falls back to line 4.

**`pnet`'s cause, now proven rather than suspected.** From the re-run's `codegen/` output,
verbatim and in log order:

```
make[1]: Entering directory '/sources/pnet-0.8.0/codegen'
make[1]: *** No rule to make target 'cg_ainit.c', needed by 'all'.  Stop.
make[1]: *** Waiting for unfinished jobs....
/boot/system/bin/treecc cg_all.tc && touch stamp-treecc
```

The `treecc` run that *generates* `cg_ainit.c` appears **after** the failure, and
`Waiting for unfinished jobs` only prints under `-j>1`. So `all`'s prerequisite was evaluated
while the concurrent `stamp-treecc` job that produces it was still running: a **missing make
dependency exposed by parallel make**, not a missing tool — `treecc` is installed and
`configure` found it (`checking for treecc... /boot/system/bin/treecc`). The recipe-side fix
is to serialise `codegen` or declare `cg_*.c: stamp-treecc`; it is not a capture defect.

One caveat on the method, recorded so the next reader does not over-read the table: the
builder was shared with another agent's work at the time, and `feed | pkgman refresh` took
~15 minutes before the first driver line appeared. The three small builds themselves took 26
seconds. Budget the refresh, not the build.

### #505 §C: the false-failure check now runs where the outcome is decided — CLOSED

`sip` and `cmake_haiku` **produced their `.hpkg`** and were recorded `failed`. SOP §7 says
success is the hpkg existing, but nothing on the wave path applied that rule: the driver's
`build_one` returns rc=1, `run_ssm`'s wrapper ends `exit $RC`, and `poll_ssm` computes
`ok = (verdict == "OK" and rc == 0)` — so the verdict believes the exit code.
`haiku-correct-false-failure` was written for exactly this and is **manual**, so it never ran.

Two folds, both landed:

* **The driver's own success rule.** `build_one` tested `"$GP/<port>"-[0-9]*.hpkg`, which
  demands a numeral after the dash. `cmake_haiku`'s version is `git`: haikuporter really
  built `cmake_haiku-git-4-arm64.hpkg` (14,465 B, still in the pool under
  `hpkg/arm64-incoming/`), the glob did not match, and the wave recorded `failed` — while
  `harvest`, which globs `$GP/*.hpkg`, pushed the good hpkg to the pool anyway. **A
  git-versioned port could never be recorded built.** Now a named predicate, `have_hpkg`,
  matching `<port>-*` (the literal `-` is what keeps `cmake_haiku_tools` out — that is all
  the digit was ever protecting), asserted both ways by the selftest.
* **The record path asks the pool.** `record.py` now LISTs the harvest prefix before writing
  a failure, and records `built` with `corrected_by`/`correction_note` provenance if the
  package's hpkg is there. Three guards, each with its own test: the name is anchored on the
  leading component; the object must exceed 2,048 B (class 9's ~800 B empty-package trap must
  never be promoted); and it must be younger than `FALSE_FAILURE_MAX_AGE_SECS` (6 h), because
  `HARVEST_S3` is durable until a publish prunes it and a genuine failure must not be
  "corrected" by the hpkg its own previous success left behind. The check is checked BEFORE
  the failure write, so a false failure never bumps `attempt_count` — three of them would
  otherwise escalate a healthy package to `needs_human`. Unset env or an S3 error records the
  failure exactly as before: this path can only turn `failed` into `built` on positive
  evidence, never the reverse.

What it does **not** fix: `sip` produces `sip_python310-*.hpkg`, which no leading-component
match can tie to the backlog key `sip`. That is a recipe/key naming mismatch and a separate
defect — the record path will keep reporting `sip` as failed, correctly, until the key and
the package name are reconciled.

**And one correction to #505's own text:** `ffcall` was reported as "the one honest silent
build — no diagnostic anywhere in a complete 768-line log". It is not silent. Line **340 of
768** reads `make: *** No rule to make target 'avcall/avcall.lo', needed by 'libffcall.la'.
Stop.`, with a second at line 702. The reason it read as silent is that it is in the
*middle*: the tail shows only `make: *** [Makefile:68: all-subdirs] Error 2`. No signature
was invented for it — it is claimed by no class (Class 39 is narrowed to exclude exactly this
shape) and sits in the ruleset gap, which is the honest place for "we can see why, and we
have no class yet".

**What is left in the 24 is a genuine per-port long tail**, each a distinct real error
(`cabextract`: `static declaration of 'strlen' follows non-static`; `unrar`: neither
`LITTLE_ENDIAN` nor `BIG_ENDIAN` defined; `jamvm`: `configure: error: aarch64-unknown-haiku
not supported`; `zeromq`, `rcs`, `pjdfstest`, `mda_vst`, …). None recurs, so none earns a
class yet; they are the per-port frontier.

---

## Triage-tool signature gaps (found while mining) — CLOSED in PASS 2

The mining run turned up ports that **belong to an existing class but the
`haiku-triage-failures` ruleset missed**, because the live log wording differed from the
encoded regex. These are ruleset bugs, not new classes — fixing them shrinks UNMATCHED
without any porting work. **All six were closed in the PASS 2 ruleset edit (#136/#90)**
and each was verified against the real cached log for the named port(s):

| Existing class | Live signature the regex missed | Ports | Fix (PASS 2) |
|---|---|---|---|
| **has_unresolvable** (dep filter) | `unable to resolve (pre)required packages …` (no literal `UNRESOLVABLE` token) | ~21 (see Class 20) — **the biggest gap** | new **Class 20** rule (+ the literal token) routes them; `_UNRESOLVABLE` regex broadened |
| **Class 4** static/shared | `prepareInstalledDevelLib error: …` (singular, not `prepareInstalledDevelLibs`) | linenoise, libspectrum, sdl_net | regex → `prepareInstalledDevelLibs?` |
| **Class 10** autotools aux | `configure.in/.ac: … required file 'X' not found` (regex keyed on literal `install-sh`) | libmcrypt (`ltmain.sh`), libsrtp (`ar-lib`) | added `required file '[^']+' not found` |
| **Class 3** gettext macro | `possibly undefined macro: AM_PATH_XML2` (libxml2’s macro off the aclocal path) | libmetalink | added `AM_PATH_XML2` to the macro alternation |
| **Class 5** x86 flags | `-mmmx` / other x86 `-m*` flags (regex keyed on `-msse`) | opendune | added `-mmmx`/`-m3dnow`/`-mavx` |
| **Class 2** missing tool | `Could NOT find UnixCommands (missing: GZIP)` (tool absence via CMake) | zziplib | added `Could NOT find UnixCommands` (NARROW — `Could NOT find <Lib>` for a real dep, e.g. partio's GLUT, is Class 20, not this) |

`haiku-playbook-parity`’s hard gate now passes with **21** classifier classes (1–14 +
18–24) all resolving to a playbook section; the previous “documented-but-not-detected”
INFO for 18–24 is gone. Re-running the classifier + miner (the operator’s rebake→re-wave
step) will re-tag these out of UNMATCHED — measured locally against the 563 cached
UNMATCHED logs, this pass reclassifies **384** of them — 37 into actionable
code/recipe/tool classes and 347 into Class 20 (dep-unpublished) — leaving 179 (see the
PASS 2 census below).

---

## Small/emerging clusters (mined, below class threshold)

Real but too small (or too opaque) to codify as a class yet — recorded so they are not
re-derived. Add a class if a future wave grows one past ~4 ports:

- ~~**autotools modernization (2)**~~ — **PROMOTED to
  [Class 29](#class-29-the-autotools-re-run-itself-breaks) in #488.** *fswatch, irrxml.*
- **catkeys/locale link (2):** `couldn't load source-catalog ….catkeys — error: Bad
  data` from `linkcatkeys`, *after* the binary built (exit 255). A Haiku locale-tool
  parse failure on a specific `.catkeys`. *unreal_speccy_portable, wpa_supplicant.*
- ~~**recipe patch file missing (2)**~~ — **PROMOTED to
  [Class 30](#class-30-recipe-names-a-patch-file-that-is-not-staged) in #488**, because it
  routes to the operator staging the overlay rather than to the port. *criticalmass,
  veesem.*
- ~~**meson without `--buildtype` (1)**~~ — **PROMOTED to
  [Class 34](#class-34-meson-invoked-without---buildtype) in #488.** A systemic fix would
  still be to default it in haikuporter’s meson wrapper. *vmaf.*
- **library archiver / OpenMP / endian (1 each):** `working library archiver is
  required` (blis), `OpenMP … not supported` (libimagequant), `#error Neither
  LITTLE_ENDIAN nor BIG_ENDIAN` (unrar — real endian source porting).

**Three of the bullets above were promoted to classes by #488** — reading all 639 logs
showed the shape recurring, and two of the three route to the *operator* rather than to a
port, which is reason enough for a class even at two ports. The
[no-diagnostic bucket](#the-105-unmatched-logs-that-no-regex-can-classify) is why the rest
of this list is shorter than the UNMATCHED count suggests: most of that count is a
truncated capture, not an uncodified cluster.

---

## How classes 18–24 were mined — the UNMATCHED frontier

Classes 18–24 above were **not** hand-derived; they were mined from the real failure
backlog by `graviton/scripts/haiku-pattern-miner`, so the playbook grows from data
instead of archaeology. The method, and the numbers from the 2026-09-17 run
(#90/#136):

- **Input.** `haiku-triage-failures` left **563** ports at `triage_class=UNMATCHED`. Of
  those, **317** carry the dependency-not-published marker (`UNRESOLVABLE`) and are
  excluded — not code patterns. That leaves **246** real un-captured failure signatures.
- **Method.** For each of the 246 the miner fetches the S3 build log, extracts the most
  specific failure line, normalises it (strips paths, versions, hex, line numbers, the
  port’s own name, `-l<lib>` names), clusters by signature, and ranks by port count.
- **Result.** **87 of the 246 (35%) are truncated-tail** — the captured log is only the
  *tail* of the native build, so the root compiler error scrolled off the top and the
  log exposes only the generic `make: *** Error N` cascade. These are **not
  characterisable** and were left as one honest bucket, not invented into classes.
  *(Operational fix — DONE in PASS 2: `haiku-nativebuild` used to echo only
  `tail -20 "$log"` on failure, and `run_ssm._wrapper` gzips exactly that stdout as the
  S3 `log_url` — so the root error, which is at the TOP of a large build, was thrown away
  before it ever left the scratch builder. PASS 2 replaces both failure emissions with an
  `emit_log_capture` that prints the log HEAD + every diagnostic line (grep) + the TAIL,
  bounded so a huge ninja build doesn't balloon the upload. Verified: on a synthetic
  6051-line log with the root error at line 50, the miner's own `salient_line` recovers
  it from the new capture. This makes the 87 truncated-tail ports minable on the next
  re-wave.)*
- **The remaining ~159 clustered into the classes above.** Net new fixable classes
  yielded by the frontier: **7** (classes 18–24), covering **≈67 ports** — plus ~30 more
  routed to the dep-unpublished root cause (Class 20 / the `has_unresolvable` gap) and
  ~11 folded into real source porting (deferred-hard). Re-run any time:
  ```sh
  AWS_PROFILE=haiku-graviton graviton/scripts/haiku-pattern-miner --out /tmp/miner.json
  ```
  and let `graviton/scripts/haiku-playbook-parity` nag when a new cluster crosses the
  threshold with no matching class.

---

## PASS 2 — systemic fixes, log capture, and the honest per-class ledger (#136/#90)

PASS 2 acts on the mining above. It is **code-first**: every change here is committed and
verified as far as it can be **without** a builder (regex parity, shell syntax, and the
classifier replayed against the 563 cached UNMATCHED logs); the native `RC=0` and the
re-tag of DDB are **OWED** to the operator's rebake→re-wave, which is a separate step.

**What shipped (and how it was verified):**

1. **Classifier now detects classes 18–24** (`haiku-triage-failures` RULES) **and the six
   signature gaps above are closed.** Replayed locally against the 563 cached UNMATCHED
   logs, PASS 2 reclassifies **384** (563 → **179** still UNMATCHED): class 2 ×1
   (zziplib), 3 ×1 (libmetalink), 4 ×3, 5 ×1 (opendune), 10 ×2, 18 ×10, 19 ×7, 20 ×347,
   21 ×4, 22 ×1 (album), 23 ×3, 24 ×4. Of the 384, **37 are actionable
   code/recipe/tool classes** and **347 are Class 20** (317 with the literal
   `UNRESOLVABLE` marker + ~30 under haikuporter's native resolve wording / pkg-config /
   libgcrypt — all auto=NO, *publish the dep*, not a recipe edit). The 179 residual
   UNMATCHED are the 87 truncated-tail (minable after fix #2) plus ~92 genuine one-off
   source ports. `haiku-playbook-parity` hard gate passes (21 classes resolve).
2. **Wave-logger capture depth** (`haiku-nativebuild` `emit_log_capture`) — reclassifies
   the 87 truncated-tail ports on the next re-wave (see the mining note above).
3. **Class 24 host source-acq clients** — systemic provisioner add
   (`haiku-provision-native-builder` §1a: tolerant install of mercurial/subversion/breezy/
   lha/cvs on the HOST). Clears cube2tesseract, ira, previous, xemacs (**4**) on rebake.

**Per-class clearable ledger (measured this pass) — systemic vs per-recipe vs deferred:**

| Class | Ports (count) | Nature | PASS 2 disposition |
|---|---|---|---|
| 24 source-acq tool | cube2tesseract, ira, previous, xemacs (4) | **systemic** | provisioner §1a shipped; clears on rebake |
| 20 dep-not-published | ~347 (incl. GL/glut from Class 18, the gtk+/libdvdcss/libgcrypt configure/pkg-config cases) | **not code** | classifier routes them (auto=NO); fix = build+**publish** the dep to green, then re-wave |
| 18 `-lmidi/-lmidi2/-lscreensaver` | allegro, drumcircle, internalmidi, midikeyboard, rtmidi, symetrie, wolle (7) | **image-profile / hardware-gated** | evidence says the kit `.so` is absent (edgar runtime_loader); needs a booted-builder check → symlink overlay **or** image-profile/Class-20. Deferred |
| 19 own-arch switch | glew, glew2.1, imagetoicon, tbb2018.5 (mechanical) ; julia, ocaml, jamvm, vncserver (hard) | **per-recipe source** | per-port arch-branch patch; several deferred-hard (codegen). Needs upstream build system + hardware verify |
| 21 python-module | html5lib, pbr, librnp, libplacebo (4) | **per-recipe + Class 20** | recipe already declares setuptools; real cause = builder python 3.14 vs recipe-pinned 3.10 → bump `PYTHON_VERSIONS`=3.14 **and** publish the `_python314` deps. Deferred to hardware |
| 22 removed/renamed API | album (`BSplitView`) + moved-header/`does not name a type` residue | **per-recipe source** | mostly deferred-hard real porting; classifier narrowly detects `does not name a type` only |
| 23 read-only `/packages` | libu2f_server, pystring0, wrapt (3) | **per-recipe** | per-port subpackage-identifier fix (strip stray whitespace in PROVIDES/version); needs the recipe + a harvest re-run to verify. Deferred |

**Honest headline.** The ≈67 ports the miner attributed to classes 18–24 are **dominated
by Class-20 dep-publish work and genuinely-hard per-port source ports** — the clean,
verifiable, ship-now fix is the **Class 24 provisioner add (4 ports)** plus the two
tooling changes (classifier detection of all 7 classes; the log-capture that unblocks the
87 truncated). The per-recipe overlays for 19/21/22/23 were **deliberately not fabricated
here**: measured against the real logs their "obvious" one-liner fixes are wrong or
incomplete (Class 21 is a python-version/pool problem, not a missing `BUILD_PREREQUIRES`;
Class 18's midi libs appear absent, not unlinked), so they are enumerated precisely above
for the hardware pass rather than shipped as unverifiable recipe files.

**Deferred-hard (needs more than a recipe one-liner, confirmed this pass):**
julia/ocaml/jamvm (Class 19 codegen ports), the moved-header/removed-API Class-22 residue,
the libgcrypt-config configure-macro ports (gsasl/libotr/libaacs/libbdplus, routed to
Class 20), and the Class-18 midi/screensaver image-profile question.

---

## DeBeOS overlay-recipe convention

- **Recipes live in `graviton/haikuports-patches/recipes/`** as **complete recipe
  files**, not diffs. The sibling `*.patch` files are **explanatory notes** — some
  have illustrative hunk headers (`@@ BUILD()`) and are **not appliable by
  `patch(1)`**. Read the patch for *why*; **apply the recipe.**
- **Where a recipe goes on a builder** — the input-source-package path silently
  overrules the ports tree:
  ```
  input-source-packages/develop/sources/<port>-<ver>-<rev>/<port>-<ver>.recipe
  ```
  Editing the ports-tree copy has **no effect and no warning** when an ISP exists.
  Check the `<source-package>::` line in the haikuporter log. Ports with **no**
  ISP (ruby, jam, libsdl2, openal, mesa, tk, …) use the tree copy directly.
- **The mtime trap.** haikuporter re-extracts (silently reverting your edit)
  whenever `mtime(recipe) <= mtime(sourcePackage)`. After editing, pin the mtime
  forward of the source package — computed from the package's own mtime, not the
  wall clock:
  ```sh
  touch -d @$(( $(stat -c %Y "$srcpkg") + 172800 )) "$recipe"
  ```
  Ports without an ISP need no pin (nothing to compare against).
- **Harvest immediately.** A working edit that lives only on a builder's disk is
  not saved — builders are scratch VMs, recreated on every image rebuild. Three
  versions of the autoconf cut and the entire ruby recipe were lost this way. The
  moment an edit is proven, copy it back into `recipes/` and commit.
- **`haikuporter -G` for every non-ISP port.** A downloaded-tarball port makes an
  implicit git repo and aborts if `git` is absent; `-G` (`--no-git-repo`) uses
  `patch(1)` instead.

---

## Graviton3/4 ISA opt-in (per-recipe, NOT the baseline)

This is the **opt-in path for ML and codec ports** — llama.cpp / ggml, OpenBLAS,
libjpeg-turbo, x264, and the like — to build with the Graviton3 (Neoverse-V1) or
Graviton4 (Neoverse-V2) instruction set. It is deliberately **per-recipe**. The
system `-mcpu` baseline (`build/jam/ArchitectureRules`, `-mcpu=neoverse-n1+crypto`)
and the userland `armv8.2-a` floor **do not change** — the OS and base packages stay
bootable on Graviton2 and t4g (Neoverse-N1). Only a port that explicitly asks for it
gets the newer ISA.

### What the newer cores add

Neoverse-V1 (G3) and Neoverse-V2 (G4) are ARMv8.4-A supersets of N1's ARMv8.2-A.
Over the baseline they add, among others:

- **BF16** (`FEAT_BF16`) — NEON `BFMMLA`/`BFDOT`/`BFCVT`.
- **I8MM** (`FEAT_I8MM`) — NEON integer matrix-multiply `SMMLA`/`UMMLA`/`USMMLA`.
- **SVE** (V1) / **SVE2** (V2) — scalable vectors.

All three are wins for ML kernels: ggml/llama.cpp and OpenBLAS have hand-written
aarch64 microkernels for both the NEON MMLA/BF16 path and the SVE path.

**SVE is supported here — that changed.** Older notes in this tree
(`graviton/docs/graviton-optimization-plan.md` "The `-mcpu` question, settled" and
`haikuports-patches/codec-tier-arm64.md` "No SVE") say SVE traps because the kernel
never cleared `CPACR_EL1.ZEN` and had no SVE save/restore. **That is stale.** Commit
`50f6a9be53` ("arm64: enable SVE with EL0-only, off-stack context save/restore",
#88) enables SVE for userland: `arch_sve_init_percpu()` (`arch_cpu.cpp`) clears the
`CPACR_EL1.ZEN` trap on every SVE-capable core, the EL0 exception path in
`arch_asm.S` saves/restores each thread's Z/P/FFR, and fork + signal frames carry the
SVE state (`arch_thread.cpp`). The effective vector length is clamped to
`SVE_MAX_VL_BYTES` = 32 (256-bit), which covers Graviton3 (256-bit SVE) and Graviton4
(128-bit SVE2); SVE code is vector-length-agnostic, so a clamp only caps width, it
does not miscompile. Userland SVE is exercised by `src/bin/sve_test/` (incl.
`sve_fork_test.c`). The kernel itself still runs **NEON-only at EL1** and never
executes SVE, so none of this touches the N1 baseline above. So a userland ML port
**may** emit SVE now — you do not suppress it.

### The idiom

Add this to the port's `BUILD()` (or its CMake/configure flag list), gated on
arm64, **before** the upstream build reads `CFLAGS`/`CXXFLAGS`:

```sh
# DeBeOS Graviton3/4 ISA opt-in (see graviton/docs/porting-playbook.md).
# Neoverse-V1 = Graviton3; use neoverse-v2 for a Graviton4-only (_g4) variant.
# Enables ARMv8.4-A + BF16 + I8MM + SVE/SVE2; NOT portable to Graviton2/t4g.
case "$targetArchitecture" in
	arm64)
		debeosMcpu="-mcpu=neoverse-v1+crypto"
		export CFLAGS="$CFLAGS -O2 $debeosMcpu"
		export CXXFLAGS="$CXXFLAGS -O2 $debeosMcpu"
		;;
esac
```

Two things the flag string is doing, each load-bearing:

1. **`neoverse-v1`** (or `neoverse-v2` for G4) selects the ARMv8.4-A core, which is
   what turns on BF16, I8MM and SVE/SVE2.
2. **`+crypto` is re-carried, not inherited.** A second `-mcpu` on the command line
   **fully replaces** the baseline `-mcpu=neoverse-n1+crypto` (last `-mcpu` wins),
   and `crypto` is never a compiler default — omit it and the port silently loses
   AES/SHA/PMULL. Always spell `+crypto`.

Keep the `-O2` — haikuporter's `runConfigure` rejects an overridden `CFLAGS` that
carries no optimization level (playbook Class 15), and appending rather than
replacing preserves any flags the recipe already set.

### These are NOT fleet-portable packages — name them `_g3` / `_g4`

A binary built this way uses SVE and ARMv8.4 NEON instructions (i8mm, bf16) that
**Neoverse-N1 does not implement**, so it will **fault on Graviton2 and t4g**. That
is expected and is the whole reason this is opt-in rather than the baseline. Such a
package is a distinct, non-default variant: give it a `_g3` (Neoverse-V1) or `_g4`
(Neoverse-V2) suffix in its package name / revision so it is never confused with the
fleet-portable default, and only install/publish it where the target is known to be
Graviton3+ (respectively Graviton4). Do not promote a `_g3`/`_g4` build into the
default green pool as the plain package.

### Portable middle tier: `-mtune` only (no ISA change)

If a port wants Neoverse-V1/V2 **instruction scheduling** but must still run on the
whole fleet, change tuning without changing the ISA:

```sh
export CFLAGS="$CFLAGS -O2 -mtune=neoverse-v1"    # runs on G2/t4g too; no new ISA
```

`-mtune` never raises the required instruction set (codec-tier-arm64.md: "`-mtune`
is the safe knob"), so the result stays a normal fleet-portable package with no
`_g3`/`_g4` suffix. Expected payoff on non-vector code is small; measure before
shipping.

### Verification owed

The flag string is derived from the GCC 13.3 AArch64 manual; a live native
compile-check on a Graviton builder — build an opting port, then `objdump -d` the
shipped `.so` and confirm the intended extension is present (`smmla`/`ummla` for
I8MM, `bfmmla`/`bfdot` for BF16, `ptrue`/`whilelo`/`z<n>.` operands for SVE) — plus a
runtime smoke test of the `_g3`/`_g4` package **on Graviton3/4 hardware** is **owed**
before publishing, per the "success is a disassembled `.so` (and a run), not an exit
code" rule that `codec-tier-arm64.md` established for this exact class.

### First worked proof: `llama_cpp_g3` (#331)

The convention above was exercised end to end on a native Graviton3 (c7g,
Neoverse-V1) with the `llama_cpp_g3-b4889` recipe (the `_g3` flavour of the
baseline-NEON `llama_cpp` port). Both halves of the "owed" check passed:

- **Disassembly.** `objdump -d libggml-cpu.so` of the shipped `_g3` package
  contains the ISA the opt-in is supposed to emit — 172 `smmla` (I8MM NEON
  matrix-multiply), 2782 SVE `z<n>` register ops, 82 `ptrue`, 225 `whilelo`.
  The baseline (fleet-portable, NEON-only) build of the same source has **zero**
  of each (only `sdot`), confirming the flag — not chance — turns the kernels on.
- **Runtime.** `llama.cpp`'s own `system_info` on the `_g3` build reports
  `MATMUL_INT8 = 1 | SVE = 1 | SVE_CNT = 32 | DOTPROD = 1`; the baseline reports
  none of these. `SVE_CNT = 32` (256-bit) is the true Graviton3 vector length,
  which is what lets ggml select its `sve_cnt == QK8_0` SVE GEMM path.
- **Speedup.** `llama-bench` on TinyLlama-1.1B Q4_0 (same model, 8 threads):
  prompt eval **73.4 → 467.7 tok/s (6.37x)**; token generation 8.35 → 8.76 tok/s
  (+5%). The large win is on the compute-bound GEMM (prompt eval); token
  generation is memory-bandwidth bound, so a near-flat result there is expected.

Two things this proved beyond the recipe itself:

1. **ggml needed a Haiku SVE port fix.** Compiling with `-mcpu=neoverse-v1`
   defines `__ARM_FEATURE_SVE`, which turns on ggml paths that assume Linux:
   `ggml-cpu-impl.h` includes `<sys/prctl.h>` (absent on Haiku) and
   `ggml_init_arm_arch_features()` reads the vector length via
   `prctl(PR_SVE_GET_VL)`. The recipe's patchset guards the include off on Haiku
   and reads the length with the `svcntb()` intrinsic instead (no syscall). A
   baseline-NEON build never hits this because SVE is off.
2. **Userland SVE (#88) is real but build-dependent — and this was its first
   under-load test.** The `_g3` binary SIGILLs on a kernel where EL0 SVE is not
   enabled and runs cleanly where it is, so a `_g3` package must only be shipped
   to images whose kernel carries the #88 EL0-SVE enablement. Verified directly
   with a `svcntb()` probe: it faulted on one image and returned 32 on the
   image used for the numbers above, which then ran the full SVE GEMM to correct
   output. **A `_g3` package therefore additionally requires an SVE-enabled
   kernel at run time, not just Graviton3 hardware.**
3. **`_g3` is VL-safe on 128-bit parts (Graviton4/5) — correct, just not
   accelerated.** The patchset reads the vector length at run time with
   `svcntb()` rather than hardcoding it (see the patch note in
   `haikuports-patches/recipes/llama_cpp_g3-b4889.patchset`), so it is
   vector-length-agnostic where it matters. ggml gates its hand-written SVE
   integer-matmul GEMM on `ggml_cpu_get_sve_cnt() == QK8_0` (32 bytes = 256-bit);
   on a 128-bit Graviton4/5 `svcntb()` returns 16 ≠ 32, so ggml **falls back to
   its NEON i8mm/dotprod path** — it does not run the 256-bit SVE GEMM at a wrong
   width, so output stays correct. Net: ggml's SVE GEMM is effectively
   **Graviton3-only by design** (the only VL it implemented), and `_g3` is *safe*
   but *unaccelerated* on Graviton4/5. Compiler-emitted SVE elsewhere in the
   binary (the `whilelo`/`ptrue` predicated loops seen in the disassembly) is
   VL-agnostic and runs correctly at either width. If a Graviton4/5-optimal build
   is ever wanted, it needs a `_g4`/`_g5` flavour whose SVE2 GEMM targets the
   128-bit VL — not a re-run of `_g3`.

---

## build_state=built ≠ published

Two distinct states, and conflating them is a recurring error:

- **`build_state=built`** in `debeos-package-state` (DDB) means a native builder
  produced a non-empty `.hpkg` and harvested it to
  `s3://haiku-graviton-<acct>-<region>/hpkg/arm64/`. That is **all** it means.
- **Published** means the hpkg is in the **green** package pool
  (`debeos-repo-green/` prefix, served by `packages.debene.dev`) with a refreshed
  repo index, so `pkgman` on a booted instance can install it. The wave PRs
  explicitly note "recipes are build-verified but **not published to green**;
  publishing is out of scope." A consumer port stays `UNRESOLVABLE` until its dep
  is *published*, not merely *built* — several #276/#277 "skipped" ports are
  blocked exactly here (`devel:libvorbis`, `devel:xproto` built-but-unpublished).
- After a wave, ports are **requeued** (`build_state=queued`, `attempt_count=0`,
  `requeued_by=…`) so the pipeline re-runs them; that is orthogonal to publishing.
  **One `UpdateItem` per port.** The table's partition key is a single port name, and
  a requeue that interpolated a list produced a key of 13 space-joined names — a
  phantom row that can never build while none of the 13 was individually tracked
  (#487). Also make sure the write sets `queued_at`: it is the `by-build-state` GSI's
  range key, and a `queued` row without it is invisible to the wave driver forever.
  `graviton/scripts/haiku-state-guard check` asserts both.

---

## Builder hygiene

- **Parallelism: cap at `-j16` (#262).** A large ninja build (llvm21) at `-j64`
  dies at a random target with `ninja: fatal: waitpid(…): No child process` — an
  ECHILD child-reaping race on Haiku under high parallelism, **zero compile
  errors**. `-j16` built the full 6633-target project clean in one pass. Cap
  parallelism or wrap big builds in a resume loop; don't misread the race as a
  build defect.
- **Disk: `haiku-launch --disk <GiB> --no-patch-group` is the way to get a big root (#254, fixed
  2026-10-17; `--no-patch-group` keeps a build box out of the nightly AccountGuardian
  patch window, SOP §13.6).** It used to be a trap: a builder launched with a disk override
  booted healthy but was **unreachable**, because the first-boot userland
  `partition_grow` raced the network-gated `sshd`/SSM `launch_daemon` jobs. The grow
  is now sequenced before the network jobs by construction — it happens in the EFI
  loader, before the kernel mounts the boot volume — and that is boot-proven
  (verification plan T4, `develop/bfs-auto-grow-design.md`): `--disk 100` and
  `--disk 60` instances both reported the full size on **boot one** and were
  reachable on that same boot. Don't reboot to converge it.
- Native builders are provisioned with `haiku-provision-native-builder` (seeds the
  download shims and applies `haikuporter-cmake-policy-minimum.patch`), driven over
  SSM. Reap the builder after the run.

---

## TARGET-SPEC template

Copy this block when triaging a new failed port. Fill it as you go; once the port
builds, promote the resolved fix into the matching class table above.

```
# TARGET-SPEC: <port>-<version>
port:            <category>/<port>            # e.g. media-libs/opencc
version:         <version>
recipe path:     ports-tree | ISP  (check the <source-package>:: log line)
builder AMI:     <canonical ami-…>   instance: <c8g.4xlarge etc>   -j: 16

## 1. Failure signature (paste the exact fatal log line)
<log line>

## 2. Class (grep this playbook for the signature)
class:           <1-14 or NEW>
matched example: <port that failed the same way>

## 3. Root cause (one sentence — WHY, not what)
<…>

## 4. Fix (the recipe delta actually applied)
<BUILD_PREREQUIRES additions / BUILD() edit / checksum+seed / …>

## 5. Integrity + non-cut check
[ ] not a feature cut (or: cut justified + separately tracked)
[ ] (Class 12 only) tarball fetched, sha256 confirmed, extracted, version verified
[ ] built RC=0 AND .hpkg is non-empty with expected bin/ (Class 9 guard)

## 6. Evidence
built hpkg:      <name>-<ver>-<rev>-arm64.hpkg  (<size>)
harvested to:    s3://…/hpkg/arm64/
requeued:        build_state=queued  requeued_by=<…>
published?:      no  (built ≠ published — see §build_state)

## 7. If NOT fixed — why (for the maintainer)
[ ] dep unbuilt/unpublished in repo (name it)
[ ] source unreachable / egress-blocked
[ ] real source porting (BSD types, endian, ncurses, -Werror, …)
```

---

## Ports deferred as hard (not this playbook's quick-win classes)

For completeness, the wave PRs classified the residue so the next operator
doesn't re-triage it. These need more than a recipe one-liner:

- **Dep unbuilt/unpublished in the repo** (`UNRESOLVABLE`): the leaf dependency
  must be built and *published* first — e.g. neverball (`devel:libvorbis`), the
  xproto consumers (`devel:xproto`), the glib2/audiofile/libavcodec chains.
- **Real source porting:** BSD integer types (`u_int32_t`, nogravity), endianness
  (`BYTE_ORDER`, redis), ncurses `WINDOW` (retawq), `-Werror`/narrowing
  (sawteeth, yaml_cpp test files → `-DYAML_CPP_BUILD_TESTS=OFF`), dropped
  `libgcrypt-config` (libotr/gsasl → needs configure-macro porting).
- **Egress-blocked source** (Class 12 tail): Cloudflare challenge (speed_dreams),
  unreachable port (retro).
- **Arch has no code path (masquerades as a flag gate):** embree 3.12.2 — the
  `-msse2` Class-5 signature is real, but the only backend is x86 SIMD; NEON
  landed in embree 3.13, so this is a version bump + real port, not a one-liner.

---

## Small-class frontier status (#136)

The low-count auto-recoverable classes, and what clears on a **rebake +
re-wave** (recipe committed to the overlay, native `RC=0` still OWED — it needs
the builder AMI rebaked with these recipes and the ports re-waved):

| Class | Ports (count) | Recipe status | Clears on re-wave |
|---|---|---|---|
| 4 static/shared install | libtomcrypt, libtommath, libvterm (3) | committed (#277) | 3 |
| 5 x86 flags | nesalizer (committed #276); **embree deferred-hard** | 1 committed | 1 (embree deferred) |
| 6 config.guess arm64 | autoconf2.71 (committed #275); **haiku_format, keystone (this PR)** | 3 committed | 3 |
| 7 LTO no plugin | draco (committed #275); **unarr (this PR)** | 2 committed | 2 |
| 10 autotools aux | bonnie++ (committed #275); **screen (this PR)** | 2 committed | 2 |
| 11 optional install target | musicpc (committed #276) | committed | 1 |
| 13 hardcoded cross prefix | **freeimage (this PR)** | committed | 1 |

**13 of the 14 small-class ports clear on the next rebake+re-wave; embree (1) is
deferred-hard.** This PR adds the five new overlay recipes (classes 6, 7, 10, 13);
the rest were committed in the earlier wave PRs #275–#280.

---

## Secondary-blocker tail (#136 re-wave of classes [3,8,4,6,7,10,11,13])

The 2026-09-17 re-wave (`wd-triage-r1-*`) rebuilt the auto-recoverable backlog
with the class fixes applied. This section re-triages the **14 ports whose
recorded class fix took but that then failed on a *different*, secondary
blocker** — the whole point being to scope whether one more
systemic-fix→rebake→re-wave pass is worth it for the tail. Every row below is
measured against that port's own re-wave log (`s3://haiku-graviton-<acct>-<region>/logs/wd-triage-r1-*/<port>.log.gz`),
not inferred.

**Headline: the tail is mostly still cheap.** Of 14, one is a *false failure*
(already built), ~7 collapse into two new systemic-ish classes plus re-application
of existing classes 2/5 and a class-7 hardening, three are genuine per-recipe
source ports (two of them one-liners), one is a captured-log gap, and one CMake
FetchContent case needs a dep pre-seed. Only `nogravity` is genuinely hard. **One
more pass is worth it.**

### Port → prior class (fixed) → current blocker → proposed fix

| Port | Prior class (took) | Current blocker signature | Proposed fix | New class? |
|---|---|---|---|---|
| axel | 3 gettext | `runConfigure: Must specify optimization flags when overriding CFLAGS` — overlay's own `CFLAGS=-Wno-error runConfigure …` lacks `-O` | add `-O2`: `CFLAGS="-O2 -Wno-error"` | **NEW class 15** |
| dovecot | 3 gettext | same — overlay's `CFLAGS=-D_BSD_SOURCE runConfigure …` lacks `-O` | `CFLAGS="-O2 -D_BSD_SOURCE"` | **NEW class 15** |
| freegish | 8 build-type | `ld: multiple definition of 'fwrite2'/'fread2'` across TUs | build with `-fcommon` (GCC10 `-fno-common` default) | **NEW class 16** |
| libmirage | 8 build-type | `ld: multiple definition of 'crc32_d8018001_lut'/'crc16_1021_lut'/'ecma_130_scrambler_lut'` | `-fcommon` | **NEW class 16** |
| lensfun | 8 build-type | `c++: error: unrecognized command-line option '-msse'/'-msse2'` | **existing Class 5** — gate SSE flags to x86 (`cpuid.cpp` path) | no (class 5) |
| keystone | 6 config.guess | `CMake Error … Unable to find Python interpreter` (llvm/CMakeLists.txt:340) | **existing Class 2** — the overlay's `cmd:python` is commented out; declare it (or `-DPYTHON_EXECUTABLE`) | no (class 2) |
| unarr | 7 LTO (IPO=OFF) | **identical** `cc1: error: LTO support has not been enabled`, no hpkg | class-7 fix **insufficient**: `-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF` (a *cache default*) is overridden by an explicit per-target IPO property; harden by sed-ing `-flto` out / `-fno-lto` in `CMAKE_C_FLAGS`, then rebake-verify | no (class 7, harden) |
| libhangul | 3 gettext | `Makefile.am: error: required file './ChangeLog' not found` → automake fails | automake strict mode wants GNU boilerplate; `touch ChangeLog` (+NEWS/AUTHORS/README if demanded) or add `foreign` to `AM_INIT_AUTOMAKE` | sibling of class 10 |
| betterspades | 8 build-type | CMake `FetchContent_MakeAvailable` (src/CMakeLists.txt:11) tries a network fetch in the offline chroot | pre-seed the sub-dep as a package / `-DFETCHCONTENT_SOURCE_DIR_*=…` | **NEW class 17** |
| sawteeth | 8 build-type | `cc1plus: all warnings being treated as errors` (`-Wwrite-strings` on `new char[]`) | drop `-Werror` (`-Wno-error`/`-fpermissive`) — matches the deferred-hard note already in this playbook | per-recipe (known) |
| freeimage | 13 cross-prefix | bundled OpenEXR `Half/half.h`: `register` storage class → C++17 `-Wregister`, hard `Error 1` (old IlmImf also uses removed dynamic-exception specs) | build the bundled tree with `-std=gnu++14` (or `-Wno-register`) on the `make -f Makefile.gnu` line | per-recipe (C++17-on-old-code; theme-shares class 16) |
| nogravity | 8 build-type | compile error in `rlx32/src/_stub.cpp` (BSD integer types; `-Wwrite-strings`) | **deferred-hard** real source porting (BSD `u_int32_t`), already on the deferred list | no (deferred-hard) |
| cmake_haiku | 8 build-type | **none — already built.** Log shows `harvested cmake_haiku-git-4-arm64.hpkg` (14 465 B, real) and the hpkg is in `hpkg/arm64/`; DDB `build_state=failed` is a **false failure** (chunk-level `rc=1` from sibling ports, plus the benign headless `mimeset: application init failed` no-op) | fix the state record / publish; **no build needed** | no (false failure) |
| autoconf2.71 | 6 config.guess | reaches INSTALL (`make install-data-hook` / `install-info standards.info`), then `rc=2`; **the fatal line is truncated out of the captured snippet** | needs the full `nb-autoconf2.71.log` (builder-local, scratch VM — gone); re-run with full-log capture to classify | indeterminate |

### Proposed new classes (candidates for the class table)

> **Status (#488): all three landed.** Classes 15, 16 and 17 were reserved by this section
> in #309 and their *recipe* fixes shipped in #316, but the signatures were never encoded in
> `haiku-triage-failures` — so 20 + 13 + 3 backlog ports stayed UNMATCHED with a class
> already written for them. #488 encoded them and gave each a full section above:
> [15](#class-15-runconfigure-cflags-override-without-optimization-flags),
> [16](#class-16--fno-common-duplicate-symbols-at-link-time),
> [17](#class-17-cmake-fetchcontent-wants-the-network-at-configure-time). The three
> descriptions below are kept as the original derivation.


- **Class 15 — `runConfigure` requires an optimization flag when CFLAGS is
  overridden.** Haiku's `runConfigure` wrapper aborts with *"Must specify
  optimization flags when overriding CFLAGS"* whenever a recipe passes
  `CFLAGS=<non-empty>` without an `-O` level, because autotools' own default `-g
  -O2` is dropped once CFLAGS is set. **This is self-inflicted by the earlier
  fix waves:** the class-3/BSD overlays that add `CFLAGS=-Wno-error` or
  `CFLAGS=-D_BSD_SOURCE` before `runConfigure` regressed exactly here. Blast
  radius is larger than the two ports that surfaced it — `tar-1.35.recipe`
  (`CFLAGS="-D_BSD_SOURCE" … runConfigure`) is a **latent** third victim.
  *Rule:* any `CFLAGS=` passed to `runConfigure` must include `-O2` (cmake ports
  that `export CFLAGS` are unaffected — the wrapper guards `runConfigure` only,
  which is why `epoll_shim`'s bare `export CFLAGS=…` built fine). Grep the
  overlays for `CFLAGS=.*runConfigure` lacking `-O` before the next bake.
- **Class 16 — multiple definition (GCC ≥10 `-fno-common` default).** Old C that
  defines a global in a header without `extern` (tentative definitions) now
  collides at link: `ld: multiple definition of '<sym>'`. Fix: compile with
  `-fcommon`. freegish and libmirage both hit it; freeimage's bundled OpenEXR is
  the C++ cousin (C++17 removed `register`/dynamic-exception-specs) — same
  "modern default toolchain vs. old bundled source" theme, different flag
  (`-std=gnu++14`).
- **Class 17 — CMake `FetchContent`/`ExternalProject` network fetch in the
  offline chroot.** Distinct from Class 12 (that is the recipe's own
  `SOURCE_URI`); this is a *build-time sub-dependency* the upstream `CMakeLists`
  pulls at configure time, which the sandboxed chroot cannot reach. Fix by
  supplying the sub-dep as a real package dependency and pointing
  `FETCHCONTENT_SOURCE_DIR_<name>` at it, or vendoring it into the recipe.

### Campaign verdict (does another systemic pass pay off?)

| Bucket | Ports | Count |
|---|---|---|
| Already built (false failure) | cmake_haiku | 1 |
| New systemic class 15 (CFLAGS `-O2`) | axel, dovecot (+tar latent) | 2 |
| New class 16 (`-fcommon`) | freegish, libmirage | 2 |
| Existing class re-applied (5, 2) | lensfun, keystone | 2 |
| Class 7 hardening | unarr | 1 |
| Per-recipe, cheap | sawteeth (`-Werror`), freeimage (`-std=gnu++14`), libhangul (ChangeLog/`foreign`) | 3 |
| New class 17 (FetchContent), medium | betterspades | 1 |
| Deferred-hard real source | nogravity (BSD types) | 1 |
| Indeterminate (log truncated) | autoconf2.71 | 1 |

**≈11 of 14 are a cheap recipe edit or free (cmake_haiku is already built).** Two
clean new near-systemic classes (15, 16) plus re-applying classes 5/2 and a
class-7 hardening cover the bulk; three more are per-recipe one-liners.
`betterspades` needs a dep pre-seed (medium). Only `nogravity` is genuinely hard,
and `autoconf2.71` just needs a full-log re-capture to classify. **A second
systemic-fix → rebake → re-wave pass is worth running** — with the important
caveat that class 15 is a *regression the last wave introduced*, so the first
action is to grep every overlay for a `CFLAGS=`-to-`runConfigure` without `-O`
and fix them in bulk before rebaking.
