#!/bin/sh
# Export selected persistent state. This is configuration migration, not a NAND dump.
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
[ "$(id -u)" = 0 ] || { echo 'Run as root on the installed router' >&2; exit 1; }
[ -s /data/config/confirmed.bin ] || { echo 'No confirmed configuration snapshot found' >&2; exit 1; }
work=/tmp/system-migration-export
umask 077
mkdir "$work" || { echo 'Export directory already exists; inspect it before retrying' >&2; exit 1; }
set --
for directory in config credentials tailscale rpk xpkg; do
 [ ! -L "/data/$directory" ] || exit 1
 [ ! -d "/data/$directory" ] || set -- "$@" "$directory"
done
size=$(du -sk /data/config /data/credentials /data/tailscale /data/rpk /data/xpkg 2>/dev/null | awk '{sum+=$1} END {print sum+0}')
[ "$size" -le 7168 ] || { echo 'Export exceeds the bounded initial-migration limit; use a reviewed streaming export' >&2; exit 1; }
if [ -d /run/rpk ]; then
 exec 9>/run/rpk/lock
 /bin/busybox flock -n 9 || { echo 'A package transaction is active; retry after it completes' >&2; exit 1; }
fi
for service in mgmtd tailscaled; do
 [ ! -d "/run/service/$service" ] || {
  s6-svc -d "/run/service/$service"
  s6-svwait -d -t 5000 "/run/service/$service"
 }
done
sync
tar -cf "$work/config.tar.part" -C /data "$@"
[ "$(wc -c < "$work/config.tar.part")" -le 8388608 ] || exit 1
mv "$work/config.tar.part" "$work/config.tar"
(cd "$work" && sha256sum config.tar > SHA256SUMS)
# Keep the export private while permitting the normal SSH account to copy it.
chown admin:admin "$work" "$work/config.tar" "$work/SHA256SUMS"
echo 'Export ready in /tmp/system-migration-export; copy it privately to the host.'
echo 'Management and Tailscale are stopped. Kernel, bootloader and partition layout are unchanged.'
