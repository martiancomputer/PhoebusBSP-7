#!/bin/sh
set -eu
BSP=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
OUT=${1:?rootfs staging required}
work="$BSP/build/nand-layout"
mkdir -p "$work"
cc -Os -std=c11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
 -I "$BSP/sdk/xpkg" "$BSP/tools/nand-layout/check.c" "$BSP/sdk/xpkg/trust.c" \
 "$BSP/sdk/xpkg/metadata.c" "$BSP/sdk/xpkg/firmware-metadata.c" -larchive -lcrypto -o "$work/system-layout-check-host"
cross=${CROSS_COMPILE:-mips-buildroot-linux-gnu-}
"${cross}gcc" -Os -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64 -std=c11 -Wall -Wextra -Werror \
 -fPIE -pie -ffunction-sections -fdata-sections -Wl,-z,relro,-z,now,-z,noexecstack,--gc-sections \
 -I "$BSP/sdk/xpkg" -I "$BSP/build/rpk-deps/staging/include" -I "$BSP/build/rpk-deps/crypto-staging/include" \
 "$BSP/tools/nand-layout/check.c" "$BSP/sdk/xpkg/trust.c" "$BSP/sdk/xpkg/metadata.c" \
 "$BSP/sdk/xpkg/firmware-metadata.c" "$BSP/build/rpk-deps/staging/lib/libarchive.a" \
 "$BSP/build/rpk-deps/crypto-staging/lib/libcrypto.a" -latomic -ldl -pthread -o "$work/system-layout-check"
install -Dm0755 "$work/system-layout-check" "$OUT/usr/libexec/system-layout-check"
"${cross}strip" "$OUT/usr/libexec/system-layout-check"
install -Dm0755 "$BSP/tools/nand-layout/install.sh" "$OUT/usr/sbin/system-layout-install"
install -Dm0755 "$BSP/tools/nand-layout/export-config.sh" "$OUT/usr/sbin/system-config-export"
install -Dm0755 "$BSP/tools/nand-layout/maintenance-network.sh" "$OUT/usr/sbin/maintenance-network"
