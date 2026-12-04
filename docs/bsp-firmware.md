# BSP firmware bundle

The board bundle is extracted from the wireless source snapshot used to compile
its paired drivers. It is not a substitute for kernel API changes and does not
use similarly named firmware from unrelated upstream drivers.

`tools/build-bsp-firmware.py` extracts four literal arrays: RTL8192XB AP firmware
for cuts U1/U2, RTL8192F AP firmware, and its retained manufacturing-test image.
It records payload lengths, SHA-256 hashes, source paths, symbols and source
hashes in `bsp-firmware.json`. Available source notices are retained separately.
A missing notice is reported as requiring redistribution review; extraction
does not establish permission to redistribute a blob.

The normal build stages this bundle under `/lib/firmware`. The rootfs packager
checks every blob against both its manifest and the current driver source before
replacing an existing staging tree. Firmware stays in the early initramfs,
because device initialization can precede the compressed program filesystem.
Regulatory database files remain separate and are preserved.

## Loader migration

On this board the drivers use `request_firmware_direct()`, avoiding a userspace
helper timeout. They accept only firmware matching their compiled vendor image.
Absent files retain the existing built-in fallback for the initial migration;
other read errors and mismatched files fail initialization with a kernel error.
Atomic/interrupt-disabled recovery contexts retain the resident image rather
than invoking a firmware request that may sleep.

The RTL8192F loader holds the firmware reference across its synchronous download
and retry loop, then releases it. Persistent HAL header pointers keep their
original permanent backing storage. RTL8192XB copies into the existing HAL-owned
RAM buffer; the firmware-loader allocation is released before returning and the
existing HAL cleanup continues to own its copy. Chip-cut selection remains
explicit. The manufacturing-test image is packaged but its existing loading
behavior is unchanged.

Built-in arrays remain present during this compatibility trial. This is not yet
a RAM optimization: removing them requires hardware validation of boot, AP
restart, firmware recovery and both radio paths. Measure retained memory after
those operations before claiming savings.

## Kernel upgrade checks

`tools/check-overlay-headers.py` catches upstream macro additions lost by the
full `skbuff.h` overlay before a long build starts. This targets the previous
missing-definition regression; it does not replace review of changed function
bodies or full compile and hardware tests.

For each new kernel release, build its flow-cache module against that exact
kernel, validate the complete rootfs and firmware inventory, and retain the
previous versioned image. Validate signed update metadata, scoped target volume,
image integrity and post-write readback before rebooting. A successful compile
alone is not installation readiness. Confirmed settings and rollback behavior
must also survive the upgrade and a cold boot.

The former full top-level Makefile overlay has been removed. The build now
retains the release's original Makefile and injects only the four vendor SDK
path variables. A regression test verifies that the release suffix and unrelated
upstream rules are preserved. Packaging also verifies module vermagic against
`/etc/kernel-release` and excludes stale module directories from older builds.

Before publication, `tools/check-kernel-image.py` checks the MIPS/Linux image
type, compression identifier, release name, load/entry range, payload length,
header CRC32 and payload CRC32. These checks detect mixed build artifacts and
corruption; they do not substitute for signed update authorization.
