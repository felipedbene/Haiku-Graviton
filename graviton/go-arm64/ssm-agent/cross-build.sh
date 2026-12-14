#!/bin/sh
# cross-build.sh SRC BINDIR
#
# Cross-builds the eight amazon-ssm-agent binaries for haiku/arm64 from SRC, a
# pristine upstream checkout at the tag with ./amazon-ssm-agent-haiku-arm64.patch
# applied. The haiku/arm64 fork toolchain must be first on PATH (../README.md,
# "How to reproduce", step 1). The binaries and their SOURCE-MANIFEST land in
# BINDIR, ready for package/build-hpkg.sh.
#
# Agent version (#1177). At the upstream tag, VERSION and agent/version/version.go
# hold the placeholder 3.3.0.0. Upstream's release build regenerates version.go
# from VERSION with agent/version/versiongenerator; a plain `go build` of the tree
# ships the placeholder, and the agent reports AgentVersion 3.3.0.0 to SSM. So this
# script takes the upstream version from package/amazon_ssm_agent.PackageInfo (the
# one place it is declared: `version 3.3.3270.0-9` -> 3.3.3270.0), writes it to
# VERSION, runs the upstream generator, and refuses to build if version.go then
# says anything else. It also refuses to hand over binaries that do not carry the
# version string. build-hpkg.sh checks the built agent again on the Haiku box.
set -eu

[ $# -eq 2 ] || { echo "usage: cross-build.sh SRC BINDIR" >&2; exit 2; }
SRC="$(cd "$1" && pwd)"
mkdir -p "$2"
BINDIR="$(cd "$2" && pwd)"
HERE="$(cd "$(dirname "$0")" && pwd)"
PKGINFO="$HERE/package/amazon_ssm_agent.PackageInfo"

# Same parse as build-hpkg.sh: the first `version` line, CR and quotes dropped.
PKGINFO_VERSION="$(awk '/^[ \t]*version([ \t]|$)/ { sub(/^[ \t]*version/, ""); gsub(/[ \t\r"]/, ""); print; exit }' "$PKGINFO")"
TAG="${PKGINFO_VERSION%-*}"
case "$TAG" in
"" | *[!0-9.]* | .* | *. | *..*)
	echo "cross-build.sh: cannot take an upstream version from '$PKGINFO_VERSION' in $PKGINFO" >&2
	exit 1 ;;
esac

[ -f "$SRC/agent/version/versiongenerator/version-gen.go" ] || {
	echo "cross-build.sh: $SRC is not an amazon-ssm-agent tree (no versiongenerator)" >&2
	exit 1
}

echo "== agent version $TAG (from $PKGINFO_VERSION) =="
printf '%s' "$TAG" > "$SRC/VERSION"
# The generator is a host program: build it for the host, not haiku/arm64.
(cd "$SRC" && GOOS= GOARCH= CGO_ENABLED=0 GOFLAGS=-mod=vendor GOTOOLCHAIN=local \
	go run agent/version/versiongenerator/version-gen.go)
echo
GOT="$(sed -n 's/^const Version = "\(.*\)"$/\1/p' "$SRC/agent/version/version.go")"
if [ "$GOT" != "$TAG" ]; then
	echo "cross-build.sh: agent/version/version.go says '$GOT' after the generator, expected '$TAG'" >&2
	exit 1
fi

export GOOS=haiku GOARCH=arm64 CGO_ENABLED=0 GOTOOLCHAIN=local GOFLAGS=-mod=vendor
B() { out=$1; shift; (cd "$SRC" && go build -ldflags "-s -w" -trimpath -o "$BINDIR/$out" "$@"); }
B amazon-ssm-agent    core/agent.go core/agent_unix.go core/agent_parser.go
B ssm-agent-worker    agent/agent.go agent/agent_unix.go agent/agent_parser.go
B updater             agent/update/updater/updater.go agent/update/updater/updater_unix.go
B ssm-cli             agent/cli-main/cli-main.go
B ssm-document-worker agent/framework/processor/executer/outofproc/worker/main.go
B ssm-session-logger  agent/session/logging/main.go
B ssm-session-worker  agent/framework/processor/executer/outofproc/sessionworker/main.go
B ssm-setup-cli       agent/setupcli/setupcli.go

# amazon-ssm-agent prints the version (`-version`) and ssm-agent-worker reports it
# to SSM (UpdateInstanceInformation AgentVersion). Both must carry it.
for b in amazon-ssm-agent ssm-agent-worker; do
	grep -qaF "$TAG" "$BINDIR/$b" || {
		echo "cross-build.sh: $BINDIR/$b does not contain the version string $TAG" >&2
		exit 1
	}
done

sh "$HERE/../../scripts/hpkg-source-manifest" amazon_ssm_agent > "$BINDIR/SOURCE-MANIFEST"
echo "== built 8 binaries for $TAG in $BINDIR =="
