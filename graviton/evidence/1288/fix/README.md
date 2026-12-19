# #1288 fix acceptance (PR #1313)

Run 2026-12-19 04:05-06:31Z, us-east-2. Every box was launched from the canonical image `ami-0729f8df76bc364e0`
(trunk `75805cc9b2`, stock kernel sha256 `dfa5d4e9...`). No serial session was attached during the boots.
Every boot was triggered with `reboot-instances` by `graviton/scripts/hunt1288-nocap`, except where `guest` is noted.

- **Trunk kernel:** the image as baked.
- **Fixed kernel:** `75805cc9b2` plus this PR's two kernel commits, cherry-picked as `62c72bf417` and `78d123da13`.
  - Only `kernel_arm64` (sha256 `e5de9550...`) and `add-ons/kernel/network/notifications` (sha256 `e950f28f...`)
    change on the image.
  - `swap.sh` (driven by `doswap.sh`) repacks them into the box's `haiku.hpkg` and reboots.
  - `*/swap.txt` shows the stock and swapped hashes, and the hashes read back from `/boot/system` after the reboot.

## Per-boot signal: network stack loads

The review proposed counting `unregister_domain(..., 9, unix)` lines. That count is not a full-stack unload in
general. On the fixed kernel it is 1 on every boot, because the unix domain module also unloads on its own when its
last socket closes.

This run counts something else. `init_stack()` -> `init_device_interfaces()` prints
`network/stack: rxdiag-1 receive drop attribution active` once per stack load
(`src/add-ons/kernel/network/stack/device_interfaces.cpp:1302`). The stack is still loaded at the end of the boot,
so loads - 1 is the number of full unloads, and each unload is a window for the #1288 deadlock.

On trunk the two counts are equal: 9 and 9 in the 12-19 hang console, and equal on every trunk boot here.
`hunt1288-nocap` counts the load line in the lines after the boot's last `Welcome to kernel debugger output!` banner
(the 64 KiB console tail can still hold the previous boot). On metal the flood usually pushes that banner out of the
tail, so there the count is a lower bound.

## Results

| kernel | box | boots | stack loads per boot | hangs | SSM after trigger |
|---|---|---|---|---|---|
| trunk | `1288f-metalT` c9g.metal-48xl | launch + 10 reboots | launch 4; reboots 4, 12, 7, 10, 10, 4, 12, 5, 13, 12 (**every boot > 1**) | 0 | 255-308 s |
| fix | `1288f-metalF` c9g.metal-48xl | 1 after the swap + 21 | **1 on every boot** | 0 | 256-314 s |
| fix | `1288f-metalT` after the swap (`metalF2-fix`) | 1 after the swap + 12 | **1 on every boot** | 0 | 257-283 s |
| fix | `1288f-metalF3` c9g.metal-48xl, fresh box | 1 after the swap + 13 | **1 on every boot** | 0 | 256-312 s |
| fix | `1288f-large` c9g.large | 1 after the swap + 4 (2 `guest`) | **1 on every boot** | 0 | 70-139 s |

Metal total with the fix: 49 boots, every one with exactly 1 stack load and 0 hangs. 48 of them were confirmed as
new boots by the SSM shell's team id. `metalF3-fix` boot 10 is marked `OLD-BOOT` by that check, but SSM answered
257 s after the trigger, as it does on a real reboot. On c9g.large, `guest` boot 2 did not reboot the box
(`shutdown -r` over SSH), so it is not counted as a reboot.

**Mutation:** the same box (`1288f-metalT`) reloaded the stack 4-13 times on every trunk boot, and exactly once on
every boot after the fixed kernel was swapped in.

The trunk logs in `metalT-trunk/hunt.log` (boots 1-2) were written by an earlier draft of the counter, which counted
unix unregisters. Recounted from the consoles, the stack loads are 4 and 12.

## c9g.large smoke (fixed kernel, after the reboots)

- **SSH:** SSH through EICE worked.
- **ENA and DHCP:** `/dev/net/ena/0` is up, auto-configured, `10.129.10.231/22`, default route via `10.129.8.1`.
  `DHCP status = No error` (`large-fix/smoke.txt`).
- **checkfs:** `0 not allocated, 0 already set` (see the note below).
- **`netunload1288 60 4`:** `RESULT PASS: 60 s, sockets=26287945, no stall, syscall always present`. Each of the
  4 listeners ran about 920k add/remove rounds (`large-fix/netunload1288-fix.txt`).
  - The first build used a wrong `B_SYSCALL_INFO` value and reported `GONE` without ever adding a listener
    (`large-fix/netunload1288-badconst-and-checkfs.txt`). That is fixed in `6f1d5e3538`.

## Incidental: checkfs "10048 blocks could be freed" after the repack

- The trunk box showed `1 blocks could be freed` before the swap (`metalT-trunk/checkfs-trunk.txt`).
- Every box that ran `swap.sh` shows `10048` afterwards (`*/checkfs-fix.txt`, and `large-fix/smoke.txt`).
- 10048 blocks x 2 KiB is the size of the `haiku.hpkg` that `swap.sh` replaced with `mv` while packagefs had it
  open (20,573,350 bytes, about 10046 blocks plus its inode).
- So the blocks of the replaced file were never freed across the reboot. It comes from the test procedure, not from
  this PR's kernel change.
- Not filed. Earlier repack-based evidence shows the same number (`evidence/1275/acceptance-1292/large`).
