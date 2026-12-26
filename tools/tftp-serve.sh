#!/bin/sh
# Serve images/ over TFTP to the board's U-Boot.
#
#   sudo ./tools/tftp-serve.sh [iface]
#
# Defaults match the RTL9607C board's isolated U-Boot link. Override them in
# tools/tftp.env when using a different lab subnet. That file is deliberately
# ignored by Git.
#
# Leave this running in its own terminal; it logs every TFTP request, so you can
# see the board connect. Ctrl-C to stop.
set -e

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
TFTP_ENV_FILE=${TFTP_ENV_FILE:-$SCRIPT_DIR/tftp.env}
[ ! -f "$TFTP_ENV_FILE" ] || . "$TFTP_ENV_FILE"

HOST_CIDR=${TFTP_HOST_CIDR:-192.168.7.2/24}
HOST=${HOST_CIDR%/*}
BOARD=${TFTP_BOARD_IP:-192.168.7.10}
BOARD_MAC=${TFTP_BOARD_MAC:-}
IMAGES=$(cd "$(dirname "$0")/../images" && pwd)

[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }

SERVER=$SCRIPT_DIR/tftp-server/tftp-server
IMAGE=${TFTP_IMAGE:-uImage}
WINDOW=${TFTP_WINDOW_SIZE:-512}
PORT=${TFTP_PORT:-1069}
case "$PORT" in ''|*[!0-9]*) echo "Invalid TFTP_PORT" >&2; exit 1 ;; esac
[ "$PORT" -ge 1 ] && [ "$PORT" -le 65535 ] ||
    { echo "TFTP_PORT must be 1..65535" >&2; exit 1; }
case "$WINDOW" in ''|*[!0-9]*) echo "Invalid TFTP_WINDOW_SIZE" >&2; exit 1 ;; esac
[ "$WINDOW" -ge 1 ] && [ "$WINDOW" -le 1024 ] ||
    { echo "TFTP_WINDOW_SIZE must be 1..1024" >&2; exit 1; }
MODE=${TFTP_MODE:-linux}
case "$MODE" in
    linux) LOAD_ADDR=0x84000000 ;;
    chainload)
        LOAD_ADDR=${TFTP_LOAD_ADDR:-}
        case "$LOAD_ADDR" in
            0x*) hex=${LOAD_ADDR#0x} ;;
            *) hex= ;;
        esac
        case "$hex" in
            ''|*[!0-9A-Fa-f]*) echo "Set TFTP_LOAD_ADDR to a verified hexadecimal RAM address" >&2; exit 1 ;;
        esac
        [ "${#hex}" -le 8 ] || { echo "TFTP_LOAD_ADDR exceeds 32 bits" >&2; exit 1; }
        [ -n "${TFTP_IMAGE:-}" ] || { echo "Chainload mode requires an explicit TFTP_IMAGE" >&2; exit 1; }
        ;;
    *) echo "TFTP_MODE must be linux or chainload" >&2; exit 1 ;;
esac
case "$IMAGE" in ''|.*|*[!A-Za-z0-9_.-]*) echo "Invalid TFTP_IMAGE" >&2; exit 1 ;; esac
[ -f "$IMAGES/$IMAGE" ] && [ ! -L "$IMAGES/$IMAGE" ] ||
    { echo "TFTP_IMAGE must name a regular file under images/" >&2; exit 1; }
[ -x "$SERVER" ] || { echo "Build the server with make -C tools/tftp-server" >&2; exit 1; }

# Cloudflare WARP installs policy-routing and nftables state that can swallow
# U-Boot's TFTP packets before they reach the server.  Stop both its system
# daemon and the invoking desktop user's relaunch units before configuring the
# isolated TFTP interface.  Missing services/processes are harmless.
stop_warp() {
	echo "warp      : stopping Cloudflare WARP"
	if command -v systemctl >/dev/null 2>&1; then
		systemctl stop warp-svc.service 2>/dev/null || true

		warp_user=${SUDO_USER:-}
		if [ -n "$warp_user" ] && [ "$warp_user" != root ]; then
			warp_uid=$(id -u "$warp_user" 2>/dev/null || true)
			if [ -n "$warp_uid" ] && command -v runuser >/dev/null 2>&1; then
				runuser -u "$warp_user" -- env \
					XDG_RUNTIME_DIR="/run/user/$warp_uid" \
					systemctl --user stop warp-daemon.service \
					warp-taskbar.service 2>/dev/null || true
			fi
		fi
	fi
	pkill -x warp-taskbar 2>/dev/null || true
	pkill -x warp-svc 2>/dev/null || true
}
stop_warp

# --- pick the interface ---------------------------------------------------
IF="${1:-}"
if [ -z "$IF" ]; then
	# prefer a USB ethernet adapter that has carrier
	for c in /sys/class/net/*; do
		i=$(basename "$c")
		case "$i" in lo|wl*|tailscale*|virbr*|docker*) continue ;; esac
		[ "$(cat "$c/carrier" 2>/dev/null)" = 1 ] && IF=$i && break
	done
fi
[ -n "$IF" ] || { echo "no wired interface with carrier; pass one explicitly" >&2
                  ip -o link | awk -F': ' '{print "  " $2}' >&2; exit 1; }

echo "interface : $IF"
echo "tftp root : $IMAGES"

# Dump the firewall. We are root here, so unlike an unprivileged check this
# cannot fail silently and be mistaken for "no rules" -- which is exactly the
# error that sent this debugging session down a blind alley. CloudflareWARP and
# similar VPN clients install nftables rules that drop anything not going out
# their tunnel, and that drop is invisible to tcpdump and to every /proc
# counter.
DIAG_DIR=$(mktemp -d /tmp/tftp-session.XXXXXXXX)
if command -v nft >/dev/null 2>&1; then
	RULES=$(nft list ruleset 2>/dev/null)
	if [ -n "$RULES" ]; then
		echo "$RULES" > "$DIAG_DIR/nft.txt"
		echo "firewall  : $(echo "$RULES" | grep -c .) lines of nftables rules -> $DIAG_DIR/nft.txt"
		echo "$RULES" | grep -nE '\b(drop|reject)\b' | head -8 | sed 's/^/            /'
	else
		echo "firewall  : nftables ruleset is empty"
	fi
fi

# --- take the interface off NetworkManager and address it -----------------
# Hand the interface back when we exit, or the box has no internet afterwards
# and it looks like this script broke networking.
PCAP=$DIAG_DIR/transfer.pcap
TCPDUMP_PID=""

# Kernel counters, sampled either side of the session.
#
# tcpdump taps at AF_PACKET, upstream of IP and netfilter, so a packet can sit
# in the capture having never reached any socket -- which is exactly what
# happened: the board's read requests were captured, and neither dnsmasq nor
# our own tftpd saw one. The deltas below say which layer ate them.
#
#   UdpNoPorts     up  -> nothing was bound to port 69
#   UdpInCsumErrors up -> corrupt on the wire
#   IpInAddrErrors up  -> wrong destination / martian
#   all flat           -> netfilter dropped it (no counter for that)
counters() { nstat -az 2>/dev/null | awk '/^(UdpNoPorts|UdpInCsumErrors|IpInAddrErrors|IpInHdrErrors)/ {print $1"="$2}'; }
C_BEFORE=$(counters)
SERVE_ROOT=
cleanup() {
	if [ -n "$SERVE_ROOT" ]; then
		rm -f -- "$SERVE_ROOT/uImage-initramfs"
		rmdir -- "$SERVE_ROOT"
	fi
	[ -n "$TCPDUMP_PID" ] && kill "$TCPDUMP_PID" 2>/dev/null
	command -v nmcli >/dev/null 2>&1 && nmcli device set "$IF" managed yes 2>/dev/null
	[ -s "$PCAP" ] && echo "capture: $PCAP ($(stat -c%s "$PCAP") bytes)"

	echo
	echo "--- kernel counter deltas over this session ---"
	after=$(counters)
	for kv in $C_BEFORE; do
		k=${kv%%=*}; b=${kv#*=}
		a=$(echo "$after" | sed -n "s/^$k=//p")
		[ -n "$a" ] && [ "$a" != "$b" ] && echo "  $k +$((a - b))"
	done
	echo "  (these counters do not report TFTP protocol errors)"
	return 0
}
trap cleanup EXIT INT TERM

if command -v nmcli >/dev/null 2>&1; then
	nmcli device set "$IF" managed no 2>/dev/null || true
	sleep 1        # let NM actually release before we touch addresses
fi
ip link set "$IF" up
ip addr flush dev "$IF"
ip addr add "$HOST_CIDR" dev "$IF"

# Turn off every receive-side offload.
#
# The board answers ARP in 0.7ms but its TFTP read request never reaches
# dnsmasq -- and ARP is the one protocol here with no checksum. If U-Boot's
# LUNA GMAC emits a wrong IP or UDP checksum, the adapter's RX offload drops
# the frame in hardware and nothing upstream ever logs it, which is exactly
# the silence we get. With offload off the kernel validates in software, and
# tcpdump below sees the frame either way.
#
# GRO/LRO go too: they coalesce segments before tcpdump taps the path, which
# would misrepresent what actually arrived on the wire.
if command -v ethtool >/dev/null 2>&1; then
	ethtool -K "$IF" rx off tx off gro off lro off tso off gso off 2>/dev/null
	echo "offloads  : rx/tx checksum, gro, lro, tso, gso -> off"
fi

# rp_filter drops replies that would leave by a different route than they came
# in on -- easy to hit with several interfaces up, and it looks exactly like the
# board's ARP going unanswered.
sysctl -qw net.ipv4.conf."$IF".rp_filter=0 2>/dev/null || true
sysctl -qw net.ipv4.conf.all.rp_filter=0   2>/dev/null || true

# --- verify before serving ------------------------------------------------
# WAIT for the link rather than sampling it. `ip link set up` above only STARTS
# autonegotiation, which takes 2-4s on gigabit; reading carrier immediately
# after always returned 0 and printed the warning below even when the link was
# seconds from coming up. That false alarm sent a whole debugging session after
# cables and switch ports while the real fault was elsewhere -- so report the
# time it took, and only call it dead after a timeout a real link cannot miss.
printf 'waiting for link on %s ' "$IF"
carrier=0
i=0
while [ "$i" -lt 100 ]; do          # 100 x 0.1s = 10s
	carrier=$(cat /sys/class/net/"$IF"/carrier 2>/dev/null || echo 0)
	[ "$carrier" = 1 ] && break
	printf '.'
	sleep 0.1
	i=$((i + 1))
done
if [ "$carrier" = 1 ]; then
	printf ' up after %s.%ss -- %s Mb/s %s duplex\n' \
		$((i / 10)) $((i % 10)) \
		"$(cat /sys/class/net/"$IF"/speed 2>/dev/null)" \
		"$(cat /sys/class/net/"$IF"/duplex 2>/dev/null)"
else
	printf '\nWARNING: still no carrier after 10s.\n'
	echo "  The cable is not in a live port, or the board has not run swcore_init"
	echo "  yet -- U-Boot only powers the switch PHYs when the network is first"
	echo "  used, so plug in and then issue the TFTP command."
fi
ip -4 -br addr show "$IF"
# Keep the saved U-Boot filename usable without following the repo symlink.
# Publish only this image for the lifetime of the server.
SERVE_ROOT=$(mktemp -d)
cp --reflink=auto -- "$IMAGES/$IMAGE" "$SERVE_ROOT/uImage-initramfs"
echo "serving image: $IMAGE as uImage-initramfs"

if [ -n "$BOARD_MAC" ]; then
	MAC_ENV="setenv ethaddr $BOARD_MAC"
else
	MAC_ENV='# setenv ethaddr <board-mac>  # optional; configure in tools/tftp.env'
fi

cat <<EOF

--- paste into U-Boot (RAM only) ---------------------
setenv ipaddr $BOARD
setenv serverip $HOST
setenv tftpdstp $PORT
$MAC_ENV
setenv tftpblocksize 1468
setenv tftpwindowsize $WINDOW
setenv tftpquiet 1
EOF

if [ "$MODE" = chainload ]; then
    printf '\ntftpboot %s uImage-initramfs\n' "$LOAD_ADDR"
    echo 'Transfer only. Check the reported size and image CRC before any handoff.'
else
    cat <<EOF
setenv fl 'tftpboot $LOAD_ADDR uImage-initramfs && iminfo $LOAD_ADDR && bootm $LOAD_ADDR'

run fl
EOF
fi
printf '\nserving (Ctrl-C to stop)...\n'

# Capture everything on the wire alongside the server, so a failed flash leaves
# evidence instead of just an absence of log lines. -p (no promisc) keeps this
# honest about what the adapter would actually have accepted; -s0 gets whole
# frames so checksums can be verified after the fact.
if command -v tcpdump >/dev/null 2>&1; then
	install -m 0600 /dev/null "$PCAP"
	tcpdump -i "$IF" -p -s 0 -w - -U > "$PCAP" 2>/dev/null &
	TCPDUMP_PID=$!
	sleep 0.5
	echo "capturing : $PCAP (pid $TCPDUMP_PID)"
fi

# Return to the shell afterward so the cleanup trap can restore the interface.
"$SERVER" --root "$SERVE_ROOT" --bind "$HOST" --port "$PORT" \
    --allow-client "$BOARD/32" --max-blksize 1468 --max-window "$WINDOW"
