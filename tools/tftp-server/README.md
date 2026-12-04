# TFTP RAM boot

Build from the BSP root:

```sh
make -C tools/tftp-server
```

Connect the PC's dedicated Ethernet adapter to the board. The helper assigns
the adapter the configured boot subnet address and returns it to NetworkManager
on exit when NetworkManager is available. Pass the adapter explicitly:

```sh
sudo env TFTP_IMAGE=uImage-linux-7.4-rc3-controls ./tools/tftp-serve.sh <wired-interface>
```

The helper prints the U-Boot commands with the configured addresses. It uses
`uImage` by default. Select the actual filename under `images/`. The helper stages that file as
`uImage-initramfs` so the saved U-Boot command can still find it. Only the
configured board IP can request a transfer through the helper.

In U-Boot, use `tftpblocksize=1468` and `tftpwindowsize=512` as shown by the
helper. The server can acknowledge those options only when U-Boot requests
them. Its session line reports the negotiated block and window sizes. A
bootloader without window negotiation will report window 1 and acknowledge
each block. If window 512 loses packets on the wired link, try 128, then 16.
A successful `tftpboot` loads the image into RAM at `0x83000000`, and
`bootm 0x83000000` starts it from there.

To use a wired interface that is already configured, run the binary directly:

```sh
sudo ./tools/tftp-server/tftp-server --root images --bind <host-ip> \
    --allow-client <board-ip>/32 --max-blksize 1468 --max-window 512
```

Run `make -C tools/tftp-server test` for the protocol and filesystem checks.

For a second-stage U-Boot transfer, set `TFTP_MODE=chainload`,
`TFTP_IMAGE` to the board-specific artifact, and `TFTP_LOAD_ADDR` to the
verified staging address in hexadecimal. This prints a download-only
command. Check the transfer size and CRC at the stock console before
issuing the handoff for the specific image format and entry ABI.


The helper's TFTP_WINDOW_SIZE defaults to 512 and accepts 1..1024. This
profile was measured with the custom U-Boot 128-descriptor RX ring.
Set TFTP_WINDOW_SIZE=128 for the earlier 32-descriptor build.
The server supports --pacing-us for receivers with limited burst capacity.
For the diagnostic U-Boot, set tftpquiet=1 to suppress synchronous progress
markers. Transfer summaries and aggregate GMAC diagnostics remain visible.
