# Issue 1144 — gptfdisk 1.0.9-5 builds natively on DeBeOS and passes make-gpt-image-selftest

Box: i-0e5dcb8296905b978 (c8g.2xlarge), launched from the pinned builder AMI ami-01c56b0e3cee85419
(hrev59996), us-east-2. Driven over SSM and terminated after collection. **Nothing was published or
harvested**: the hpkg stayed in the box's `haikuports/packages/` and went away with the box.

1. **Build** (`20261215T193821Z_…_native-haikuporter-build.log`, `…_haikuporter.log`): I checked out
   15aa6b3045 (this PR's head), copied its `gptfdisk-1.0.9.recipe` and `.patchset` into the
   builder's ports tree (sha256 identical to the branch), and deleted the old `work-1.0.9`. The first
   haikuporter run stopped on `devel:libuuid` not installed; I installed it, `devel:libncursesw` and
   `devel:libpopt` from the DeBeOS repo. On the second run, all five patches apply, including
   *Haiku: give diskio-unix.cc a Haiku backend*, with CRLF hunks intact. haikuporter rc=0 gives
   **gptfdisk-1.0.9-5-arm64.hpkg** (334597 bytes).
2. **Source** (`20261215T194053Z_…_selftest-gptfdisk-1.0.9-5.log`): in the built `diskio-unix.cc`,
   `B_DEV_INVALID_IOCTL` appears only in the new comment (0 code lines). The `B_GET_GEOMETRY`
   branch is the -4 logic without the dead arm.
3. **Selftest**: `graviton/builder/make-gpt-image-selftest` from the same checkout, with the
   extracted (not installed) 1.0.9-5 `sgdisk` first on PATH, passes all 10 checks (rc 0). It uses the
   same script hashes as the 1.0.9-4 run in `graviton/evidence/1135/`.
4. **Real device**: `sgdisk -p /dev/disk/nvme/0/raw` reports the 20 GiB EBS root correctly. stderr is
   empty for both an image file and the device, so there is no behaviour change from -4.
