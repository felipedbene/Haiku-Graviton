# Issue 1191 — c9g.large boots from the canonical AMI

Run: 20261215T192615Z (us-east-2, account 668984504585).

- Launched with `graviton/scripts/haiku-launch --type c9g.large` (this branch's script)
  from the canonical AMI **ami-08bc39d16d7704259** (haiku-oven-1797347619, tag
  `canonical=true`, source-commit d74163904511, hrev59996). Instance
  **i-06ab3c40b3ffc8d7c**, AZ us-east-2a, subnet-0f6d62f98eda8c2e8. See `*_launch.log`.
- CPU: `2 ARM Neoverse-V3` (Graviton5).
- **ENA on MSI-X**: the ITS maps DeviceID 0x2700 (ENA at 0000:27:00.0) and allocates 2 vectors;
  `ena: using MSI-X, management irq 1021, io irq 1022`; link up; DHCP lease
  10.129.5.88; first io interrupt delivered; the watchdog is running. There are **no reset
  lines** in the syslog or on the serial console. ifconfig: MTU 9001, 0 rx/tx errors. See `*_onbox.log`, `*_serial.log`.
- **SSM Online** within about 10 s of boot: AgentVersion 3.3.3270.0, PlatformName Haiku. See
  `*_ssm-describe.json`.
- The first `send-command`, issued right after the node first went Online, was refused
  with `InvalidInstanceId … not in a valid state`. A retry 60 s later succeeded. This is
  the usual SSM settle window after first registration, not a box fault.

This matches the `haiku-launch` comment on this branch (c9g.large is not a degraded
choice), so the comment stands. The box was terminated after collection.
