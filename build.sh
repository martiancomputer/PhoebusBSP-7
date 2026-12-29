#!/bin/sh
# PhoebusBSP-7 — build a bootable mainline Linux 7.4 for RTL9607C/Cv2.
#
# Reconstructs the ported kernel tree from three ingredients:
#   1. pristine upstream linux-${KVER} (downloaded)
#   2. pristine vendor SoC code from the Phoebus-SDK submodule (grafted in)
#   3. the current BSP port, applied as the overlay/ tree
# then configures, builds, and packages a U-Boot image.
#
# Usage: ./build.sh              # full build -> images/
#        PROFILE_MEMORY=1 ./build.sh # allocation tags + page-owner stacks
#        KVER=<version> ./build.sh # another release needs matching overlay review
set -e
export PERSISTENT_CONFIG="${PERSISTENT_CONFIG:-1}"
PROFILE_MEMORY=${PROFILE_MEMORY:-0}
case "$PROFILE_MEMORY" in 0|1) ;; *) echo 'PROFILE_MEMORY must be 0 or 1' >&2; exit 1 ;; esac
KVER="${KVER:-7.4}"
# The deployed 1.70 board profile has 512 RX buffers on each radio.
if [ "$KVER" = 7.4 ]; then
    RX_TRIAL=${RX_TRIAL:-both}
else
    RX_TRIAL=${RX_TRIAL:-off}
fi
case "$KVER:$PROFILE_MEMORY:$RX_TRIAL" in
    *:*:off|*:1:2g|*:1:5g|*:1:both|7.4:0:both) ;;
    *) echo 'Invalid RX profile for kernel and profiling mode' >&2; exit 1 ;;
esac
# Keep the 1.71 networking baseline reproducible while measuring each trial.
NET_TRIAL=${NET_TRIAL:-off}
case "$KVER:$NET_TRIAL" in
    *:off|7.4:memory|7.4:latency|7.4:range|7.4:all) ;;
    *) echo 'Invalid NET_TRIAL or unsupported kernel version' >&2; exit 1 ;;
esac
NAND_LAYOUT=${NAND_LAYOUT:-single}
case "$NAND_LAYOUT" in slot1|single) ;; *) echo 'NAND_LAYOUT must be slot1 or single' >&2; exit 1 ;; esac

BSP=$(cd "$(dirname "$0")" && pwd)
KMAJ="${KVER%%.*}"                   # 7 -> cdn.kernel.org/pub/linux/kernel/v7.x
SDK="$BSP/sdk"                       # Phoebus-SDK submodule
WORK="$BSP/build"
K="$WORK/linux-$KVER"
PRISTINE="$WORK/pristine/linux-$KVER"
CROSS_COMPILE="${CROSS_COMPILE:-mips-buildroot-linux-gnu-}"
JOBS="${JOBS:-$(nproc)}"
IMAGE_NAME="${IMAGE_NAME:-uImage}"
BOOT_COMPRESSION="${BOOT_COMPRESSION:-gz}"
case "$BOOT_COMPRESSION" in
    lzma|gz) ;;
    *) echo 'BOOT_COMPRESSION must be lzma or gz' >&2; exit 1 ;;
esac
case "$IMAGE_NAME" in ''|.*|*[!A-Za-z0-9_.-]*) echo 'Invalid image output name' >&2; exit 1 ;; esac
KERNEL_MIRROR_URL="${KERNEL_MIRROR_URL:-}"
if [ -z "$KERNEL_MIRROR_URL" ] && [ -f "$SDK/secrets/kernel-mirror.url" ]; then
    KERNEL_MIRROR_URL=$(cat "$SDK/secrets/kernel-mirror.url")
fi

[ -d "$SDK/vendor/realtek-net" ] || { echo "ERROR: Phoebus-SDK submodule missing. Run: git submodule update --init"; exit 1; }

# --- 0. host tool preflight (fail fast, not 10 minutes into the build) ---
missing=""
for t in make gcc git bison flex bc mkimage lzma; do
	command -v "$t" >/dev/null 2>&1 || missing="$missing $t"
done
if [ -n "$missing" ]; then
	echo "ERROR: missing host tools:$missing"
	echo "  Arch/Artix : sudo pacman -S base-devel bc uboot-tools xz"
	echo "  Debian/Ubu : sudo apt install build-essential bc u-boot-tools xz-utils flex bison"
	echo "  (mkimage = uboot-tools/u-boot-tools; bc = kernel timeconst; lzma = xz-utils)"
	exit 1
fi

# --- 1. toolchain (downloaded by the SDK, not committed) ---
"$SDK/scripts/fetch-toolchain.sh" "$BSP/toolchain"
export PATH="$BSP/toolchain/mips32--glibc--stable-2025.08-1/bin:$PATH"
export ARCH=mips CROSS_COMPILE
# Keep builder identity out of distributable kernel metadata.
export KBUILD_BUILD_USER=builder KBUILD_BUILD_HOST=build

# --- 2. pristine kernel ---
# Mainline release candidates are taken from Linus's official kernel.org Git
# tree. Stable releases retain the faster CDN tarball path. Keep an immutable
# pristine cache and reconstruct the disposable build tree for every run.
mkdir -p "$WORK/pristine"; cd "$WORK"
if [ ! -d "$PRISTINE" ]; then
    if [ -n "$KERNEL_MIRROR_URL" ]; then
        git clone --depth 1 --branch "v$KVER" --single-branch "$KERNEL_MIRROR_URL" "$PRISTINE"
    else
	case "$KVER" in
	*-rc*) git clone --depth 1 --branch "v$KVER" --single-branch \
		       https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git \
		       "$PRISTINE" ;;
	*) if [ -f "linux-$KVER.tar.xz" ] || curl -fL --retry 3 -O \
		"https://cdn.kernel.org/pub/linux/kernel/v$KMAJ.x/linux-$KVER.tar.xz"; then
			mkdir -p "$PRISTINE"
			tar xf "linux-$KVER.tar.xz" -C "$PRISTINE" --strip-components=1
		else
			# New release tags can precede the CDN tarball publication.
			git clone --depth 1 --branch "v$KVER" --single-branch \
				https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git "$PRISTINE"
		fi ;;
	esac
    fi
fi
EXPECTED_KVER="$KVER"
case "$KVER" in
*-rc*) EXPECTED_KVER="${KVER%%-rc*}.0-rc${KVER##*-rc}" ;;
*.*.*) ;;
*) EXPECTED_KVER="$KVER.0" ;;
esac
test "$(make -s -C "$PRISTINE" kernelversion)" = "$EXPECTED_KVER" || {
	echo "ERROR: pristine cache is not Linux $KVER: $PRISTINE" >&2
	exit 1
}
if [ "$KVER" = 7.4 ] && [ -d "$PRISTINE/.git" ]; then
    test "$(git -C "$PRISTINE" rev-parse HEAD)" = 87b69755cfd30f028f8f8822a7f1ea88036f7d88 || {
        echo 'ERROR: Linux 7.4 cache does not match the reviewed release tag' >&2
        exit 1
    }
fi
if [ "$KVER" = 7.4-rc3 ]; then
    EXPECTED_COMMIT=aebb7274476403040d582c61478df8f4a7bf9cd3
    test "$(git -C "$PRISTINE" rev-parse HEAD)" = "$EXPECTED_COMMIT" || {
        echo 'ERROR: Linux 7.4-rc3 cache does not match the reviewed release tag' >&2
        exit 1
    }
fi
if [ "$KVER" = 7.4-rc5 ]; then
    EXPECTED_COMMIT=fe6ff8d5d675c01793b9f051d16055dd4aa75244
    test "$(git -C "$PRISTINE" rev-parse HEAD)" = "$EXPECTED_COMMIT" || {
        echo 'ERROR: Linux 7.4-rc5 cache does not match the reviewed release tag' >&2
        exit 1
    }
fi
rm -rf "$K"
cp -a --reflink=auto "$PRISTINE" "$K"

# Catch upstream header additions before userspace and full kernel compilation.
python3 "$BSP/tools/check-overlay-headers.py" "$PRISTINE" "$BSP/overlay"

# --- 3. graft pristine vendor SoC code (must match the baseline the overlay was cut against) ---
cp -a "$SDK/vendor/realtek-net/."                                "$K/drivers/net/ethernet/realtek/"
# Wi-Fi. This also replaces drivers/net/wireless/realtek/{Kconfig,Makefile} with
# the vendor pair that source/build g6_wifi_driver (5GHz RTL8832BR) and rtl8192cd
# (2.4GHz RTL8192F). Without it the overlay still drops its handful of modified
# driver files into the tree, but upstream's Kconfig never sources them, so the
# symbols do not exist, olddefconfig silently discards CONFIG_RTLWIFI6 /
# CONFIG_RTL8192CD from our defconfig, and the build succeeds with no Wi-Fi at
# all -- vmlinux 33MB instead of 136MB and not one driver symbol in it.
# The comment that used to sit here said the SDK had no Wi-Fi drivers; that was
# true at 73627f6 and stopped being true at 2e1f9b3.
cp -a "$SDK/vendor/realtek-wireless/."                           "$K/drivers/net/wireless/realtek/"
cp -a "$SDK/vendor/platform/arch/mips/rtl9607c"                  "$K/arch/mips/"
mkdir -p "$K/arch/mips/boot/dts/realtek"
cp -a "$SDK/vendor/platform/arch/mips/boot/dts/realtek/."        "$K/arch/mips/boot/dts/realtek/"
cp -a "$SDK/vendor/platform/arch/mips/include/asm/mach-rtl960xc" "$K/arch/mips/include/asm/"
cp -a "$SDK/vendor/platform/drivers/clk/realtek"                 "$K/drivers/clk/"
cp -a "$SDK/vendor/platform/drivers/gpio/gpio-rtk-soc.c"         "$K/drivers/gpio/"
cp -a "$SDK/vendor/platform/drivers/watchdog/rtl819x_wdt.c"      "$K/drivers/watchdog/"
cp -a "$SDK/vendor/include/net/rtl"                              "$K/include/net/"
cp -a "$SDK/vendor/include/soc/cortina"                          "$K/include/soc/"
cp -a "$SDK/vendor/include/dt-bindings/soc/9607xc_irqs.h"        "$K/include/dt-bindings/soc/"

# --- 4. apply the current port: overlay the ported versions of changed files ---
# (overlay/ holds the exact ported sources — robust against the CRLF/fuzz that a
#  unified-diff patch trips on; docs/port-vs-upstream-*.diff is the human changelog)
cp -a "$BSP/overlay/." "$K/"
if [ "$KVER" = 7.4 ]; then
    patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/linux-7.4-overlay-sync.patch"
    export LOCALVERSION=""
fi
python3 "$BSP/tools/prepare-kbuild.py" "$K"
test "$(make -s -C "$K" kernelversion)" = "$EXPECTED_KVER" || {
    echo 'ERROR: BSP integration changed the requested kernel release' >&2
    exit 1
}
if [ -z "${RADIO_CALIBRATION_JSON:-}" ] && [ -f "$SDK/secrets/radio-calibration.json" ]; then
    RADIO_CALIBRATION_JSON="$SDK/secrets/radio-calibration.json"
fi
python3 -I "$SDK/tests/wireless-static-dedup.py" --check-only
python3 "$BSP/tools/embed-radio-calibration.py" "$K" ${RADIO_CALIBRATION_JSON:+"$RADIO_CALIBRATION_JSON"}
patch -d "$K" -p1 < "$BSP/patches/proc-entry-inode-id.patch"
patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl9607c-igmp-proc-api.patch"
patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/kmemleak-boot-pool-reclaim.patch"
patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/sched-mm-cid-lazy-irq-work.patch"
patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl9607c-fc-timer-cache.patch"
patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl9607c-runtime-sections-keep.patch"
patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl9607c-ubifs-zstd-on-demand.patch"
patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl9607c-large-sheaves.patch"
patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl9607c-compact-amsdu.patch"
if [ "$KVER" = 7.4 ]; then
    patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl9607c-compact-command.patch"
fi
# The combined trial keeps the 1.52 5 GHz pool when testing 2.4 GHz.
for band in 5g 2g; do
    if [ "$RX_TRIAL" = "$band" ] || [ "$RX_TRIAL" = both ]; then
        patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl9607c-rx-trial-$band.patch"
    fi
done

case "$NET_TRIAL" in
    memory|all)
        for name in rtl9607c-defer-tun-pfifo rtl9607c-exact-deflate rtl9607c-pptp-on-demand \
                    rtl9607c-fc-pool-lifetime rtl9607c-fc-work-rings rtl9607c-fc-compact-tables \
                    rtl8832br-rf-storage rtl8832br-packet-queues; do
            patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/$name.patch"
        done ;;
esac
case "$NET_TRIAL" in
    latency|all)
        patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl8832br-amsdu-deadlines.patch" ;;
esac
case "$NET_TRIAL" in
    range|all)
        patch --batch --forward --fuzz=0 -d "$K" -p1 < "$BSP/patches/rtl8832br-amsdu-rates.patch" ;;
esac

# --- 5. rootfs (BEFORE the kernel: the initramfs is baked in during the kernel build) ---
if [ -z "$SKIP_USERSPACE" ]; then
    "$SDK/rootfs/build-rootfs.sh" "$WORK/rootfs-tree"
else
    # A kernel-only iteration must retain the complete previous userspace.
    # Rebuilding just BusyBox here used to erase management/network programs.
    python3 "$SDK/rootfs/validate-rootfs.py" "$WORK/rootfs-tree"
fi

# --- 5b. BSP-7 network userspace -------------------------------------------
# The SDK builds the shared BusyBox/s6 rootfs and now installs its tracked /usr
# skeleton (and can build wireless_tools when its source is available). BSP-7
# still owns the network-facing third-party build here: hostapd/libnl, iptables,
# dropbear/libxcrypt, dnsmasq and the vendor wireless_tools fallback.
# Set SKIP_USERSPACE=1 only for kernel iteration; that image is not a complete
# router userspace. VENDOR_SDK points at the unpacked Realtek GPL drop.
if [ -z "$SKIP_USERSPACE" ]; then
	"$BSP/tools/build-userspace.sh" "$WORK/rootfs-tree"
fi

# Firmware is paired with this source snapshot, even for incremental userspace builds.
python3 "$BSP/tools/build-bsp-firmware.py" --vendor "$SDK/vendor/realtek-wireless" \
    --output "$WORK/rootfs-tree/lib/firmware"

if [ "$NAND_LAYOUT" = single ]; then
    [ -n "${RADIO_CALIBRATION_JSON:-}" ] && [ -s "$RADIO_CALIBRATION_JSON" ] || {
        echo 'Single-layout migration requires the verified private board calibration input' >&2
        exit 1
    }
    python3 "$BSP/tools/nand-layout/provision-identity.py" "$WORK/rootfs-tree" "$RADIO_CALIBRATION_JSON"
    printf 'system\n' > "$WORK/rootfs-tree/etc/nand-data-partition"
else
    printf 'ubi_device_1\n' > "$WORK/rootfs-tree/etc/nand-data-partition"
fi

# --- 6. configure + build ---
cp "$BSP/configs/rtl9607c.config" "$K/.config"
if [ "$NAND_LAYOUT" = single ]; then
    "$K/scripts/config" --file "$K/.config" -e RTL9607C_SINGLE_UBI_LAYOUT
else
    "$K/scripts/config" --file "$K/.config" -d RTL9607C_SINGLE_UBI_LAYOUT
fi
map_system=0
if [ "${MAP_SYSTEM:-0}" = 1 ]; then
    [ "$NAND_LAYOUT" = single ] && [ "$BOOT_COMPRESSION" = gz ] || {
        echo 'MAP_SYSTEM requires single-volume gzip firmware' >&2
        exit 1
    }
    map_system=1
    "$K/scripts/config" --file "$K/.config" -e MD -e BLK_DEV_DM -e MEMFD_CREATE
fi
if [ "${CPUFREQ_SCAFFOLD:-0}" = 1 ]; then
    (cd "$K" && scripts/kconfig/merge_config.sh -m .config "$BSP/configs/cpufreq.config")
fi
if [ "$PROFILE_MEMORY" = 1 ]; then
    (cd "$K" && scripts/kconfig/merge_config.sh -m .config "$BSP/configs/memory-profile.config")
fi
# Point the built-in initramfs at the rootfs we just built. This overrides any
# CONFIG_INITRAMFS_SOURCE value in the committed config (which must NOT carry a
# machine-specific absolute path — that was a portability bug). Keep this
# relative in the generated config too: IKCONFIG embeds it in the image.
sed -i 's|^CONFIG_INITRAMFS_SOURCE=.*|CONFIG_INITRAMFS_SOURCE="../rootfs-tree ../../sdk/rootfs/initramfs-devnodes.txt"|' "$K/.config"
# host bc is required by the kernel build; the SDK ships a fallback if the host lacks it
command -v bc >/dev/null 2>&1 || export PATH="$SDK/tools/hostbin:$PATH"
make -C "$K" olddefconfig
# FleetConntrack is deliberately a module so a bad accelerated path can be
# removed without rebooting the router.  Install only the resulting module in
# the initramfs; the normal module install machinery would copy every enabled
# module and needlessly inflate this diagnostic image.
make -C "$K" -j"$JOBS" "uImage.$BOOT_COMPRESSION"
make -C "$K" -j"$JOBS" \
	drivers/net/ethernet/realtek/rtl86900/FleetConntrackDriver/rtk_fc.ko
KREL=$(make -s -C "$K" kernelrelease)
printf '%s\n' "$KREL" > "$WORK/rootfs-tree/etc/kernel-release"
FC_KO=$(find "$K/drivers/net/ethernet/realtek/rtl86900/FleetConntrackDriver" \
	-name rtk_fc.ko -print -quit)
[ -n "$FC_KO" ] || { echo "ERROR: CONFIG_RTK_L34_FC_KERNEL_MODULE did not produce rtk_fc.ko" >&2; exit 1; }
MODDIR="$WORK/rootfs-tree/lib/modules/$KREL/kernel/drivers/net/ethernet/realtek"
mkdir -p "$MODDIR"
cp "$FC_KO" "$MODDIR/rtk_fc.ko"
printf 'kernel/drivers/net/ethernet/realtek/rtk_fc.ko:\n' > "$WORK/rootfs-tree/lib/modules/$KREL/modules.dep"
# Programs stay compressed in RAM; /etc, /run, /tmp and /var remain writable.
# Preserve the normal staging tree for incremental rebuilds and inspection.
sh "$BSP/tools/build-rescue.sh"
if grep -q '^CONFIG_NET_SCH_CAKE=m$' "$K/.config"; then
	make -C "$K" -j"$JOBS" net/sched/sch_cake.ko
	install -D -m 0644 "$K/net/sched/sch_cake.ko" "$WORK/rootfs-tree/lib/modules/$KREL/kernel/net/sched/sch_cake.ko"
else
	rm -f "$WORK/rootfs-tree/lib/modules/$KREL/kernel/net/sched/sch_cake.ko"
fi
if command -v depmod >/dev/null 2>&1; then
	cp "$K/modules.builtin" "$K/modules.builtin.modinfo" "$WORK/rootfs-tree/lib/modules/$KREL/"
	printf 'kernel/drivers/net/ethernet/realtek/rtk_fc.ko\n' > "$WORK/rootfs-tree/lib/modules/$KREL/modules.order"
	depmod -b "$WORK/rootfs-tree" "$KREL"
fi
# Immutable distribution label; it must not be masked by persistent /etc.
FIRMWARE_RELEASE=${FIRMWARE_RELEASE:-$KVER}
case "$FIRMWARE_RELEASE" in ''|*[!A-Za-z0-9._+-]*) echo 'Invalid firmware release label' >&2; exit 1 ;; esac
printf '%s\n' "$FIRMWARE_RELEASE" > "$WORK/rootfs-tree/usr/share/firmware-release"
set -- "$WORK/rootfs-tree" "$WORK/ram-rootfs" "$WORK/rescue/busybox-static" --kernel-config "$K/.config"
if [ "$map_system" = 1 ]; then
    # This toolchain predates LOOP_CONFIGURE. Use the target kernel's ABI.
    mkdir -p "$WORK/map-uapi/linux"
    cp "$K/include/uapi/linux/loop.h" "$WORK/map-uapi/linux/"
    "${CROSS_COMPILE}gcc" -Wall -Wextra -Werror -Os -static -s -I"$WORK/map-uapi" \
        -Wl,--gc-sections -fstack-protector-strong "$BSP/tools/system-map.c" -o "$WORK/rescue/system-map"
    set -- "$@" --system-map "$WORK/rescue/system-map"
fi
python3 "$BSP/tools/pack-ram-rootfs.py" "$@"
sed -i 's|^CONFIG_INITRAMFS_SOURCE=.*|CONFIG_INITRAMFS_SOURCE="../ram-rootfs ../../sdk/rootfs/initramfs-devnodes.txt"|' "$K/.config"
if [ "$BOOT_COMPRESSION" = gz ]; then
    # The programs are already compressed in SquashFS. Let the outer gzip
    # stream compress the archive headers and writable skeleton once.
    "$K/scripts/config" --file "$K/.config" -d INITRAMFS_COMPRESSION_GZIP -e INITRAMFS_COMPRESSION_NONE
fi
make -C "$K" olddefconfig
# The first link supplies Module.symvers. Force regeneration of the embedded
# archive now that rtk_fc.ko has been installed into its source directory.
rm -f "$K/usr/initramfs_data.cpio" "$K/usr/initramfs_data.cpio.lz4" \
	"$K/usr/initramfs_inc_data"
make -C "$K" -j"$JOBS" "uImage.$BOOT_COMPRESSION"

# --- 7. package ---
if [ "$map_system" = 1 ]; then
    src="$K/arch/mips/boot/uImage.gz"
    python3 "$BSP/tools/map-system.py" "$src" "$WORK/ram-rootfs/system.sqfs" "$src.mapped"
    mv "$src.mapped" "$src"
fi
if [ "$PROFILE_MEMORY" = 1 ]; then
    python3 "$BSP/tools/check-memory-profile.py" "$K/arch/mips/boot/uImage.$BOOT_COMPRESSION"
fi
# (initramfs is baked in via CONFIG_INITRAMFS_SOURCE; for a separate squashfs+vm.img
#  use the SDK image tools — see README)
python3 "$BSP/tools/check-kernel-image.py" "$K/arch/mips/boot/uImage.$BOOT_COMPRESSION" \
    --release "$KREL" --system-map "$K/System.map"
mkdir -p "$BSP/images"
cp "$K/arch/mips/boot/uImage.$BOOT_COMPRESSION" "$BSP/images/$IMAGE_NAME.next"
mv "$BSP/images/$IMAGE_NAME.next" "$BSP/images/$IMAGE_NAME"
if grep -q '^CONFIG_KEXEC=y$' "$K/.config"; then
    # MIPS kexec loaders use ELF program segments; retain a stripped companion.
    "${CROSS_COMPILE}objcopy" --strip-debug "$K/vmlinux" "$BSP/images/vmlinux-$KVER-test.elf.next"
    mv "$BSP/images/vmlinux-$KVER-test.elf.next" "$BSP/images/vmlinux-$KVER-test.elf"
    gzip -n -c "$BSP/images/vmlinux-$KVER-test.elf" > "$BSP/images/vmlinux-$KVER-test.elf.gz.next"
    mv "$BSP/images/vmlinux-$KVER-test.elf.gz.next" "$BSP/images/vmlinux-$KVER-test.elf.gz"
fi
# The rootfs is baked into the kernel, so uImage IS the initramfs image. The
# TFTP/boot scripts in use fetch it as `uImage-initramfs`, so publish that name
# too. A SYMLINK, deliberately, not a copy: a stale second copy that some step
# forgets to refresh has already cost real flash cycles, and a link cannot go
# stale relative to what it points at.
if [ "$IMAGE_NAME" = uImage ]; then ln -sfn uImage "$BSP/images/uImage-initramfs"; fi
echo
echo "Build complete: $BSP/images/$IMAGE_NAME  (load 0x80001000)"
echo "               (versioned test outputs preserve the current TFTP image)"
echo "RAM-boot test on the board (no flash writes):"
echo '  U-Boot> setenv bootargs console=ttyS0,${baudrate} loglevel=8 rdinit=/init maintenance=1'
echo '  U-Boot> loady 0x84000000 && iminfo 0x84000000 && bootm 0x84000000'
echo "  Send images/$IMAGE_NAME via YMODEM. Maintenance leaves normal services stopped."
