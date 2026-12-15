#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# macOS DHCP and IPv4 NAT for one NUC140 on a dedicated Ethernet cable.
set -euo pipefail

NET=172.31.252
GW=$NET.1
CIDR=$NET.0/24
ANCHOR=com.apple/nnnix-board
PF=/sbin/pfctl
BOOTPD=/usr/libexec/bootpd

die() { printf '%s\n' "$*" >&2; exit 1; }

usage() {
    printf 'Usage: %s {status|start} ETHERNET_IF BOARD_MAC [UPLINK_IF]
' "$0"
    printf 'UPLINK_IF defaults to en0. Start needs sudo and runs until Ctrl-C.
'
}
if [[ "${1:-}" == --help || "${1:-}" == -h ]]; then usage; exit 0; fi
if [[ $# -lt 3 || $# -gt 4 ]]; then usage >&2; exit 2; fi
action=$1
LAN=$2
BOARD_MAC=$(printf '%s' "$3" | /usr/bin/tr '[:upper:]' '[:lower:]')
WAN=${4:-en0}
[[ "$(/usr/bin/uname -s)" == Darwin ]] || die "This tool requires macOS."
[[ "$LAN" =~ ^en[0-9]+$ && "$WAN" =~ ^en[0-9]+$ && "$LAN" != "$WAN" ]] ||
    die "Choose separate Ethernet and uplink interfaces (enN)."
[[ "$BOARD_MAC" =~ ^([0-9a-f]{2}:){5}[0-9a-f]{2}$ ]] || die "Enter a six-octet board MAC address."
/sbin/ifconfig "$LAN" >/dev/null 2>&1 || die "Ethernet interface $LAN not found."
/sbin/ifconfig "$WAN" >/dev/null 2>&1 || die "Uplink interface $WAN not found."

case "$action" in
status)
    printf 'Uplink (%s):
' "$WAN"
    /sbin/ifconfig "$WAN" | /usr/bin/awk '$1=="inet" || $1=="status:" { print $0 }'
    printf 'Direct Ethernet (%s):
' "$LAN"
    /sbin/ifconfig "$LAN" | /usr/bin/awk '$1=="inet" || $1=="status:" { print $0 }'
    printf 'NUC140 ARP entry (if recently contacted):
'
    /usr/sbin/arp -an 2>/dev/null | /usr/bin/awk -v dev="$LAN" -v mac="$BOARD_MAC" '
        function normalize(s, arr, n, i, result) {
            n=split(tolower(s),arr,":"); if(n!=6) return ""
            for(i=1;i<=n;i++) {
                if(length(arr[i])==1) arr[i]="0"arr[i]
                result=result (i==1 ? "" : ":") arr[i]
            }
            return result
        }
        $3=="at" && $5=="on" && $6==dev && normalize($4)==mac' || :
    exit 0 ;;
start) ;;
*) usage >&2; exit 2 ;;
esac

[[ "$EUID" == 0 ]] || die "Run: sudo $0 start $LAN $BOARD_MAC $WAN"
/sbin/ifconfig "$LAN" | /usr/bin/grep -q 'status: active' || die "Connect the board and wait for Ethernet link."
if /sbin/ifconfig -a | /usr/bin/awk -v dev="$LAN" '$1=="member:" && $2==dev { found=1 } END { exit !found }'; then
    die "USB Ethernet is in a bridge. Turn off macOS Internet Sharing first."
fi
if /sbin/ifconfig "$LAN" | /usr/bin/awk '$1=="inet" && $2 !~ /^169\.254\./ { found=1 } END { exit !found }'; then
    die "USB Ethernet already has an IPv4 address; no changes made."
fi
route_field() { /sbin/route -n get "$1" 2>/dev/null | /usr/bin/awk -v key="$2:" '$1==key { print $2; exit }'; }
real_wan=$(route_field default interface)
[[ "$real_wan" == "$WAN" ]] || die "Default IPv4 route is ${real_wan:-missing}, not the selected uplink ($WAN)."
upstream=$(route_field default gateway)
[[ -n "$upstream" ]] || die "The uplink has no IPv4 default gateway."
[[ "$upstream" != "$NET".* ]] || die "The uplink gateway conflicts with the private subnet."
for ip in "$GW" "$NET.128" "$NET.254"; do
    [[ "$(route_field "$ip" interface)" == "$WAN" && "$(route_field "$ip" gateway)" == "$upstream" ]] ||
        die "An existing route conflicts with $CIDR; no changes made."
done
"$PF" -sn 2>/dev/null | /usr/bin/grep -Fq 'nat-anchor "com.apple/*"' ||
    die "Existing PF rules do not call the Apple NAT anchor; no changes made."
[[ -z "$("$PF" -a "$ANCHOR" -sn 2>/dev/null)" ]] || die "The NUC140 NAT anchor is already in use."
if /usr/sbin/lsof -nP -iUDP:67 >/dev/null 2>&1; then
    die "A DHCP server already holds UDP port 67; turn it off first."
fi

dns=$(/usr/sbin/ipconfig getoption "$WAN" domain_name_server 2>/dev/null | /usr/bin/awk '{print $1; exit}' || :)
valid_v4() {
    printf '%s\n' "$1" | /usr/bin/awk -F. '
        NF!=4 { exit 1 }
        { for(i=1;i<=4;i++) if($i !~ /^[0-9]+$/ || $i>255) exit 1; seen=1 }
        END { if(!seen) exit 1 }'
}
if ! valid_v4 "$dns"; then dns="$upstream"; fi
valid_v4 "$dns" || die "Could not determine an IPv4 DNS server."

work=$(/usr/bin/mktemp -d /private/var/run/nnnix-board.XXXXXX)
token=; alias_added=0; rules_added=0; fwd_changed=0; boot_pid=
cleanup() {
    trap - EXIT INT TERM HUP
    set +e
    if [[ -n "$boot_pid" ]]; then kill -TERM "$boot_pid" 2>/dev/null; wait "$boot_pid" 2>/dev/null; fi
    if [[ "$rules_added" == 1 ]]; then "$PF" -a "$ANCHOR" -F nat >/dev/null 2>&1; fi
    if [[ -n "$token" ]]; then "$PF" -X "$token" >/dev/null 2>&1; fi
    if [[ "$alias_added" == 1 ]]; then /sbin/ifconfig "$LAN" inet "$GW" -alias; fi
    if [[ "$fwd_changed" == 1 ]]; then /usr/sbin/sysctl -w net.inet.ip.forwarding=0 >/dev/null; fi
    /bin/rm -f "$work/bootpd.plist" "$work/nat.pf"
    /bin/rmdir "$work"
}
trap cleanup EXIT
trap 'exit 0' INT TERM HUP

cat > "$work/bootpd.plist" <<XML
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>allow</key><array><string>$BOARD_MAC</string></array>
<key>dhcp_enabled</key><array><string>$LAN</string></array>
<key>bootp_enabled</key><false/>
<key>relay_enabled</key><false/>
<key>Subnets</key><array><dict>
<key>name</key><string>NUC140 direct cable</string>
<key>net_address</key><string>$NET.0</string>
<key>net_mask</key><string>255.255.255.0</string>
<key>net_range</key><array><string>$NET.10</string><string>$NET.30</string></array>
<key>allocate</key><true/>
<key>lease_min</key><integer>600</integer>
<key>lease_max</key><integer>1800</integer>
<key>dhcp_router</key><string>$GW</string>
<key>dhcp_domain_name_server</key><array><string>$dns</string></array>
</dict></array></dict></plist>
XML
/usr/bin/plutil -lint "$work/bootpd.plist" >/dev/null
printf 'nat on %s inet from %s to any -> (%s)\n' "$WAN" "$CIDR" "$WAN" > "$work/nat.pf"
"$PF" -n -a "$ANCHOR" -f "$work/nat.pf"

/sbin/ifconfig "$LAN" inet "$GW" netmask 255.255.255.0 alias
alias_added=1
if [[ "$(/usr/sbin/sysctl -n net.inet.ip.forwarding)" == 0 ]]; then
    /usr/sbin/sysctl -w net.inet.ip.forwarding=1 >/dev/null
    fwd_changed=1
fi
enable_output=$("$PF" -E 2>&1) || die "$enable_output"
token=$(printf '%s\n' "$enable_output" | /usr/bin/awk -F: '/Token/ { gsub(/[[:space:]]/,"",$2); print $2; exit }')
[[ "$token" =~ ^[0-9]+$ ]] || die "PF did not return an enable-reference token: $enable_output"
"$PF" -a "$ANCHOR" -f "$work/nat.pf"
rules_added=1

printf 'NUC140 only: %s via %s -> uplink (%s), DNS %s\n' "$CIDR" "$LAN" "$WAN" "$dns"
printf 'Mac gateway: %s; board DHCP range: %s.10 - %s.30\n' "$GW" "$NET" "$NET"
printf 'On the board run dhcp, or reboot it. Ctrl-C stops sharing.\n'
"$BOOTPD" -d -i "$LAN" -f "$work/bootpd.plist" &
boot_pid=$!
wait "$boot_pid"
