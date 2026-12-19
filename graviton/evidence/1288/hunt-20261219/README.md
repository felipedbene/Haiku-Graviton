# #1288 hunt, round 2 (2026-12-19)

Canonical AMI `ami-0729f8df76bc364e0` (trunk `75805cc9b2`), two c9g.metal-48xl boxes, us-east-2.
No serial session was attached during boots; `hunt1288-nocap` polls SSM only and attaches the serial
console (`haiku-kdl-continue`, `KDLC_ENTER=1`) only after a boot has had no SSM ping for 600 s.

Before the loop each box ran the 12-18 bake's part-B test set once (`box-long.sh`: pwjournal1303
15 x 2 GiB, readgap1275 modes 0-6 and 8, cacherace1279 unmapped, wiredtrunc1282 sem and mlock,
checkfs). The tools were rebuilt on a builder-AMI box and are byte-identical to the bake's
(`build-tools.log`). Both test sets were clean (`box*/test-set.long.txt`).

- `boxA-reboot/`: i-025f651aeb9ba6027, trigger `reboot-instances` only.
- `boxB-guest/`: i-01799357e61e49b18, trigger in-guest `sync; shutdown -r` over SSH only.

Each good boot is checked to be a new boot: the SSM shell's team id must drop across the trigger.

## Boots (02:00Z to 03:44Z)

| box | trigger | boots | hangs | good boots: trigger to SSM |
|---|---|---|---|---|
| A i-025f651aeb9ba6027 | `reboot-instances` | 13 | **1 (boot 3)** | 12, 264-318 s |
| B i-01799357e61e49b18 | in-guest `shutdown -r` | 19 | 0 | 19, 258-308 s |

After the hang, box A was force-stopped and started (SSM +25 s) and the loop went on. Every good boot was a new
boot (team id check) and its console had no SetupEnvironment line. The run stopped at the time budget (13 and
19 of the planned 40 boots); a third metal box could not be launched (`haiku-launch`: no matching subnet in any AZ offering c9g.metal-48xl).

## The hang (box A, boot 3)

`hang3.console.{1,2,3}.txt` end at `launch_daemon: env script "/system/boot/SetupEnvironment": timed out`,
like the 12-17 and 12-18 hangs, and no `devfs: scanned "power"` line appears. `hang3.kdl.txt` is the KDL capture
(`teams`, `threads`, lock holders, 77 stacks).

Deadlock between net_server and the user-session launch_daemon:

| thread | holds | waits for | where |
|---|---|---|---|
| 233 net_server | `modules rlock` (sModulesLock), `stack interface` rwlock (write) | its generic syscall to become unused (cvar) | `close` -> `put_stack_interface_module` (socket.cpp:88-95, KDEBUG-only unload) -> `put_module(stack)` (module.cpp:2301) -> `uninit_stack` -> `put_module(notifications)` -> `notifications_std_ops(B_MODULE_UNINIT)` (notifications.cpp:149) -> `unregister_generic_syscall` (syscalls.cpp:296-303) |
| 248 launch_daemon (session) | the generic syscall's use count, the `network` notification-service lock | `modules rlock` | `_user_generic_syscall` -> `net_notifications_control` -> `UpdateUserListener` -> `_AddListener` (takes the service's `network` lock, Notifications.cpp:456, and calls `FirstAdded` under it, l. 458) -> `NetNotificationService::FirstAdded` -> `get_module` (notifications.cpp:81, module.cpp:2237) |

What waits behind it:
- 236 power_daemon holds `device manager` and waits for `modules rlock` (`devfs_lookup` -> `scan_for_drivers_if_needed` -> `device_manager_probe` -> `_GetNextDriver` -> `get_module`). So the power scan never finishes, ENA is never probed and there is no network.
- 221 amazon-ssm-agent waits for `device manager` (`devfs_open` -> `Device::InitDevice`).
- 259 `date` is exiting: it holds the `teams` notification-service lock and waits for `network` (held by 248) in `DefaultUserNotificationService::EventOccurred` (Notifications.cpp:424), because every user notification service listens for `TEAM_REMOVED` on the `teams` service (Notifications.cpp:294, team.cpp:406). 269 `uname`, 267 `tr`, 266 `date`, 268 `sh` and 251 `sleep` wait for `teams` in `_user_exec` or `team_delete_team`, so no process can exec or exit. That is why SetupEnvironment times out.
- 220 debeos-cloudwatch, 223 cloud_init_lite and 238 remote_broker wait for the `stack interface` rwlock held by 233 (`socket()`).
- 216 `pl061 events` and 208 `acpi_task` are idle in their DPC wait. The ACPI/pl061 path (H1) is not involved.

Every boot loads and unloads the network stack tens of times (`register_domain`/`unregister_domain` lines, 31-55
`unregister_domain` per console, good or hung). The hang needs one unload to overlap the session launch_daemon's
first net-notification listener. Paths are under `src/system/kernel/` (`fs/socket.cpp`, `module.cpp`, `syscalls.cpp`, `events/Notifications.cpp`) and `src/add-ons/kernel/network/notifications/notifications.cpp`, at `992b9f497d`. Upstream has the same code and a TODO about this race (notifications.cpp:151-154),
and no fix (the last upstream change to notifications.cpp is 2021).
