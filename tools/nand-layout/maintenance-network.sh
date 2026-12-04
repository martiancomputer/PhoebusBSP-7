#!/bin/sh
# Bring up only wired LAN for payload transfer from the existing TFTP host.
set -eu
[ "$(id -u)" = 0 ] || exit 1
grep -qw maintenance=1 /proc/cmdline || { echo 'Maintenance boot required' >&2; exit 1; }
address=${1:?usage: maintenance-network ADDRESS/PREFIX}
case "$address" in *[!0-9./]*|'') exit 1 ;; esac
printf 'eth0.8\n' > /run/wan_iface
rtk-fc load 4
ip link set eth0 up
ip link add br-migrate type bridge 2>/dev/null || ip link show br-migrate >/dev/null
for port in eth0.2 eth0.3 eth0.4 eth0.5 eth0.6 eth0.7; do
 [ ! -e "/sys/class/net/$port" ] || {
  ip link set "$port" master br-migrate
  ip link set "$port" up
 }
done
ip address replace "$address" dev br-migrate
ip link set br-migrate up
echo 'Wired maintenance LAN ready; no WAN DHCP, Wi-Fi or default route started.'
