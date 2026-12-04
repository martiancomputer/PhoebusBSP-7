#!/bin/sh
# Deliberate RAM handoff only. This script contains no NAND write or erase command.
set -eu
BSP=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
UBOOT_SRC=${UBOOT_SRC:-"$HOME/u-boot"}
PORT=${PORT:-/dev/ttyACM0}
work="$BSP/build/nand-layout"
mkdir -p "$work"
case "${1:-}" in
 candidate)
  tool="$UBOOT_SRC/tools/bismarck-ramboot/upload.py"
  receiver="$BSP/build/uboot-re/single-ubi-receiver/receiver.bin"
  image="$BSP/images/u-boot-2027.01-rc3-1.6-single-ubi-uart.bin"
  elf="$BSP/build/uboot-re/single-ubi-2027-build/u-boot"
  manifest="$work/ram-candidate-transfer.json"
  log="$work/ram-candidate-$(date +%s).log"
  rm -f -- "$manifest"
  (cd "$BSP" && sha256sum -c build/nand-layout/SHA256SUMS >/dev/null)
  python3 "$tool" "$PORT" --log "$log" probe
  python3 "$tool" "$PORT" --log "$log" install "$receiver"
  python3 "$tool" "$PORT" --log "$log" transfer "$image" --elf "$elf" --manifest "$manifest"
  python3 "$tool" "$PORT" --log "$log" handoff "$image" --elf "$elf" --manifest "$manifest" ;;
 stock-writer)
  tool="$BSP/build/uboot-re/update-env-live/stock-writer-loader-src/upload.py"
  receiver="$BSP/build/uboot-re/update-env-live/stock-writer-loader-build/receiver.bin"
  image="$BSP/build/uboot-re/update-env-live/stock-installer-env-readonly.bin"
  printf '%s  %s\n' 527f760f2d833faa2df8adb0c5682cb56e791734fdbeb49d8016acbae1d7337c "$image" | sha256sum -c - >/dev/null
  manifest="$work/stock-writer-transfer.json"
  log="$work/ram-stock-writer-$(date +%s).log"
  rm -f -- "$manifest"
  (cd "$BSP" && sha256sum -c build/nand-layout/SHA256SUMS >/dev/null)
  python3 "$tool" "$PORT" --log "$log" probe
  python3 "$tool" "$PORT" --log "$log" install "$receiver"
  python3 "$tool" "$PORT" --log "$log" transfer "$image" --manifest "$manifest"
  python3 "$tool" "$PORT" --log "$log" handoff "$image" --manifest "$manifest" ;;
 *) echo 'usage: ram-load.sh candidate|stock-writer (board must already be at Bismarck CLI)' >&2; exit 2 ;;
esac
