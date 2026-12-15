# #1211 evidence: net.Interfaces on haiku/arm64

Canonical `i-05f22e4675b181606` (c8g.large, `ami-0883fe98dbcfd649d`, hrev59996),
2026-12-15. Toolchain: the box's `golang-1.26.1-2` GOROOT copied to
`/boot/home/goroot`, with patch `0006`'s four files dropped in (Go rebuilds std
from GOROOT source). A clean checkout of korli/go `go1.26.1-haiku1` takes
`0001`–`0006` with `git apply`.

## Before (stock `golang-1.26.1-2`)

    Interfaces err: <nil>
    InterfaceAddrs: [] <nil>

## After (`0006`)

    1 "loop" mtu=65536 hw= flags=up|loopback|running addrs=[127.0.0.1/8 ::1/128] err=<nil>
    2 "/dev/net/ena/0" mtu=9001 hw=02:ff:d9:3a:02:dd flags=up|broadcast|running addrs=[10.129.4.69/22] err=<nil>
    InterfaceAddrs: [127.0.0.1/8 10.129.4.69/22 ::1/128] <nil>
    ByIndex: &{2 9001 /dev/net/ena/0 02:ff:d9:3a:02:dd up|broadcast|running} <nil>
    ByName:  &{2 9001 /dev/net/ena/0 02:ff:d9:3a:02:dd up|broadcast|running} <nil>

`ifconfig -a` on the same box:

    loop            inet addr: 127.0.0.1, Mask: 255.0.0.0 / inet6 addr: ::1, Prefix Length: 128
                    MTU: 65536, up loopback link
    /dev/net/ena/0  Hardware type: Ethernet, Address: 02:ff:d9:3a:02:dd
                    inet addr: 10.129.4.69, Bcast: 10.129.7.255, Mask: 255.255.252.0
                    MTU: 9001, up broadcast link auto-configured

The link address layout was read off the wire: the AF_LINK record for
`/dev/net/ena/0` is `22 04 .. .. 02 00 00 00 06 0e 06 00` then the 14-byte name
then `02 ff d9 3a 02 dd` (sdl_len 34, AF_LINK, index 2, type 6, nlen 14, alen 6;
data at offset 12).

## go test

    go test -count=1 -run 'Interface|PointToPoint' -v net
    --- PASS: TestInterfacesHaiku
    --- PASS: TestInterfaces
    --- PASS: TestInterfaceAddrs
    --- PASS: TestInterfaceUnicastAddrs
    --- PASS: TestInterfaceMulticastAddrs
    ok  net 0.017s

Whole package, `go test -short -timeout 400s -skip 'TestFileCloseRace|TestWriteToTimeout' net`,
stock vs patched on the same box:

| | pass | fail | skip | then hangs in |
|---|---|---|---|---|
| stock `golang-1.26.1-2` | 219 | 1 (`TestBuffers_WriteTo`) | 48 | `TestCloseRead/tcp` |
| with `0006` | 220 | 1 (`TestBuffers_WriteTo`) | 48 | `TestCloseRead/tcp` |

The one extra pass is `TestInterfacesHaiku`. `TestFileCloseRace` and
`TestWriteToTimeout` hang on stock too (`TestFileCloseRace`: 60 s timeout on
stock). Those are pre-existing and not about interfaces.

Other platforms still build `net` with this change: linux/amd64, darwin/arm64,
windows/amd64, js/wasm.

## Rebuild chain (#1217)

Builder `i-0e28e8943fa5994da` (c8g.4xlarge, builder AMI `ami-01c56b0e3cee85419`),
2026-12-15, from PR branch `fix/1211-net-interfaces` at `1acb9d2`. Artifacts in
`/boot/home/out1217/` on the box.

| hpkg | sha256 | stamped digest = tree |
|---|---|---|
| `golang-1.26.1-3-arm64.hpkg` (121,887,415 B) | `265ad40e50126f1a5a0ec450a214f8fae421558194d4c62e0c3f49c7adbfddf9` | `sha256:b7e97573…251f` ok |
| `amazon_ssm_agent-3.3.3270.0-10-arm64.hpkg` (36,907,960 B) | `5e4d71449c02885ce38dc63c1a42095d0e85cb19cefbc1ad830c7852b724de80` | `sha256:3697f618…7922` ok |
| `debeos_aws-0.2.1-2-arm64.hpkg` (3,561,095 B) | `0d1de4bbea01fa8dfa55837150e6829389e35cca91facf814d4095952b17dc83` | `sha256:77b58874…23ae` ok |

`haiku-hpkg-provenance check-pool` against this tree: `ok` for golang and
amazon_ssm_agent.

**Toolchain.** Built natively on the box, not on a Linux cross-host: the
artifacts must be packaged on Haiku, and they had no other way onto it.
korli/go `go1.26.1-haiku1` + `0001`–`0006`, `GOMAXPROCS=4
GOROOT_BOOTSTRAP=/boot/system/develop/lib/go ./make.bash`, then `go install std
cmd` (as the cross path does), `stage-goroot.sh`, `build-hpkg-golang.sh`.
Without `GOMAXPROCS=4`, make.bash died twice with a bare `exit status 255`
from `asm`/`compile` (a crash under load; not investigated here). The native
`bin/go` is not byte-identical to a linux/amd64 cross-build of the same tree:
make.bash builds `cmd/` with `-trimpath -gcflags=cmd/...=-dwarf=false`, a
plain cross `go install` does not (`go version -m`).

**SSM agent.** `ssm-agent/cross-build.sh` run natively with `golang-1.26.1-3`
gives the same 8 binaries, byte for byte, as a linux/amd64 cross-build with the
`0006` toolchain (e.g. `amazon-ssm-agent` `acd5e323…7e87`, `SOURCE-MANIFEST`
`3697f618…7922` on both).

**On the builder after install** (`golang-1.26.1-3`, `amazon_ssm_agent-…-10`,
`debeos_aws-0.2.1-2` in `/boot/system/packages`):

    go version go1.26.1 haiku/arm64
    1 loop 65536  up|loopback|running [127.0.0.1/8 ::1/128]
    2 /dev/net/ena/0 9001 06:ff:cb:61:43:4f up|broadcast|running [10.129.11.248/22]
    debeos-aws 0.2.1
    SSM Agent version: 3.3.3270.0

After `launch_roster restart x-vnd.debeos-amazon-ssm-agent`: SSM `Online`,
AgentVersion `3.3.3270.0`, IPAddress `10.129.11.248`, and Run Command works
(`ssm-run` Success).
