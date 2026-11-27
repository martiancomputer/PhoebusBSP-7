#!/bin/sh
# Cross-build initial precompiled packages on the build host.
set -eu
BSP=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
WORK="$BSP/build/rpk-catalog"
STAGING="$BSP/build/userspace/staging"
export PATH="$BSP/toolchain/mips32--glibc--stable-2025.08-1/bin:$PATH"
export CC=mips-buildroot-linux-gnu-gcc AR=mips-buildroot-linux-gnu-ar RANLIB=mips-buildroot-linux-gnu-ranlib
export CFLAGS='-Os -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64 -fstack-protector-strong'
HOST=$($CC -dumpmachine)
mkdir -p "$WORK/dl" "$WORK/src" "$WORK/payload"
fetch() {
 name=$1 url=$2 checksum=$3
 if ! echo "$checksum  $WORK/dl/$name" | sha256sum -c - >/dev/null 2>&1; then curl -fL --retry 3 -o "$WORK/dl/$name" "$url"; fi
 echo "$checksum  $WORK/dl/$name" | sha256sum -c - >/dev/null
 folder=${name%.tar.*}
 if [ ! -d "$WORK/src/$folder" ]; then mkdir "$WORK/src/$folder"; tar xf "$WORK/dl/$name" -C "$WORK/src/$folder" --strip-components=1; fi
}
case ${1:?package name or fetch required} in
 fetch)
 fetch jq-1.8.2.tar.gz https://github.com/jqlang/jq/releases/download/jq-1.8.2/jq-1.8.2.tar.gz 71b8d6e8f5fe81f6c6d0d110e3892251f6ce76ed095abd315e26e6e1193af3af
 fetch ethtool-7.2.tar.xz https://www.kernel.org/pub/software/network/ethtool/ethtool-7.2.tar.xz 44256ddf4631ed08d816b7b8725f4b2e0f05e96b8c7ca64ee5c81449da2b6507
 fetch iperf-3.22.1.tar.gz https://downloads.es.net/pub/iperf/iperf-3.22.1.tar.gz de018b5252e2a7068c89fac8b35a295d83334f2b7814aa9532a2a8107b04a4a9
 exit 0;;
 jq)
 cd "$WORK/src/jq-1.8.2"
 ./configure --host="$HOST" --prefix=/usr/local --disable-shared --enable-static --with-oniguruma=builtin --disable-docs --disable-maintainer-mode
 make -j2
 BINARY="$PWD/jq"; LICENSE="$PWD/COPYING";;
 ethtool)
 cd "$WORK/src/ethtool-7.2"
 ./configure --host="$HOST" --prefix=/usr/local --enable-netlink \
   MNL_CFLAGS="-I$STAGING/include" MNL_LIBS="$STAGING/lib/libmnl.a"
 make -j2
 BINARY="$PWD/ethtool"; LICENSE="$PWD/COPYING";;
 iperf3)
 cd "$WORK/src/iperf-3.22.1"
 ./configure --host="$HOST" --prefix=/usr/local --disable-shared --enable-static --with-openssl="$STAGING" \
   CPPFLAGS="-I$STAGING/include" LDFLAGS="-L$STAGING/lib" LIBS=-latomic
 make -j2
 BINARY="$PWD/src/iperf3"; LICENSE="$PWD/LICENSE";;
 *) echo 'unknown package' >&2; exit 1;;
esac
DEST="$WORK/payload/$1/usr/local"
mkdir -p "$DEST/bin" "$DEST/share/licenses/$1"
install -m0755 "$BINARY" "$DEST/bin/$1"
mips-buildroot-linux-gnu-strip "$DEST/bin/$1"
python3 - "$DEST/bin/$1" <<'PY_RPATH'
from pathlib import Path
import subprocess
import sys
path=Path(sys.argv[1])
old=subprocess.check_output(['patchelf','--print-rpath',str(path)]).strip()
if old:
    subprocess.run(['patchelf','--remove-rpath',str(path)],check=True)
    data=path.read_bytes()
    path.write_bytes(data.replace(b'\0'+old+b'\0',b'\0'*(len(old)+2)))
    assert old not in path.read_bytes(), 'Private build path remains in binary'
PY_RPATH

install -m0644 "$LICENSE" "$DEST/share/licenses/$1/LICENSE"
mips-buildroot-linux-gnu-readelf -d "$DEST/bin/$1" | sed -n '/NEEDED/p'
