# Reclaiming the RAM-backed program image

The normal build keeps a compressed SquashFS file in the initial root
filesystem. Pages of that file stay allocated while a loop device backs
/system. Clean executable pages and the compressed source are separate.
Dropping the page cache cannot release the latter.

The optional build uses the stock Linux UBI block and device-mapper linear
drivers. Select `MAP_SYSTEM=1`, `NAND_LAYOUT=single` and
`BOOT_COMPRESSION=gz` with the usual board inputs. The original packaging
path remains the default. There is no volume resize,
second partition, persistent cache, timer or background worker.

## Format and startup

The packer emits a standard single gzip stream in a legacy uImage. The P1
extra field gives the first sector and SquashFS length in little endian.
The system image occupies runs of 120 sectors separated by one sector of
empty DEFLATE blocks and the next stored block header. This costs roughly
0.84% of the SquashFS size. The decompressed payload must match the original
kernel and cpio byte for byte. Both legacy CRCs are regenerated.

A static helper checks that UBI is already attached, volume zero is the
healthy static kernel and the kernel command line selects the system
partition. It compares every byte of the read-only mapping against the
unpacked SquashFS before mounting it. Only after the mount succeeds can the
RAM file be unlinked. Maintenance mode, `system_ram=1`, absent UBI, stale
images and comparison errors retain the original loop mount. The static
rescue shell remains in RAM. This optimization relies on the installed
firmware volume remaining readable after boot. It does not provide runtime
cryptographic verification of each subsequent NAND read.

## Upgrade and shutdown

Under the package lock, XPKG and the shutdown worker run the same static
helper before updating the kernel or stopping services. It copies the
mapping to a sealed memory file, verifies the copy, creates a read-only
autoclearing loop device and swaps the linear table. The UBI block device
must be released before the update proceeds. The kernel itself also denies
exclusive volume updates while a reader remains. A failed handoff stops
the operation before the rollback floor or journal changes. Allow room
for the mapping plus 32 MiB available headroom while the signed firmware
is staged. A successful pin remains in RAM until reboot.

## Checks

Use the original gzip uImage, matching system file, compiled static helper
and mapped uImage from the same build. Run the following from the BSP tree.

```sh
python3 tools/test-system-map.py "$ORIGINAL" "$SYSTEM" "$HELPER"
cc -Os -Wall -Wextra -Werror tools/test-system-map.c -o "$WORK/test-system-map"
"$WORK/test-system-map" "$MAPPED" "$SYSTEM"
python3 sdk/tests/power-down.py
python3 sdk/xpkg/tests/firmware-install.py
```

The host file accounting excludes the kernel text and device structures.
Compare matched workloads at identical uptime and clock rate. Record
MemTotal, Shmem, MemAvailable, SUnreclaim, Slab, Cached and boot milestones.
Check /proc/mounts for the active device, test cold reads and both radios,
compare hardware forwarding and throughput, and verify update and clean
shutdown with recovery available. A RAM boot with a different installed
image validates the fallback path only. The final hardware measurement
requires a matching installed volume.

## Firmware 1.75 board results

XPKG installed the signed image on a 256 MiB RTL9607Cv2 board running
at 900 MHz. After reboot, the read-only mapping replaced the 19,984 KiB RAM file.
At 533 seconds of uptime on each release, Linux reported the following
values. Client traffic and service workloads differed between boots.

| Memory counter | 1.74 (KiB) | 1.75 (KiB) |
|---|---:|---:|
| MemAvailable | 104,224 | 120,844 |
| Shmem | 24,836 | 5,416 |
| MemTotal | 231,404 | 231,304 |
| SUnreclaim | 37,044 | 39,268 |

Available memory rose by 16.23 MiB. The larger kernel cost 100 KiB of
managed memory. Runtime mounts were ready at 6.77 seconds from kernel
entry, compared with 3.79 seconds before the change. Forwarding started
at 20.72 seconds, compared with 17.73 seconds on 1.74.

Both radios carried traffic and hardware forwarding was active. Saved
configuration and key checksums matched. The reverse handoff before a
subsequent update or shutdown was exercised in a Linux guest under
memory pressure. It still needs a separate physical board test.
