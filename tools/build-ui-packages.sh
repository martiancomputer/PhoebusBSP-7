#!/bin/sh
# Verified upstream tools used by the management presentation. No auto-start,
# pairing, key generation, firewall mutation or VPN route changes occur here.
set -eu
OUT=${1:?rootfs staging directory required}
BSP=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
WORK="$BSP/build/ui-packages"
CROSS_COMPILE=${CROSS_COMPILE:-mips-buildroot-linux-gnu-}
mkdir -p "$WORK/dl" "$OUT/usr/bin" "$OUT/usr/sbin" "$OUT/sbin"
fetch() {
    file=$1 url=$2 sha=$3
    if ! echo "$sha  $WORK/dl/$file" | sha256sum -c - >/dev/null 2>&1; then
        curl -fL --retry 3 -o "$WORK/dl/$file" "$url"
    fi
    echo "$sha  $WORK/dl/$file" | sha256sum -c - >/dev/null
}
fetch wireguard-tools-1.0.20260223.tar.xz \
    https://git.zx2c4.com/wireguard-tools/snapshot/wireguard-tools-1.0.20260223.tar.xz \
    af459827b80bfd31b83b08077f4b5843acb7d18ad9a33a2ef532d3090f291fbf
fetch iproute2-7.3.0.tar.xz \
    https://www.kernel.org/pub/linux/utils/net/iproute2/iproute2-7.3.0.tar.xz \
    5c1789d290bba048a6135ed1ab81b0402dd0fb528d1f1421765c42b1fc3d6289
if [ ! -f "$WORK/wireguard/src/Makefile" ]; then
    mkdir -p "$WORK/wireguard"
    tar xf "$WORK/dl/wireguard-tools-1.0.20260223.tar.xz" -C "$WORK/wireguard" --strip-components=1
fi
CFLAGS='-Os -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64' \
make -C "$WORK/wireguard/src" -j4 CC="${CROSS_COMPILE}gcc" PLATFORM=linux \
    WITH_WGQUICK=no WITH_BASHCOMPLETION=no WITH_SYSTEMDUNITS=no
install -m 0755 "$WORK/wireguard/src/wg" "$OUT/usr/bin/wg"
if [ ! -f "$WORK/iproute2/Makefile" ]; then
    mkdir -p "$WORK/iproute2"
    tar xf "$WORK/dl/iproute2-7.3.0.tar.xz" -C "$WORK/iproute2" --strip-components=1
fi
(cd "$WORK/iproute2"
    CC="${CROSS_COMPILE}gcc" AR="${CROSS_COMPILE}ar" PKG_CONFIG=false ./configure
    CFLAGS='-Os -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64' \
    make -j4 CC="${CROSS_COMPILE}gcc" AR="${CROSS_COMPILE}ar" SUBDIRS='lib ip tc' SHARED_LIBS=n)
install -m 0755 "$WORK/iproute2/ip/ip" "$OUT/usr/sbin/ip-full"
install -m 0755 "$WORK/iproute2/tc/tc" "$OUT/sbin/tc"
for bin in "$OUT/usr/bin/wg" "$OUT/usr/sbin/ip-full" "$OUT/sbin/tc"; do
    "${CROSS_COMPILE}strip" "$bin"
done
"$BSP/tools/build-tailscale-runtime.sh" "$OUT"
mkdir -p "$OUT/usr/share/router-mgmt"
cat > "$OUT/usr/share/router-mgmt/packages.json" <<'EOF'
{"wireguard_tools":"1.0.20260223","iproute2":"7.3.0","tailscale":"1.104.5","tailscale_features":["osrouter","nattraversal","useexitnode","advertiseexitnode","advertiseroutes","useroutes","routecheck","dns","health"],"tailscale_autostart":false,"vpn_routes_changed":false,"ntp":"BusyBox outbound client, enabled by default","iw":"6.17","ipset":"7.24","ppp":"2.5.4","dhcpcd":"10.5.2","radvd":"2.21","ca_bundle":"Mozilla 2026-10-20"}
EOF

"$BSP/tools/build-config-packages.sh" "$OUT"
