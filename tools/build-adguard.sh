#!/bin/sh
# Fetch the selected official big-endian MIPS soft-float engine. Verify before
# extraction; never execute the downloaded target executable on this host.
set -eu
BSP=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
version=v1.0.2
checksum=fb411c158be0ccebb9031b82c550aa9d486444ca69e1fb6e0459e841b7bf5558
archive="$BSP/build/AdGuardHome-$version-mips-softfloat.tar.gz"
mkdir -p "$BSP/build/adguard"
if [ ! -f "$archive" ]; then
 curl --fail --location --proto '=https' --tlsv1.2 --output "$archive.tmp" \
  "https://github.com/AdguardTeam/AdGuardHome/releases/download/$version/AdGuardHome_linux_mips_softfloat.tar.gz"
 mv "$archive.tmp" "$archive"
fi
printf '%s  %s\n' "$checksum" "$archive" | sha256sum -c -
tar -xzf "$archive" -C "$BSP/build/adguard" ./AdGuardHome/AdGuardHome
binary="$BSP/build/adguard/AdGuardHome/AdGuardHome"
file "$binary"
# Verify big-endian EM_MIPS, matching the established Tailscale target.
python3 - "$binary" <<'PY'
import sys
b=open(sys.argv[1],'rb').read(20)
assert b[:7]==b'\x7fELF\x01\x02\x01' and b[18:20]==b'\x00\x08', 'unexpected ELF target'
PY
cp "$binary" "$BSP/build/AdGuardHome-mips"
wc -c "$BSP/build/AdGuardHome-mips"
sha256sum "$BSP/build/AdGuardHome-mips"

# Optional staging only. The caller must explicitly choose an AdGuard-enabled
# firmware variant; this helper never enables or starts the engine.
if [ "${1:-}" ]; then
 [ "${ADGUARD_HOME:-0}" = 1 ] || { echo 'Set ADGUARD_HOME=1 to stage the optional engine' >&2; exit 1; }
 install -Dm0755 "$BSP/build/AdGuardHome-mips" "$1/usr/sbin/AdGuardHome"
fi
