"""Start a build command on the builder over SSM RunCommand.

  build.handler -> runs `haiku-nativebuild <pkg>` for event["pkg"]

haiku-nativebuild harvests the built hpkgs to s3://<bucket>/hpkg/arm64/; the wave
then publishes them incrementally in a separate CodeBuild step (see the
RepoPublish project in ops-stack.ts). Publishing is NOT done from here: the Haiku
builder cannot run the Linux `package_repo` host tool or bulk-sync the full repo
pool, both of which the incremental haiku-repo-add needs.

Input : {instance_id, bucket, region?, run_id?, pkg}
Output: adds {command_id}.

LOG HANDLING (why a wrapper, not SSM OutputS3): SSM's native OutputS3 writes the
full log UNCOMPRESSED, and get-command-invocation truncates the inline copy at
24 KB -- unreliable for a multi-MB haikuporter log. Instead a tiny POSIX wrapper
runs the command, **gzips the full log and uploads it via the on-instance S3
client** (see S3_CLIENTS), and prints only a compact one-line verdict to stdout:

    VERDICT=<OK|UNRESOLVABLE|FAIL|...> RC=<n> LOG=s3://<bucket>/logs/<run>/<name>.log.gz

That verdict is a few dozen bytes, so the inline StandardOutputContent poll_ssm
reads is always complete. We deliberately do NOT set OutputS3BucketName (stdout
is now tiny). boto3 send_command takes a JSON command list, so the multi-line
script is passed as-is -- none of the CLI-shorthand comma-mangling that
graviton/scripts/ssm-run works around applies here.
"""
import os
import re
import boto3

NATIVEBUILD = os.environ.get("NATIVEBUILD_PATH", "/boot/home/haiku-nativebuild")
# The builder-side S3 client, RESOLVED ON THE BOX, never one hard-coded path (issue
# 867). This used to be the single default /boot/system/bin/debeos-ssm-agent, which
# no deployed stack overrides. That is the interim custom agent, the only one with an
# `s3 cp` verb, and issue #302 replaced it with the real amazon-ssm-agent. The real
# agent's package (graviton/go-arm64/ssm-agent/package/) installs
# /boot/system/bin/amazon-ssm-agent plus the ssm-* workers and has NO S3 verbs, so on
# a builder baked from a current canonical the old path is simply absent and every
# build died with `debeos-ssm-agent: No such file or directory`.
#
# Two layouts carry a client with the `s3 cp <src> <dst>` verb this wrapper uses:
# aws (the official aws-cli v2 from the #1190 `aws_cli` hpkg, which replaced the
# retired native Go S3 client) and, for September-era builder AMIs, the interim
# debeos-ssm-agent. Both are checked explicitly, in the same order haiku-nativebuild
# and haiku-provision-native-builder resolve theirs. If neither exists the wrapper
# refuses before touching anything (VERDICT=NOS3CLIENT), because haiku-nativebuild
# harvests through the same client and a build there could only produce hpkgs that
# never reach the pool. Space-separated; overridable only so the tests can point it
# at stubs.
S3_CLIENTS = os.environ.get(
    "S3_CLIENT_CANDIDATES",
    "/boot/system/bin/aws /boot/system/bin/debeos-ssm-agent").split()
# Shell reference to the client the wrapper resolved; every S3 call below uses it.
AGENT = '"$S3C"'
NO_S3_CLIENT_RC = 4
# Issue 867: an S3 transfer the build depends on (an overlay file) failed, so the
# build was skipped. Distinct from 3 (stale driver), 4 (no client) and 9 (capacity).
TRANSFER_RC = 5
# The LOG= value when the log itself could not be uploaded. The verdict still
# describes the build; this only says there is no log to fetch, instead of naming
# an S3 key that was never written. poll_ssm records it as log_url=upload-failed.
LOG_UPLOAD_FAILED = "UPLOAD_FAILED"
HP_TREE = os.environ.get("HP_TREE", "/boot/home/haikuports")
OVERLAY_PREFIX = os.environ.get("OVERLAY_PREFIX", "debeos-overlay")
# Version of graviton/scripts/haiku-nativebuild this deployment was built against.
# The ops stack reads NATIVEBUILD_VERSION out of the tree's driver at synth time and
# sets it here (see ops-stack.ts). Empty only in a stale/local deploy that predates
# #506 -- in which case _refresh_and_assert degrades to a no-op refresh (see there).
NATIVEBUILD_VERSION = os.environ.get("NATIVEBUILD_VERSION", "")
DRIVER_KEY = os.environ.get("NATIVEBUILD_S3_KEY", "bake-scripts/haiku-nativebuild")


def _refresh_and_assert(bucket, version):
    """#506: stage the CURRENT driver onto the builder and REFUSE to build a stale one.

    `run_ssm.build` sends a command that runs /boot/home/haiku-nativebuild -- but that
    file is whatever the (possibly months-old) builder AMI baked. A driver fix could not
    reach a wave without a full rebake, and NOTHING said so: the wave would silently
    re-run the old driver and report a confident, wrong answer (this is exactly the
    checks-that-stopped-checking failure class). So before every build we:

      1. `s3 cp` the driver from s3://<bucket>/<DRIVER_KEY> over NATIVEBUILD, and
      2. assert the staged copy carries NATIVEBUILD_VERSION="<version>" -- the version
         the deployed Lambda was built against. On mismatch we set STALE=1 (the wrapper
         turns that into VERDICT=FAIL RC=3 with a diagnostic log) instead of building,
         so the wave fails LOUDLY rather than testing stale code.

    Emits shell that writes into "$LOG" (set by _wrapper) and sets STALE. If `version`
    is empty (pre-#506 env), it still refreshes from S3 but cannot assert -- it says so
    in the log rather than silently trusting whatever is on the box."""
    src = f"s3://{bucket}/{DRIVER_KEY}"
    lines = [
        f'echo "#506 staging driver from {src}" >> "$LOG"',
        f'{AGENT} s3 cp "{src}" {NATIVEBUILD} >> "$LOG" 2>&1 || '
        f'echo "#506 WARNING: could not refresh driver from {src}" >> "$LOG"',
        f'chmod +x {NATIVEBUILD} 2>/dev/null || true',
    ]
    if version:
        lines += [
            f'if grep -q \'NATIVEBUILD_VERSION="{version}"\' {NATIVEBUILD} 2>/dev/null; then',
            f'  echo "#506 driver OK: {NATIVEBUILD} is NATIVEBUILD_VERSION={version}" >> "$LOG"',
            'else',
            '  STALE=1',
            f'  GOT=$(grep -m1 "NATIVEBUILD_VERSION=" {NATIVEBUILD} 2>/dev/null || true)',
            f'  echo "#506 STALE DRIVER: {NATIVEBUILD} is not NATIVEBUILD_VERSION={version}" >> "$LOG"',
            '  echo "  found instead: ${GOT:-<no NATIVEBUILD_VERSION marker>}" >> "$LOG"',
            '  echo "  REFUSING TO BUILD -- a wave must not silently test a stale driver." >> "$LOG"',
            f'  echo "  Republish the current driver to {src} (graviton/scripts/haiku-publish-driver)" >> "$LOG"',
            '  echo "  and redeploy the ops stack so this Lambda carries the new version." >> "$LOG"',
            'fi',
        ]
    else:
        lines += [
            f'echo "#506 WARNING: NATIVEBUILD_VERSION not set in this deployment -- '
            f'refreshed the driver but CANNOT assert it is current." >> "$LOG"',
        ]
    return "\n".join(lines) + "\n"


def _overlay_stage(pkg, bucket):
    """Emit shell that stages the DeBeOS overlay recipe(s)+patchset(s) for `pkg`
    into the builder's ports tree BEFORE building -- so a committed recipe bump
    actually reaches the build (persistence), instead of a hand-stage that dies
    with the builder. The agent's single-file `s3 cp` can't glob, so we list the
    overlay here (boto3) and emit an explicit cp per file; the tree's port dir is
    found by name (category-agnostic)."""
    s3 = boto3.client("s3")
    pat = re.compile(rf"^{re.escape(pkg)}[-_].*\.(recipe|patchset)$")
    files = []
    paginator = s3.get_paginator("list_objects_v2")
    for page in paginator.paginate(Bucket=bucket, Prefix=f"{OVERLAY_PREFIX}/"):
        for o in page.get("Contents", []):
            base = o["Key"].rsplit("/", 1)[-1]
            if pat.match(base):
                files.append((o["Key"], base))
    if not files:
        return ""
    # Issue 837: HaikuPorts dirs hyphenate what package names underscore (dfu_util
    # lives in app-mobilephone/dfu-util/), so a dir-name match alone misses them and
    # the build silently runs the stock recipe. Locate the dir the way the tree names
    # things -- by the port's own <pkg>-<version>.recipe, whose basename keeps the
    # underscore -- and fall back to the dir name in either spelling.
    names = f"-name {pkg}"
    if "_" in pkg:
        names = f"\\( {names} -o -name {pkg.replace('_', '-')} \\)"
    lines = [f'R=$(find {HP_TREE} -mindepth 3 -maxdepth 3 -type f -name "{pkg}-*.recipe" '
             f'-not -path "*/work-*" | head -1)',
             'if [ -n "$R" ]; then D=$(dirname "$R"); else '
             f'D=$(find {HP_TREE} -mindepth 2 -maxdepth 2 -type d {names} | head -1); fi',
             'if [ -n "$D" ]; then mkdir -p "$D/patches"',
             f'echo "overlay: staging {pkg} into $D" >> "$LOG"']
    for key, base in files:
        dest = '"$D/patches/"' if base.endswith(".patchset") else '"$D/"'
        # Issue 867: a failed transfer used to be `|| true`, so the build went on
        # with the stock (or a half-staged) recipe and reported a result about code
        # the overlay never reached. Now it sets XFER=1, which skips the build and
        # yields VERDICT=TRANSFER -- loud, and not charged to the port.
        src = f"s3://{bucket}/{key}"
        lines.append(f'if ! {AGENT} s3 cp "{src}" {dest}{base} >> "$LOG" 2>&1; then XFER=1; '
                     f'echo "overlay: FATAL could not stage {src} (issue 867)" >> "$LOG"; '
                     f'echo "#867 S3 TRANSFER FAILED: overlay {src}" >&2; fi')
    lines += ['else',
              f'echo "overlay: WARNING no port dir for {pkg} under {HP_TREE} -- '
              f'overlay NOT staged, building the stock recipe" >> "$LOG"',
              'fi']
    return "\n".join(lines) + "\n"


def _resolve_s3_client(bucket):
    """Emit shell that sets S3C to the first S3_CLIENTS entry that is executable, or
    refuses the whole command (issue 867).

    The refusal is its own verdict, NOS3CLIENT, not FAIL: no S3 client is a fact
    about the BUILDER IMAGE, not the package -- nothing was staged or built -- so
    poll_ssm names it `no-s3-client` and record.py re-queues the row without counting
    an attempt, exactly as it does for a stale driver (845). It is loud on every
    channel that still works without S3: the diagnostic goes to stderr (SSM's
    StandardErrorContent) and the verdict line says LOG=none, because there is no
    client to upload a log with."""
    cands = " ".join(S3_CLIENTS)
    return f"""S3C=""
for _c in {cands}; do
if [ -x "$_c" ]; then S3C="$_c"; break; fi
done
if [ -z "$S3C" ]; then
echo "#867 NO S3 CLIENT on this builder: none of [{cands}] is executable." >&2
echo "  The image carries only amazon-ssm-agent, which has no s3 verbs, so the driver" >&2
echo "  cannot be staged and built hpkgs could not be harvested to s3://{bucket}/." >&2
echo "  REFUSING TO BUILD. Bake the builder with the aws_cli hpkg, or point" >&2
echo "  /haiku-graviton/builder-ami-id at an AMI that has one of the clients above." >&2
echo "VERDICT=NOS3CLIENT RC={NO_S3_CLIENT_RC} LOG=none"
exit {NO_S3_CLIENT_RC}
fi
echo "#867 S3 client: $S3C" >> "$LOG"
"""


def _wrapper(cmd, bucket, run_id, name, ok_grep, refresh="", prelude=""):
    """POSIX-sh: refresh+assert the driver (#506), optional prelude (overlay staging),
    then run cmd, classify, gzip+upload the full log, echo the compact verdict.

    The driver refresh runs FIRST and writes into "$LOG"; if it finds a stale driver it
    sets STALE=1 and we skip the build, emitting VERDICT=STALE RC=3 -- the refusal is
    loud (a stale run can never pass silently), but it is its OWN verdict, not FAIL.
    Nothing was built, so it is not a fact about the package: issue 845 saw 95 of 96
    ports charged an attempt for one un-republished driver, 63 of them quarantined as
    `needs_human`/`repeated-failure` for a build that never ran. poll_ssm classifies
    STALE as `stale-driver` and record.py re-queues it with no attempt counted.

    VERDICT=CAPACITY (issue 769) means the builder ran out of disk, which is not a fact
    about the package. It is classified by GREP rather than by the driver's rc, for the
    same reason OK is: the driver's exit code is the one thing on this path that a stale
    or hand-edited copy can get wrong, whereas the banner is printed by the code that
    made the finding. And it is tested BEFORE the ok_grep on purpose -- a multi-port run
    that built its first port and then hit the wall has both `<pkg>: BUILD_OK` and the
    abort banner in one log, and the run is not OK.

    VERDICT=TRANSFER (issue 867) means an overlay file could not be staged, so the build
    was skipped rather than run against the stock recipe; like STALE it is a fact about
    the infrastructure, re-queued with no attempt counted. A failed LOG upload does not
    change the verdict -- the build result is still real -- but the line then says
    LOG=UPLOAD_FAILED and the transfer error goes to stderr, instead of pointing at a
    key that does not exist."""
    # The builder's tools default their bucket and region to the home region's
    # names; hand them this wave's values so a builder launched in another region
    # harvests to (and signs for) its own region's work bucket.
    region = os.environ.get("AWS_REGION", "")
    region_env = f"export AWS_REGION='{region}' AWS_DEFAULT_REGION='{region}'\n" if region else ""
    return f"""set -u
export HAIKU_GRAVITON_BUCKET='{bucket}'
{region_env}LOG=/tmp/{name}.$$.log
: > "$LOG"
STALE=0
XFER=0
{_resolve_s3_client(bucket)}{refresh}{prelude}if [ "$STALE" = 1 ]; then
RC=3
elif [ "$XFER" = 1 ]; then
RC={TRANSFER_RC}
else
{cmd} >> "$LOG" 2>&1
RC=$?
fi
if [ "$STALE" = 1 ]; then V=STALE
elif [ "$XFER" = 1 ]; then V=TRANSFER
elif grep -qE "CAPACITY ABORT|CAPACITY_ABORT|BUILD_ABORTED_ENOSPC" "$LOG"; then V=CAPACITY
elif grep -q {ok_grep} "$LOG"; then V=OK
elif grep -q UNRESOLVABLE "$LOG"; then V=UNRESOLVABLE
else V=FAIL; fi
KEY=logs/{run_id}/{name}.log.gz
gzip -9 -c "$LOG" > "$LOG.gz" 2>/dev/null || cp "$LOG" "$LOG.gz"
if {AGENT} s3 cp "$LOG.gz" "s3://{bucket}/$KEY" > "$LOG.up" 2>&1; then
LOGREF="s3://{bucket}/$KEY"
else
echo "#867 LOG UPLOAD FAILED to s3://{bucket}/$KEY:" >&2
cat "$LOG.up" >&2
LOGREF={LOG_UPLOAD_FAILED}
fi
echo "VERDICT=$V RC=$RC LOG=$LOGREF"
exit $RC
"""


def _send(instance_id, script, timeout):
    ssm = boto3.client("ssm")
    resp = ssm.send_command(
        InstanceIds=[instance_id],
        DocumentName="AWS-RunShellScript",
        Parameters={"commands": [script], "executionTimeout": [str(timeout)]},
    )
    return resp["Command"]["CommandId"]


def _bucket(event):
    return event.get("bucket") or os.environ["WORK_BUCKET"]


def build(event, context):
    pkg = event["pkg"]
    run_id = event.get("run_id", context.aws_request_id)
    bucket = _bucket(event)
    # #506: refresh+assert the driver FIRST (cannot be skipped -- it lives in the only
    # path that runs the build), then stage the overlay for persistence.
    version = event.get("nativebuild_version", NATIVEBUILD_VERSION)
    refresh = _refresh_and_assert(bucket, version)
    prelude = _overlay_stage(pkg, bucket)   # persistence: stage overlay first
    script = _wrapper(f"{NATIVEBUILD} {pkg}", bucket, run_id, pkg,
                      ok_grep=f'"^{pkg}: BUILD_OK"', refresh=refresh, prelude=prelude)
    event["command_id"] = _send(event["instance_id"], script,
                                int(event.get("build_timeout", 21600)))
    return event
