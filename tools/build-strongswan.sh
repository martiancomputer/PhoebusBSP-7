#!/bin/bash
# Build the IKEv2 control plane against the BSP's pinned OpenSSL.
set -euo pipefail
umask 022
out=$(realpath "$1")
ssl=$(realpath "$2")
work=$(realpath -m "$3")
version=6.2.0
sha=d67e527b9d5c4293e5f018e58736e2617f51a2c1761665ca1b6ff34cf3a0421c
mkdir -p "$work"
cd "$work"
tarball=strongswan-$version.tar.bz2
if [ ! -f "$tarball" ]; then
    curl -fsSL --proto '=https' --retry 3 "https://download.strongswan.org/$tarball" -o "$tarball.tmp"
    echo "$sha  $tarball.tmp" | sha256sum -c -
    mv "$tarball.tmp" "$tarball"
fi
echo "$sha  $tarball" | sha256sum -c -
: "${CROSS_COMPILE:?set the MIPS toolchain prefix}"
build=$(mktemp -d "$work/ike.XXXXXXXX")
cd "$build"
tar -xjf "../$tarball" --strip-components=1
export CC="$CROSS_COMPILE"gcc AR="$CROSS_COMPILE"ar RANLIB="$CROSS_COMPILE"ranlib STRIP="$CROSS_COMPILE"strip
export CFLAGS="-Os -march=mips32r2 -mtune=interaptiv -ffunction-sections -fdata-sections -ffile-prefix-map=$build=. -fstack-protector-strong"
export CPPFLAGS="-I$ssl/include -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64"
export LIBS="-latomic"
export LDFLAGS="-L$ssl/lib -Wl,--gc-sections,-z,relro,-z,now"
export PKG_CONFIG_LIBDIR="$ssl/lib/pkgconfig"
./configure --host="$("$CC" -dumpmachine)" --prefix=/usr --sysconfdir=/etc \
    --with-ipseclibdir=/usr/lib --with-ipsecdir=/usr/libexec \
    --with-piddir=/run/ipsec --with-swanctldir=/run/ipsec/conf \
    --with-strongswan-conf=/etc/strongswan.conf --disable-defaults --enable-monolithic \
    --enable-charon --enable-swanctl --enable-ikev2 --enable-vici --enable-kernel-netlink \
    --enable-socket-default --enable-random --enable-nonce --enable-openssl \
    --enable-pem --enable-pkcs1 --enable-pkcs8 --enable-x509 --enable-constraints \
    --enable-revocation --enable-pubkey --enable-kdf --enable-hmac --enable-counters \
    --disable-static --enable-shared --enable-silent-rules
# Use target loader defaults instead of embedding host library paths.
sed -i 's/^hardcode_libdir_flag_spec=.*/hardcode_libdir_flag_spec=""/;s/^hardcode_into_libs=.*/hardcode_into_libs=no/;s/^runpath_var=.*/runpath_var=/' libtool
make -j"${JOBS:-3}"
for file in src/{charon/.libs/charon,swanctl/.libs/swanctl,libstrongswan/.libs/libstrongswan.so.0,libcharon/.libs/libcharon.so.0,libcharon/plugins/vici/.libs/libvici.so.0}; do
    test -s "$file"
    case "$file" in
        */charon) dest=/usr/libexec/charon ;;
        */swanctl) dest=/usr/sbin/swanctl ;;
        *) dest=/usr/lib/$(basename "$file") ;;
    esac
    install -D -m755 "$file" "$out$dest"
    "$STRIP" "$out$dest"
    if "${CROSS_COMPILE}readelf" -d "$out$dest" | grep -E 'RPATH|RUNPATH'; then exit 1; fi
done
install -Dm644 COPYING "$out/usr/share/licenses/strongswan/COPYING"
