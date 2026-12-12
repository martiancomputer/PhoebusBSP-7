# Single-system NAND migration — operator-run preparation

This is a **one-time layout migration**, not an ordinary package update.
The compiled candidates still require the operator's RAM-boot checks. Preparation
never authorizes an unattended erase. No agent connection is needed once all
payloads have been downloaded and the explicit installer is running.

## Prepared artifacts

Run commands from the BSP repository root. The current candidates are:

- `images/uImage-7.4-rc5-1.7-single-ubi-xpkg`: bootable gzip kernel/initramfs.
- `images/system-7.4-rc5-1.7-single-ubi-xpkg.ubi`: UBI installation payload;
  **never pass this file to `bootm`**.
- `images/u-boot-2027.01-rc3-1.6-single-ubi-uart.bin`: RAM loader input,
  padded to the receiver's four-byte transfer alignment. The ELF-matched program
  bytes are identical to the original `.bin`.
- `images/u-boot-2027.01-rc3-1.6-single-ubi.bismarck.uimg`: native compressed
  preloader image; do not write it with a data-only UBI command.
- `images/u-boot-2027.01-rc3-1.6-single-ubi-copies.raw-oob.bin`: both
  bootloader copies in one transfer for the previously validated stock raw-OOB
  writer. The individual copy files are retained alongside it.
- `build/uboot-re/single-ubi-2027-build/u-boot`: matching ELF.
- `build/uboot-re/single-ubi-2027-package-final/manifest.json`: bootloader
  checksums and packaging report. Its hardware/installation gate stays pending
  until the operator validates this candidate.
- `build/nand-layout/UBOOT-WRITE-COMMANDS.txt`: exact raw-copy transfer sizes,
  expected CRCs and bounded commands. Copy two is verified before copy one.
- `build/nand-layout/MAINTENANCE-BOOT-COMMANDS.txt`: exact kernel transfer/CRC
  and maintenance boot commands. Use this final revision, not an older draft.

Earlier versioned preparation candidates remain preserved. Use the exact names
above; a saved `run fl` may still select a different image.

## Layout and boot policy

| Physical range | Purpose |
| --- | --- |
| `[0,0x100000)` | Existing Bismarck and U-Boot area, retained |
| `[0x100000,0x200000)` | Existing 1 MiB environment, retained |
| `[0x200000,0x8000000)` | Single 126 MiB `system` MTD partition |

`system` contains one static `kernel` volume with 48 MiB capacity and one
68 MiB dynamic `rootdata` volume, plus UBI overhead/reserves. There is one kernel
copy. UBI's redundant metadata is retained. The kernel controller rejects all
program/erase operations outside `system`, including whole-parent accesses.

The currently installed bootloader forces the factory partition table and stock
slot selection. It cannot automatically boot this new layout unchanged. The
prepared U-Boot policy supports the new map, preserves the environment and
network identity, removes obsolete storage arguments, retains `saveenv`, and
adds Fastmap reading. **Do not erase the old system until the matching U-Boot
candidate is RAM-tested and both installed copies are verified.** The OS
installer checks their data hashes and refuses an incompatible bootloader.
The OS formatting operation itself never updates a bootloader or environment.

Factory NAND archives remain necessary for recovery because there is no A/B OS
fallback. Their data and OOB checksums were checked during preparation. They are
ECC-corrected dumps, not generic uncorrected programmer images. Keep the existing
recovery loader and stock archives available; do not assume that two U-Boot
copies guarantee automatic fallback.

## 1. Export the current confirmed settings before changing boot policy

This preserves the saved configuration, admin verifier, Tailscale identity and
package/trust state. It is a selected configuration export, not another NAND
backup. It stops management and Tailscale to freeze their state.

On the host, copy `tools/nand-layout/export-config.sh` to the current router:

```sh
scp -P 22 tools/nand-layout/export-config.sh admin@<router-ip>:/tmp/system-config-export
ssh -p 22 admin@<router-ip>
```

At the router console, become root using `su -`, then run:

```sh
sh /tmp/system-config-export
```

From a separate host terminal, copy the private export into the build workspace:

```sh
scp -P 22 admin@<router-ip>:/tmp/system-migration-export/config.tar build/nand-layout/config.tar
python3 tools/nand-layout/prepare.py --config build/nand-layout/config.tar
```

Require the final `READY` message. The preparer validates the archive, freezes
all inputs and signs the layout and all payload hashes with the existing
firmware-authorized key. Private signing keys never enter the bundle.
`build/nand-layout/ready/` contains credentials/keys; keep it private and out of
Git. Do not run a general directory-listing server over the workspace.

The initial migration export is bounded to 8 MiB. A larger export fails before
anything is erased; it needs a reviewed streaming variant instead of silently
omitting packages or settings. If abandoning the migration after export, restart
management and Tailscale with `s6-svc -u` on their service directories.

## 2. RAM-test the bootloader and the exact kernel

Use factory clocks for installation. Release picocom before using the loader.
Reset into the Bismarck `]` CLI, then on the host run:

```sh
tools/nand-layout/ram-load.sh candidate
```

This performs the bounded probe, RAM receiver upload, verified image transfer
and explicit handoff. It contains no flash command. Failure stops before any
bootloader update. The clock-aware receiver is a prepared candidate: its timing
and native handoff must work on this board before continuing.

In another terminal, start the existing TFTP server using your wired interface:

```sh
sudo env TFTP_IMAGE=uImage-7.4-rc5-1.7-single-ubi-xpkg TFTP_WINDOW_SIZE=128 \
  ./tools/tftp-serve.sh <wired-interface>
```

Use the host and router addresses configured for your direct TFTP subnet.
Keep NetworkManager from taking over this temporary interface. Do not replace
an existing valid U-Boot Ethernet MAC with the separate kernel MAC.

The maintenance command file explicitly selects port 1069, the
`uImage-initramfs` transfer alias and load address `0x84000000`.

Open picocom and follow `build/nand-layout/MAINTENANCE-BOOT-COMMANDS.txt`.
Check the transferred size and CRC before `bootm`. The boot arguments deliberately
omit `ubi.mtd`, so the old mixed layout is not attached. `maintenance=1` bypasses
automatic storage/service initialization and drops into a root console.
Require the expected kernel version and working wired payload transfer. Do not
format anything during this first RAM-only validation.

## 3. Install the validated bootloader policy separately

After the RAM checks pass, reset back into Bismarck. Release picocom, then:

```sh
tools/nand-layout/ram-load.sh stock-writer
```

The loader starts the previously tested original stock RAM writer, with
environment saving disabled. Stop the kernel TFTP server and start a separate
server for the bootloader payload. The stock writer uses port 69.

```sh
sudo env TFTP_PORT=69 TFTP_WINDOW_SIZE=1 TFTP_MODE=chainload TFTP_LOAD_ADDR=0x84000000 \
  TFTP_IMAGE=u-boot-2027.01-rc3-1.6-single-ubi-copies.raw-oob.bin \
  ./tools/tftp-serve.sh <wired-interface>
```

Open picocom and follow `build/nand-layout/UBOOT-WRITE-COMMANDS.txt`, checking
the combined transfer and each copy before proceeding to the next block.
The raw files contain 2048 data bytes plus 64 OOB bytes per page; `80` is a
hexadecimal count of 128 raw pages. Never substitute `ubiupdatevol`, a data-only
writer or another NAND geometry for those raw-OOB operations.

Require the expected transfer CRC, successful erase/write, and a full byte-for-
byte raw readback comparison for each copy. The commands address only
`[0x40000,0xc0000)`. They do not address Bismarck or the environment.

Stop the bootloader TFTP server and restart the kernel server from step 2.
Reset, interrupt the new U-Boot countdown, and repeat the maintenance kernel
boot. The old OS layout is not compatible with the new boot policy; the next
step is the already-prepared maintenance migration, not a normal old-slot boot.
The installer will independently compare both installed copy hashes before
allowing a format.

## 4. Download everything into RAM before the erase

Stop the TFTP server if it is no longer needed. On the host:

```sh
python3 tools/nand-layout/serve.py --bind <wired-host-ip> --client <maintenance-ip>
```

Only the explicitly selected wired client can read the sealed files. On the
maintenance router console:

```sh
maintenance-network <maintenance-ip>/<prefix-length>
umask 077
mkdir /tmp/system-layout
chmod 700 /tmp/system-layout
cd /tmp/system-layout
for file in kernel.img system.ubi config.tar authorization authorization.sig layout layout.sig SHA256SUMS; do
  busybox wget -T 30 -O "$file.part" "http://<wired-host-ip>:4991/$file" && mv "$file.part" "$file" || break
done
sha256sum -c SHA256SUMS
system-layout-install --check /tmp/system-layout
```

Require every checksum and the complete preflight to pass. Preflight verifies
signatures, device binding, geometry, bad-block reserve, payload hashes, kernel
CRCs, archive paths/types, no attached system UBI, and installed bootloader
compatibility. No erase is performed by `--check`.

## 5. Perform the self-contained migration

Only after the checks above pass:

```sh
system-layout-install --erase-system /tmp/system-layout
```

This formats only the verified `system` partition, writes the prepared UBI image,
compares kernel readback with the signed payload, restores the private settings
export, syncs/unmounts it, and cleanly detaches UBI to publish its Fastmap.
It checks that the bootloader/environment data hashes remain unchanged.
There is no network download after the first erase and no automatic reboot.

Require `COMPLETE` before rebooting:

```sh
busybox reboot -f
```

If an unmount, detach or final protected-region check fails after configuration
sync, run `system-layout-install --resume /tmp/system-layout` in the **same
maintenance boot**. The installer checks its RAM journal and the signed bundle,
then retries only unmount, detach and protected-region verification. Resume
does not format, reattach or re-extract the archive.

If the failure happened earlier, or if the router has already rebooted, the
journal cannot prove that configuration was restored. Inspect the failure before
taking any recovery action. Do not retry a completed format to clear a postflight
error, or detach an active filesystem from the running router.

## 6. Verify after normal boot

- Check `uname -r`, `/proc/mtd`, and the `rootdata` UBIFS mount.
- Check the saved SSIDs, admin password and VPN profiles before confirming
  further changes. Sessions are intentionally invalidated by reboot.
- Compare the `[boot ...]` Ethernet/DHCP markers. DHCP is now released before
  radio/VPN replay; forwarding remains blocked until the saved policy is ready.
- With WAN disconnected, Tailscale keeps its local API but pauses control and
  transport networking. External NTP, DHCP and PPP clients wait for carrier;
  LAN logging and local NTP remain available.
- Check `xpkg firmware status`, `xpkg -Sy`, and `xpkg -Ss`. `rpk` is a compatibility
  alias; signed package formats and repository trust remain compatible.
- Check `mount` for the persistent `/data/xpkg` package store and its runtime
  projection. Package/UI updates survive reboot. UI bundles are only served
  after package verification in the current boot.

`images/router-ui-1.0.pkg.tar.zst` is the signed current base UI as an update
package. For future UI changes, edit `sdk/management/ui/` and run
`python3 tools/build-ui-package.py --version <new-version>`; install the archive
and adjacent signature with `xpkg -U`. The authentication backend remains Argon2id.
The native `xpkg firmware install` command is still unimplemented; do not mistake
this one-time layout conversion for a routine kernel-upgrade mechanism.

## Hardware validation status

Compilation, configuration-parity, host protocol/security tests, image CRCs,
UBI header/volume reconstruction and packaging checks are recorded under
`build/nand-layout/`. The new layout, checkpoint attach timing, cold-boot package
persistence and WAN negotiation time still require the operator's hardware run.
No NAND erase, programming, bootloader installation or reboot was performed by
this preparation.
