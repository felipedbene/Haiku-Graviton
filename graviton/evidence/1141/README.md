# #1141: Bad address reading a diskimage-mounted BFS

**Root cause:** a single-page buffer from the physical page mapper reaches
`nvme_disk`'s `LockMemory()`. On arm64 that address belonged to no area, so
`lock_memory_etc()` returned B_BAD_ADDRESS.

**Status:** already fixed on trunk by `74408357d8` ("arm64: create the
physical map area, so single-page disk I/O can lock its buffer", #1069/#1086,
2026-11-04). #1141 was measured on the 2026-09 builder AMI
`ami-04f851071708c0c9f`, whose kernel predates that fix.

On today's trunk kernel, every file in `system/packages` of a file-backed
image copies with the same sha256 as from a block-device mount of the same
image (27 of 27). On the 2026-09 kernel, 14 of 27 fail with Bad address.

## The errno path (trunk line numbers)

Since 2026-09 these files have changed only in unrelated places: #1013,
#912 and #910 in BFS, and #908 in devfs.

A read of a file on the image volume misses the file cache. It then runs
through these steps:

1. `read_into_cache()` reads into fresh cache pages as **physical** vecs
   (`src/system/kernel/cache/file_cache.cpp:423`, `B_PHYSICAL_IO_REQUEST`).
   `bfs_read_pages()` (`src/add-ons/kernel/file_systems/bfs/kernel_interface.cpp:446`)
   passes them on to the volume's device fd.
2. That device is the diskimage `FileDevice`. It has no `io` hook
   (`src/system/kernel/device_manager/FileDevice.cpp:161`), so `devfs_io()`
   returns B_UNSUPPORTED (`src/system/kernel/device_manager/devfs.cpp:1871`).
   `vfs_vnode_io()` falls back to `synchronous_io()`
   (`src/system/kernel/fs/vfs_request_io.cpp:413-418`).
3. `synchronous_io()` turns the physical vecs into virtual ones
   (`vfs_request_io.cpp:375`, `IOBuffer::GetNextVirtualVec()`). Several pages
   are mapped as one area. A request of **one vec of at most one page**
   (`src/system/kernel/device_manager/IORequest.cpp:171`) goes through
   `vm_get_physical_page()` (`IORequest.cpp:198`) instead. On arm64 that
   returns an address in the linear physical map.
4. `devfs_read_pages()` (`devfs.cpp:1779`) calls `FileDevice::Read()`, which
   calls `pread()` on the backing file (`FileDevice.cpp:201`).
5. The BFS mount opened its device with **O_NOCACHE**
   (`src/add-ons/kernel/file_systems/shared/DeviceOpener.cpp:44`).
   `FileDevice::Open()` passes that open mode on to the backing file
   (`FileDevice.cpp:178`), and `bfs_open()` then disables the backing file's
   cache (`kernel_interface.cpp:1389-1390`). So `file_cache_read()` takes the
   uncached path. That path sends the *virtual* physmap pointer straight to
   `vfs_read_pages()` (`file_cache.cpp:1443-1449`). From there it goes
   through `bfs_read_pages()` to the NVMe disk.
6. `nvme_disk` `do_io()` sees a virtual buffer and calls
   `IOBuffer::LockMemory()` (`src/add-ons/kernel/drivers/disk/nvme/nvme_disk.cpp:833`).
   That calls `lock_memory_etc()` (`IORequest.cpp:243`), which looks up the
   area (`src/system/kernel/vm/vm.cpp:5151`).
7. **Before 74408357d8** the arm64 kernel address space ended at
   `0xffff007fffffffff`, below `KERNEL_PMAP_BASE`. The "physical map area"
   was never created, and the failure to create it was ignored. `LookupArea()`
   finds nothing, and `vm.cpp:5153` returns **B_BAD_ADDRESS**.
   - The syslog shows `nvme_disk: failed to lock memory: Bad address`, then
     `file_cache: read pages failed: Bad address` (`file_cache.cpp:428`).
   - `read()` returns EFAULT to `cp`, `package` and Python.

Since 74408357d8, `arch_vm_translation_map_init_post_area()` creates the
"physical map area" as a null-cache area
(`src/system/kernel/arch/arm64/arch_vm_translation_map.cpp:242-244`).
`lock_memory_etc()` accepts it without walking pages. The same commit teaches
`Query()` about block descriptors, so the driver's following
`get_memory_map_etc()` works too.

## Size sweep (`size-sweep.sh`)

The sweep reads `zlib-1.3.2-1-arm64.hpkg` (120495 bytes) off the volume on a
fresh mount, then reads the raw device and partition directly:

| `dd bs=` | 2026-09 kernel | trunk |
|---|---|---|
| 512, 1K, 2K, 4K | **0 bytes** (the first single-page read fails) | 120495 |
| 8K, 16K | 114688 (fails at the partial tail page) | 120495 |
| 32K | 98304 | 120495 |
| 64K | 65536 | 120495 |
| 128K, 1M | **0 bytes** | 120495 |
| raw device / partition 1, 512 B..1 MiB | all fine | all fine |

Reads of the device itself never fail: the userland buffer is a user address
inside an area. Only reads through the BFS on top fail, because only those
send kernel physical pages down the stack. Whether a given `bs` fails depends
on how the file cache splits the read into chunks. Any chunk that is a single
page, such as the tail page or a read-ahead remainder, fails.

## Done-when (`graviton/scripts/diskimage1141.sh compare`)

The image is EC2 raw 1797363963 (`clean.raw`, sha256 `62411eca…`), a GPT
image with an ESP and BFS.

| Box | Kernel | Reference | Result |
|---|---|---|---|
| A, c9g.2xlarge, canonical `ami-02db26ca181636cd2` | trunk (built 2026-12-16), stock BFS | the same raw `dd`'d to a 24 GiB EBS volume and mounted `-ro` (`/dev/disk/nvme/1/1`) | **PASS, 27 of 27**, sha256 identical; 0 lock-memory failures |
| C, c9g.4xlarge, builder `ami-04f851071708c0c9f` | 2026-09-18 | the sha256 list from box A's block-device mount | **FAIL, 14 of 27** `Bad address`; 14 lock-memory failures |

- `trunk-compare-and-selftest.txt` also has `diskimage1141.sh selftest` on
  trunk: **PASS**. It writes 12 files of 1 B..5 MiB into a fresh image, then
  reads each back at 10 block sizes from 512 B to 4 MiB, plus a `cp`.
- On the 2026-09 kernel the selftest's write phase goes down the same path.
  Write-back fails (#1027) and the unmount KDLs (#1026). See
  `old-kernel-selftest-kdl.txt`.
- `old-kernel-repro.txt` is the issue's own repro on the 2026-09 kernel. It
  reproduces exactly there: `dd bs=4096` copies 0 bytes, `cp` fails on 14
  of 27.

`haiku-image-parity` raw-image mode works on trunk: PR #1272's real-image
checks mounted both raws through `diskimage`. Its KNOWN LIMIT note is
replaced by the kernel requirement (74408357d8).
