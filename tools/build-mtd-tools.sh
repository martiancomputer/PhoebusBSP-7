#!/bin/sh
# Reproducible host image builders and target formatter from the announced release.
set -eu
BSP=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
work="$BSP/build/mtd-tools"
archive="$work/dl/mtd-utils-2.3.0.tar.bz2"
sha=2db102908b232406ccb20719c0f43b61196aef4534493419fbf98a273c598c10
mkdir -p "$work/dl" "$work/host" "$work/target"
if ! printf '%s  %s\n' "$sha" "$archive" | sha256sum -c - >/dev/null 2>&1; then
 curl -fL --retry 2 -o "$archive.next" https://infraroot.at/pub/mtd/mtd-utils-2.3.0.tar.bz2
 printf '%s  %s\n' "$sha" "$archive.next" | sha256sum -c - >/dev/null
 mv "$archive.next" "$archive"
fi
[ -d "$work/mtd-utils-2.3.0" ] || tar xf "$archive" -C "$work"
if [ ! -f "$work/host/Makefile" ]; then
 (cd "$work/host" && ../mtd-utils-2.3.0/configure --without-tests --without-lsmtd --without-jffs --without-selinux --without-crypto --without-zstd)
fi
make -C "$work/host" -j4 mkfs.ubifs ubinize
cross=${CROSS_COMPILE:-mips-buildroot-linux-gnu-}
if [ ! -f "$work/target/Makefile" ]; then
 (cd "$work/target" && CC="${cross}gcc" CFLAGS='-Os -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64' \
  ../mtd-utils-2.3.0/configure --host=mips-buildroot-linux-gnu --without-tests --without-lsmtd --without-jffs --without-ubifs --without-selinux --without-crypto --without-zlib --without-lzo --without-zstd --without-xattr)
fi
make -C "$work/target" -j4 ubiformat mtdinfo ubinfo
if [ -n "${1:-}" ]; then
 install -Dm0755 "$work/target/ubiformat" "$1/usr/sbin/ubiformat"
 install -Dm0755 "$work/target/mtdinfo" "$1/usr/sbin/mtdinfo"
 install -Dm0755 "$work/target/ubinfo" "$1/usr/sbin/ubinfo"
 "${cross}strip" "$1/usr/sbin/ubiformat" "$1/usr/sbin/mtdinfo" "$1/usr/sbin/ubinfo"
fi
