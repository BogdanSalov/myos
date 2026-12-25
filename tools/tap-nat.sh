#!/bin/sh
#
# tools/tap-nat.sh [tap [address/len [user]]]: the tap interface of make run QEMU_NET=tap,
# and the guest on it reaches the internet through this Linux host and can get its
# address by DHCP. Run as root (make tap-nat does sudo). Undo: reboot, or
# ip link del <tap> and the iptables commands below with -D
#
#   - the tap, if it doesn't exist: owned by user (default: the one who ran sudo),
#     with the host's address (default 192.168.56.1/24, the guest's gateway), up
#   - IP forwarding on, NAT (masquerade) of the tap's subnet out of the
#     interface of the default route (firewalld if it runs, else iptables)
#   - if dnsmasq is installed: a DHCP server on the tap (addresses .100-.200 of
#     its /24, the tap's address as router and DNS: dnsmasq forwards the
#     queries to the host's own DNS). Then: make run QEMU_NET=tap NET_IP=dhcp
#
set -e
TAP=${1:-tap0}
TAP_ADDR=${2:-192.168.56.1/24}
TAP_USER=${3:-${SUDO_USER:-root}}
if ! ip link show dev "$TAP" >/dev/null 2>&1; then
    ip tuntap add dev "$TAP" mode tap user "$TAP_USER"
    ip addr add "$TAP_ADDR" dev "$TAP"
    echo "tap-nat: made $TAP ($TAP_ADDR, user $TAP_USER)"
fi
ip link set "$TAP" up
ADDR=$(ip -4 -o addr show dev "$TAP" | awk '{print $4; exit}')         # 192.168.56.1/24
[ -n "$ADDR" ] || { echo "tap-nat: $TAP has no IPv4 address (ip addr add $TAP_ADDR dev $TAP)"; exit 1; }
HOST=${ADDR%/*}
NET=$(ip -4 -o route show dev "$TAP" proto kernel | awk '{print $1; exit}')   # 192.168.56.0/24
UP=$(ip route get 1.1.1.1 | awk '{for(i=1;i<NF;i++) if($i=="dev"){print $(i+1); exit}}')
[ -n "$UP" ] || { echo "tap-nat: no default route on this host"; exit 1; }
echo "tap-nat: $TAP ($NET) -> $UP"

sysctl -q -w net.ipv4.ip_forward=1
if command -v firewall-cmd >/dev/null 2>&1 && firewall-cmd --state >/dev/null 2>&1; then
    firewall-cmd -q --zone=trusted --add-interface="$TAP" || true
    firewall-cmd -q --add-masquerade
else
    iptables -t nat -C POSTROUTING -s "$NET" -o "$UP" -j MASQUERADE 2>/dev/null ||
        iptables -t nat -A POSTROUTING -s "$NET" -o "$UP" -j MASQUERADE
    iptables -C FORWARD -i "$TAP" -o "$UP" -j ACCEPT 2>/dev/null ||
        iptables -I FORWARD -i "$TAP" -o "$UP" -j ACCEPT
    iptables -C FORWARD -i "$UP" -o "$TAP" -m conntrack --ctstate RELATED,ESTABLISHED -j ACCEPT 2>/dev/null ||
        iptables -I FORWARD -i "$UP" -o "$TAP" -m conntrack --ctstate RELATED,ESTABLISHED -j ACCEPT
fi

# Docker sets the FORWARD policy to DROP: allow the tap in its DOCKER-USER chain
if iptables -n -L DOCKER-USER >/dev/null 2>&1; then
    iptables -C DOCKER-USER -i "$TAP" -j ACCEPT 2>/dev/null ||
        iptables -I DOCKER-USER -i "$TAP" -j ACCEPT
    iptables -C DOCKER-USER -o "$TAP" -m conntrack --ctstate RELATED,ESTABLISHED -j ACCEPT 2>/dev/null ||
        iptables -I DOCKER-USER -o "$TAP" -m conntrack --ctstate RELATED,ESTABLISHED -j ACCEPT
    echo "tap-nat: allowed $TAP in DOCKER-USER"
fi

if command -v dnsmasq >/dev/null 2>&1; then
    BASE=${HOST%.*}
    PIDF=/run/myos-dnsmasq-$TAP.pid
    [ -f "$PIDF" ] && kill "$(cat "$PIDF")" 2>/dev/null || true
    dnsmasq --interface="$TAP" --bind-interfaces --except-interface=lo --pid-file="$PIDF" \
        --dhcp-range="$BASE.100,$BASE.200,255.255.255.0,12h" \
        --dhcp-option=option:router,"$HOST" --dhcp-option=option:dns-server,"$HOST"
    echo "tap-nat: DHCP and DNS on $HOST (dnsmasq, pid $(cat "$PIDF"))"
else
    echo "tap-nat: no dnsmasq: no DHCP server (static ip= still works; DNS: 1.1.1.1 in /config/netd/dns.cfg)"
fi
