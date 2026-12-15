# #1207: free and re-allocate after the vector has moved off collection 0 (PR #1213)

c9g.metal-48xl i-03ad98e8b1e9f310c, us-east-2, 2026-12-15. This box has 6 ITSes and 192 collections per ITS. The ENA is DeviceID 0x400 on ITS id 4, and its io vector is 1022. The builds, AMI and cleanup are described in `../1210/README.md`.

The review asked for the ENA io vector on a CPU above 128 and then a free / re-allocate with traffic. The IRQ rebalancer did not move it: 12 rounds of 8 parallel 32 MB S3 downloads, and the io IRQ load never reached the 20% `kLowLoad` threshold. #1206 saw the same, and one of its two boxes moved the vector while the other did not.

So the move is forced with a test-only `ena_fault irqcpu <cpu>` ioctl (`irqcpu-test-only.patch`), which is not part of the PR. It calls `assign_io_interrupt_to_cpu()`, the same entry point the rebalancer uses, so the ITS sees an ordinary MOVI. The `interrupts: rebalanced vector 1022 from CPU 5 to CPU 150` line in the logs is printed by that function.

Each run does the same steps:

1. Move the io vector.
2. Download 3 × 32 MB while `ena_fault stats` samples the io interrupt count.
3. Run `ena_fault 1`. The watchdog reset unconfigures MSI-X, which calls `GICv3ITS::FreeVectors` (DISCARD, then INVALL of every collection). The bring-up then calls `AllocateVectors` again.
4. Download 3 × 32 MB again.

| run | kernel | move | io interrupts while moved | freed / allocated | reset | after the reset |
|---|---|---|---|---|---|---|
| `*_pr1213-9c1ccc679c_move150-*` | head | CPU 5 → 150 | 3 downloads OK (stats sampled outside the transfer) | 184 / 161 us | 1156 ms | 3 × 32 MB OK |
| `*_pr1213-9c1ccc679c_move170-*` | head | CPU 7 → 170 | 41842 (5230/s) during the downloads | 195 / 203 us | 1189 ms | 13173 io interrupts, 3 × 32 MB OK |
| `*_trunkab-bf97d20ca6_move170-*` | trunk `bf97d20ca6` | CPU 5 → 170 | 15494 (1937/s) | 4 / 6 us | 1199 ms | 13690 io interrupts, 3 × 32 MB OK |

The current boot's syslog has zero `command queue stalled`, `timed out waiting`, `no further commands`, or `could not be discarded` lines on either kernel. The boxchecks are in `../1210/`.

Trunk also delivers after the reset here. The stale entry trunk leaves behind (#1207) would only show if a later MAPTI reused the same LPI on the collection that was never invalidated, and that is a property-cache timing window this test cannot force. The host selftest (`graviton/scripts/haiku-its-selftest`) checks the architectural rule directly: every collection gets an INVALL. What the hardware runs show is that the head path works on real GICv4.1 hardware, costs about 200 us per free or allocate on a 192-collection ITS, and leaves nothing stalled.
