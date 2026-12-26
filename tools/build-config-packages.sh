#!/bin/sh
# Fixed upstream versions and hashes for native management adapters.
set -eu
OUT=${1:?rootfs staging directory required}
BSP=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
WORK="$BSP/build/ui-packages"
STAGING="$BSP/build/userspace/staging"
CROSS_COMPILE=${CROSS_COMPILE:-mips-buildroot-linux-gnu-}
HOST=$(${CROSS_COMPILE}gcc -dumpmachine)
export CC="${CROSS_COMPILE}gcc" AR="${CROSS_COMPILE}ar" RANLIB="${CROSS_COMPILE}ranlib"
export CFLAGS='-Os -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64 -fstack-protector-strong'
export PKG_CONFIG_LIBDIR="$STAGING/lib/pkgconfig"
mkdir -p "$WORK/dl" "$OUT/usr/sbin" "$OUT/usr/lib/pppd" "$OUT/usr/share/zoneinfo"
source_archive() {
    file=$1 url=$2 hash=$3
    if ! echo "$hash  $WORK/dl/$file" | sha256sum -c - >/dev/null 2>&1; then
        curl -fL --retry 3 -o "$WORK/dl/$file" "$url"
    fi
    echo "$hash  $WORK/dl/$file" | sha256sum -c - >/dev/null
    name=${file%%.tar.*}
    if [ ! -d "$WORK/$name" ]; then
        mkdir "$WORK/$name"
        tar xf "$WORK/dl/$file" -C "$WORK/$name" --strip-components=1
    fi
}
source_archive iw-6.17.tar.xz https://www.kernel.org/pub/software/network/iw/iw-6.17.tar.xz 7d182e498289ab39b257da6780d562e415377107f50358ee5b55b8cfe40b1e33
source_archive libmnl-1.0.5.tar.bz2 https://www.netfilter.org/projects/libmnl/files/libmnl-1.0.5.tar.bz2 274b9b919ef3152bfb3da3a13c950dd60d6e2bcd54230ffeca298d03b40d0525
source_archive ipset-7.24.tar.bz2 https://ipset.netfilter.org/ipset-7.24.tar.bz2 fbe3424dff222c1cb5e5c34d38b64524b2217ce80226c14fdcbb13b29ea36112
source_archive ppp-2.5.5.tar.gz https://codeload.github.com/ppp-project/ppp/tar.gz/refs/tags/v2.5.5 c75b2ee2cbc6f16407e2a908f5ae5802a2f8717d19a8faf0262d1bfa3cc4ba27
source_archive dhcpcd-10.5.3.tar.xz https://github.com/NetworkConfiguration/dhcpcd/releases/download/v10.5.3/dhcpcd-10.5.3.tar.xz d6ed68a8ab4abe8759c5ec35545d2b3e4abbb9bf3c184d2c7a88eb4cac887fe1
source_archive radvd-2.21.tar.xz https://github.com/radvd-project/radvd/releases/download/v2.21/radvd-2.21.tar.xz 91df2ed7faca0716bbd726a17d6467ed92fcb2b6e45b57d9e619f9686ab99e1b
(cd "$WORK/libmnl-1.0.5"
    ./configure --host="$HOST" --prefix="$STAGING" --disable-shared --enable-static
    make -j4
    make install)
(cd "$WORK/ipset-7.24"
    ./configure --host="$HOST" --prefix=/usr --with-kmod=no --disable-shared --enable-static --disable-settype-modules \
        libmnl_CFLAGS="-I$STAGING/include" libmnl_LIBS="$STAGING/lib/libmnl.a"
    make -j4 ipset_LDADD="../lib/libipset.la $STAGING/lib/libmnl.a")
install -m 0755 "$WORK/ipset-7.24/src/ipset" "$OUT/usr/sbin/ipset"
make -C "$WORK/iw-6.17" -j4 NO_PKG_CONFIG=1 \
    CFLAGS="$CFLAGS -DCONFIG_LIBNL30 -I$STAGING/include/libnl3" \
    LIBS="-L$STAGING/lib -Wl,-rpath-link,$STAGING/lib -lnl-genl-3 -lnl-3"
install -m 0755 "$WORK/iw-6.17/iw" "$OUT/usr/sbin/iw"
(cd "$WORK/ppp-2.5.5"
    autoreconf -fi
    ./configure --host="$HOST" --prefix=/usr --sysconfdir=/etc --with-plugin-dir=/usr/lib/pppd \
        --with-runtime-dir=/run --with-logfile-dir=/run --without-pam --without-pcap \
        --with-openssl="$STAGING" --disable-eaptls --disable-peap \
        CPPFLAGS="-I$STAGING/include" LDFLAGS="-L$STAGING/lib -Wl,-rpath-link,$STAGING/lib" LIBS=-latomic
    make -j4
    make -C pppd -W main.c pppd)
install -m 0755 "$WORK/ppp-2.5.5/pppd/pppd" "$OUT/usr/sbin/pppd"
install -m 0755 "$WORK/ppp-2.5.5/pppd/plugins/pppoe/.libs/pppoe.so" "$OUT/usr/lib/pppd/pppoe.so"
(cd "$WORK/dhcpcd-10.5.3"
    ./configure --host="$HOST" --prefix=/usr --sysconfdir=/etc --sbindir=/usr/sbin \
        --libexecdir=/usr/libexec --rundir=/run --dbdir=/run/dhcpcd --without-udev --disable-ipv4 --disable-ntp --disable-seccomp
    make -j4
    make DESTDIR="$OUT" install)
(cd "$WORK/radvd-2.21"
    ./configure --host="$HOST" --target="$HOST" --prefix=/usr --sysconfdir=/etc --without-check \
        --with-pidfile=/run/radvd.pid --with-configfile=/etc/radvd.conf
    make -j4)
install -m 0755 "$WORK/radvd-2.21/radvd" "$OUT/usr/sbin/radvd"
make -C "$WORK/iproute2" -j4 CC="$CC" AR="$AR" SUBDIRS='lib bridge' SHARED_LIBS=n
install -m 0755 "$WORK/iproute2/bridge/bridge" "$OUT/usr/sbin/bridge"
ln -sfn ../../sbin/tc "$OUT/usr/sbin/tc"
for bin in ipset iw pppd dhcpcd radvd bridge; do
    chmod 0755 "$OUT/usr/sbin/$bin"
    "${CROSS_COMPILE}strip" "$OUT/usr/sbin/$bin"
done
"${CROSS_COMPILE}strip" "$OUT/usr/lib/pppd/pppoe.so"
# Libtool may inherit the cross-toolchain search path from its .la files.
# Runtime libraries live under the normal firmware /lib and /usr/lib paths.
python3 - "$OUT/usr/sbin/pppd" "$OUT/usr/lib/pppd/pppoe.so" <<'PY_RPATH'
from pathlib import Path
import subprocess
import sys
for name in sys.argv[1:]:
    path = Path(name)
    old = subprocess.check_output(['patchelf', '--print-rpath', name]).strip()
    subprocess.run(['patchelf', '--remove-rpath', name], check=True)
    dynamic = subprocess.check_output(['readelf', '-d', name])
    if b'(RPATH)' in dynamic or b'(RUNPATH)' in dynamic:
        raise SystemExit('Runtime search path removal failed')
    if old:
        data = path.read_bytes()
        # The removed tag can leave an unused string in .dynstr. Erase that
        # exact orphaned string without changing ELF offsets or live entries.
        data = data.replace(b'\0' + old + b'\0', b'\0' * (len(old) + 2))
        path.write_bytes(data)
PY_RPATH
# The three selectable zones come from the host's packaged IANA database.
for zone in UTC Asia/Kolkata Europe/London; do
    mkdir -p "$OUT/usr/share/zoneinfo/$(dirname "$zone")"
    install -m 0644 "/usr/share/zoneinfo/$zone" "$OUT/usr/share/zoneinfo/$zone"
done

CAFILE="$WORK/dl/cacert-2026-12-03.pem"
CAHASH=e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12
if ! echo "$CAHASH  $CAFILE" | sha256sum -c - >/dev/null 2>&1; then
    curl -fL --retry 3 -o "$CAFILE" https://curl.se/ca/cacert-2026-12-03.pem
fi
echo "$CAHASH  $CAFILE" | sha256sum -c - >/dev/null
mkdir -p "$OUT/etc/ssl/certs"
install -m 0644 "$CAFILE" "$OUT/etc/ssl/certs/ca-certificates.crt"
