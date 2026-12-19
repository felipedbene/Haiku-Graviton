# #1288 fix acceptance (PR #1313) -- PARTIAL, stopped when AWS credentials expired

Boxes (us-east-2, canonical `ami-0729f8df76bc364e0`, trunk `75805cc9b2`, stock kernel sha256 `dfa5d4e9...`):
- `1288f-metalT` `i-08793cd4a5c783c1a` c9g.metal-48xl, trunk kernel.
- `1288f-metalF` `i-07b99d2e2e1b352a8` c9g.metal-48xl, fixed kernel.
- `1288f-large` `i-09fff8722c5823701` c9g.large, fixed kernel.

Fixed kernel: `75805cc9b2` plus this PR's two kernel commits (cherry-picked as `62c72bf417`, `78d123da13`), so the kernel and
`network/notifications` are the only changes on the image. `swap.sh` repacks them into the box's `haiku.hpkg`
(`*/swap.txt`: kernel `e5de9550...`, notifications `e950f28f...`; after the reboot `/boot/system/kernel_arm64`
read back as `e5de9550...` on both fix boxes).

## Per-boot signal: network stack loads
`init_device_interfaces()` prints `network/stack: rxdiag-1 receive drop attribution active` once per
`init_stack()`, so loads - 1 = full stack unloads in a boot. `hunt1288-nocap` counts it after the boot's last
`Welcome to kernel debugger output!` banner. `unregister_domain(..., 9, unix)` is NOT a reliable unload count:
the fixed kernel shows 1 per boot because the unix domain module unloads on its own when its last socket closes.

| box | boot | stack loads | unix unregisters | SSM |
|---|---|---|---|---|
| metalT (trunk) | launch | 4 (tail, lower bound) | 4 | yes |
| metalT (trunk) | reboot 1 | 4 | 4 | +267 s |
| metalT (trunk) | reboot 2 | 12 | 12 | +276 s |
| metalF (fix) | first boot after swap | **1** | 1 | yes |
| large (fix) | first boot after swap | **1** (counted from line 492) | 1 | yes |
| 12-19 hang (`hang3.console.3.txt`, trunk) | - | 9 | 9 | hung |

The hunt logs of trunk boots 1-2 (`metalT-trunk/hunt.log`) were written by an earlier draft of the counter
that counted unix unregisters; the table above is recounted from the saved consoles.
