#!/bin/sh
# Explicit, bounded, operator-run migration. Never runs automatically at boot.
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
mode=${1:-}
bundle=${2:-/tmp/system-layout}
case "$mode" in --check|--erase-system) ;; *) echo 'usage: system-layout-install --check|--erase-system BUNDLE'; exit 2 ;; esac
[ "$(id -u)" = 0 ] || { echo 'Root console required' >&2; exit 1; }
grep -qw maintenance=1 /proc/cmdline || { echo 'Boot the prepared kernel with maintenance=1 first' >&2; exit 1; }
[ "$(cat /etc/nand-data-partition)" = system ] || { echo 'Wrong kernel/layout profile' >&2; exit 1; }
[ -d "$bundle" ] && [ ! -L "$bundle" ] || exit 1
[ "$(stat -c '%u:%a' "$bundle")" = 0:700 ] || { echo 'Bundle directory must be root-owned mode 0700' >&2; exit 1; }
/usr/libexec/system-layout-check "$bundle" "$(cat /etc/rpk/device)" /etc/rpk/root.pub
mtd=
for name in /sys/class/mtd/mtd[0-9]*/name; do
 [ "$(cat "$name")" = system ] || continue
 [ -z "$mtd" ] || exit 1
 mtd=${name%/name}
done
[ -n "$mtd" ] || exit 1
[ "$(cat "$mtd/offset")" = 2097152 ] || { echo 'Unexpected partition offset' >&2; exit 1; }
[ "$(cat "$mtd/size")" = 132120576 ] || exit 1
[ "$(cat "$mtd/erasesize")" = 131072 ] || exit 1
index=${mtd##*/mtd}
[ "$index" = 2 ] || { echo 'Expected the three-partition system kernel' >&2; exit 1; }
[ "$(cat /sys/class/mtd/mtd0/name)" = boot ] && [ "$(cat /sys/class/mtd/mtd1/name)" = env ] || exit 1
[ "$(cat /sys/class/mtd/mtd0/offset)" = 0 ] && [ "$(cat /sys/class/mtd/mtd1/offset)" = 1048576 ] || exit 1
[ "$(cat /sys/class/mtd/mtd0/size)" = 1048576 ] && [ "$(cat /sys/class/mtd/mtd1/size)" = 1048576 ] || exit 1
for attached in /sys/class/ubi/ubi[0-9]*/mtd_num; do
 [ ! -f "$attached" ] || [ "$(cat "$attached")" != "$index" ] || { echo 'System UBI is already attached; stop and inspect' >&2; exit 1; }
done
for tool in ubiformat ubiattach ubidetach mount umount tar sha256sum sync; do command -v "$tool" >/dev/null; done
[ -c "/dev/mtd$index" ] && [ -c /dev/mtd0 ] && [ -c /dev/mtd1 ] || exit 1
[ -w /sys/module/ubi/parameters/fm_autoconvert ] || { echo 'Fastmap conversion support unavailable' >&2; exit 1; }
/usr/libexec/system-layout-check --geometry "/dev/mtd$index"
[ -s /etc/nand-layout-boot.sha256 ] || { echo 'Bootloader readback requirements missing' >&2; exit 1; }
for copy in 0 1; do
 expected_boot=$(awk -v name="copy$copy" '$1==name {print $2}' /etc/nand-layout-boot.sha256)
 [ "${#expected_boot}" = 64 ] || exit 1
 case "$expected_boot" in *[!0-9a-f]*) exit 1 ;; esac
 actual_boot=$(dd if=/dev/mtd0 bs=2048 skip=$((128+128*copy)) count=128 2>/dev/null | sha256sum)
 [ "${actual_boot%% *}" = "$expected_boot" ] || {
  echo 'Installed U-Boot does not match the single-layout candidate. No erase performed.' >&2
  exit 1
 }
done
protected=$(sha256sum /dev/mtd0 /dev/mtd1)
echo 'Preflight passed: only [0x200000,0x8000000) may be formatted; boot and env retained.'
[ "$mode" = --erase-system ] || exit 0
# All artifacts, signatures and geometry are checked before this first mutation.
ubiformat "/dev/mtd$index" -y -f "$bundle/system.ubi"
echo 1 > /sys/module/ubi/parameters/fm_autoconvert
ubiattach /dev/ubi_ctrl -m "$index"
ubi=
for attached in /sys/class/ubi/ubi[0-9]*/mtd_num; do
 [ ! -f "$attached" ] || [ "$(cat "$attached")" != "$index" ] || ubi=${attached%/mtd_num}
done
[ -n "$ubi" ] || exit 1
ubi=${ubi##*/}
kernel=; rootdata=
for name in /sys/class/ubi/"$ubi"_[0-9]*/name; do
 case "$(cat "$name")" in kernel) kernel=${name%/name} ;; rootdata) rootdata=${name%/name} ;; esac
done
[ -n "$kernel" ] && [ -n "$rootdata" ] || exit 1
expected=$(sha256sum "$bundle/kernel.img"); expected=${expected%% *}
actual=$(dd if="/dev/${kernel##*/}" bs=1048576 2>/dev/null | sha256sum); actual=${actual%% *}
[ "$actual" = "$expected" ] || { echo 'Kernel readback failed; do not reboot' >&2; exit 1; }
mkdir -p /mnt/system-migrate
mount -t ubifs -o nosuid,nodev "$ubi:rootdata" /mnt/system-migrate
tar -xf "$bundle/config.tar" -C /mnt/system-migrate
sync
umount /mnt/system-migrate
# A clean detach publishes the fastmap checkpoint for the prepared U-Boot.
ubidetach /dev/ubi_ctrl -m "$index"
[ "$(sha256sum /dev/mtd0 /dev/mtd1)" = "$protected" ] || { echo 'Protected-region mismatch: do not reboot' >&2; exit 1; }
echo 'COMPLETE: kernel readback passed, configuration restored, boot/env hashes unchanged.'
echo 'No reboot was issued. Boot with the matching single-layout U-Boot policy.'
