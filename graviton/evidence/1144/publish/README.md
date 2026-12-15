# Issue 1144 — gptfdisk 1.0.9-5 published to green

1. **Build from merged trunk** (`20261215T203246Z_…_native-build-trunk-848cdc28ae.log`): commit 848cdc28aebb, which
   contains #1243 (b74ae6f0be). Built on the builder AMI ami-08d98825dd913c94c. haikuporter rc 0 gives
   `gptfdisk-1.0.9-5-arm64.hpkg`, sha256 **9243b76d5ba4635541659287629543a2bec6d442ee899eb46497bc890a87026d**
   (334596 bytes). `make-gpt-image-selftest` passes on that build.
2. **Publish** (`20261215T203611Z_publish-green.log`): `haiku-repo-publish-ephemeral` to
   `debeos-repo-green/arm64`, rc 0. Single-flight was clear and the publish lock was taken and released.
   The coherence gate passed. The log ends `PUBLISHED 1 new package(s)`. Repo count stays 3299 because -5 supersedes -4.
3. **Index** (`20261215T203611Z_green-index-verify.txt`): the live index lists `gptfdisk (1.0.9-5)`. The served file's
   sha256 is a74ded5f…2868, after the vendor/packager re-stamp. CloudFront serves the new `repo.sha256`.
4. **Fresh canonical box** (`20261215T204322Z_…_fresh-canonical-install.log`): ami-08bc39d16d7704259 had no gptfdisk.
   `pkgman refresh` then `pkgman install gptfdisk` fetches 1.0.9-5 from packages.debene.dev.
   `sgdisk -p /dev/disk/nvme/0/raw` prints the 20 GiB EBS root, rc 0, with **0 bytes on stderr**.

All boxes (build, publisher, fresh) were terminated. The staged incoming object was removed.
