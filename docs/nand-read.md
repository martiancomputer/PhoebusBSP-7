# RTL9607C Linux NAND read path

The board's `spi-rx-bus-width = <4>` property enables quad-output full-page
reads. Commands, addresses and small bad-block-marker reads remain single-lane.
The driver preserves inherited SPI timing/divider settings and the stock BCH6
and tag/OOB format. It verifies complete main/spare data against single-lane
reads before accepting a wider mode; a comparison failure falls back to one
lane. Unsupported identities, incompatible on-die ECC and engine timeouts fail
closed.

Two 4 KiB cached buffers are allocated with `dma_alloc_noncoherent()` for the
read path. The existing coherent 4 KiB buffer remains available to programming
and marker operations. No cached alias of a coherent allocation is constructed.
The driver explicitly tracks CPU, NAND and BCH ownership:

1. Hand the entire read buffer to NAND with a bidirectional DMA sync.
2. Transfer main and spare bytes, observe completion, then sync for CPU access.
3. For BCH, hand off only the selected 512-byte sector and isolated scratch
   line, then return those regions to CPU ownership after completion.
4. Copy corrected data only while CPU-owned.

After loading the following array page, its cache DMA can run concurrently
with BCH/copy work on the preceding buffer. SPI commands cannot start during
an active cache DMA. Chip-select deassertion is acknowledged before another
transaction. A normal error drains pending SPI work; a timeout quarantines
all possibly active buffers. The built-in device does not support unbinding.

If one cached allocation fails, one-buffer operation remains supported. If
neither is available, reads use the original coherent allocation. Programming
and erase bodies and the fixed physical write scope remain unchanged; shared
controller waits use their original behaviour outside locked read operations.
The new buffers add 8 KiB of resident allocation. No idle polling or resident
userspace service is introduced.

Run the host regression with the actual driver source:

```sh
python3 tools/test-nand-read.py
```

It exercises DMA handoffs, parallel engines, main/OOB boundaries, RAW/PLACE/AUTO
modes, all buffer fallbacks, correction/error handling, timeout quarantine and
allocation cleanup under ASan/UBSan. The optional `--baseline <driver-file>`
also requires the programming layer and partition table to remain identical.

Hardware acceptance should begin with a RAM boot using `maintenance=1` and no
`ubi.mtd` argument. This intentionally leaves UBI, persistent mounts and normal
services stopped. Compare immutable boot data/OOB, the environment and a frozen
physical test range against an independent reader before normal startup.
Record effective read width, buffer count, corrected/failed counters, timeouts,
and overlap counters from the device's read-only `telemetry` attribute.

The source-only `tools/nand-read-check.c` uses `MEMREAD` with an `O_RDONLY`
descriptor and bounded geometry/length checks. It issues no program, erase or
file-mode ioctl. This supports raw data/OOB checks even when legacy
`MTDFILEMODE` rejects a reader that intentionally has no OOB write callback.
The helper is not installed as a firmware daemon or package by this change.

With an older cross-toolchain sysroot, export the current MTD UAPI header using
the kernel's own header-install script into a separate build directory, then
compile against that directory. Exporting only this header also avoids unrelated
vendor network-header conditionals in a complete headers export.

```sh
mkdir -p "$OUT/include/mtd"
(cd "$KERNEL" && scripts/headers_install.sh include/uapi/mtd/mtd-abi.h \
    "$OUT/include/mtd/mtd-abi.h")
"${CROSS_COMPILE}gcc" -Os -D_TIME_BITS=64 -I"$OUT/include" \
    tools/nand-read-check.c -o "$OUT/nand-read-check"
```

Use an absolute `OUT` path with that subshell. The helper checks at most 2048
pages per invocation and reports data/spare CRC32, elapsed read time and ECC
statistics. It does not replace a full NAND backup or a firmware installer.
