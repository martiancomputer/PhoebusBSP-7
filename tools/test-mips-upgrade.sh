#!/bin/sh
# Exercise the actual MIPS merger and s6 compiler against two staged trees.
# All changes are confined to disposable copies in a private user namespace.
set -eu
[ "$#" -eq 2 ] || { echo 'usage: test-mips-upgrade.sh OLD-ROOT NEW-ROOT' >&2; exit 2; }
if [ "$(id -u)" != 0 ]; then
    exec unshare -Ur sh "$0" "$@"
fi
umask 077
old=$(realpath "$1/usr/share/factory/etc")
root=$(realpath "$2")
new=$root/usr/share/factory/etc
qemu=${QEMU_MIPS:-qemu-mips}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/upgrade.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cp -a "$old" "$tmp/old"
cp -a "$old" "$tmp/active"
mkdir -p "$tmp/next" "$tmp/active/ssh-keys/admin"
printf '\n# CLI change\n' >>"$tmp/active/hostapd.conf"
printf '\n# CLI change\n' >>"$tmp/active/phoebus/gpio.conf"
printf 'preserved-fixture\n' >"$tmp/active/ssh-keys/admin/authorized_keys"
for path in hostapd.conf phoebus/gpio.conf ssh-keys/admin/authorized_keys shadow; do
    sha256sum "$tmp/active/$path" >> "$tmp/digests"
done
"$qemu" -L "$root" "$root/usr/libexec/persistent-tree" merge "$new" "$tmp/old" "$tmp/active" "$tmp/next"
sha256sum --status -c "$tmp/digests"
# Catch a directory scan that silently returned zero or incomplete entries.
diff -qr --no-dereference "$new" "$tmp/next"
for path in s6/source/dnsmasq/run s6/sv/adguard/run s6/sv/access-guard/run s6/scripts/ssh-policy s6/scripts/adguard-control-policy; do
    cmp "$new/$path" "$tmp/active/$path"
    [ "$(stat -c %a "$tmp/active/$path")" = 755 ]
done
"$qemu" -L "$root" "$root/bin/s6-rc-compile" "$tmp/compiled" "$tmp/active/s6/source"
"$qemu" -L "$root" "$root/bin/s6-rc-db" -c "$tmp/compiled" list all > "$tmp/list"
for svc in wan ethernet nat dnsmasq dropbear hostapd hostapd-2g udhcpd ok-all; do
    grep -qx "$svc" "$tmp/list"
done
echo 'PASS MIPS defaults migration, synthetic CLI edits and authorized keys, shadow, service definitions and compiled s6 graph'
