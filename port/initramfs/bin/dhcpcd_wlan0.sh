#!/system/bin/sh
# N3DS_CM7_DHCP_PROPERTY_PUBLISHER, root half.  Runs as the init service
# "dhcpcd_wlan0" (user root): it starts the real dhcpcd, then publishes the
# lease twice over -- from the hook's lease file, or, failing that, from the
# interface state -- and is the only thing that can set net.dns*, which bionic
# and the framework read for name resolution and which uid 1014 is refused.
#
# The interface fallback is what makes the publication independent of dhcpcd's
# hook mechanism: the 21:5x boot proved the hook can be announced by dhcpcd
# and still produce nothing at all, and nothing in the framework's contract
# requires that file.  dhcpcd configuring wlan0 is the one thing this system
# has always done reliably ("leased 192.168.1.100", "adding route 0.0.0.0/0 via
# 192.168.1.1" in every capture).
#
# Honesty rules for what gets published (the previous version invented a
# /24 mask, used the gateway as DNS and a day-long lease when the real values
# were unknown, and still published result=ok):
#   * only values actually read (lease file, lease packet, or kernel route
#     state) are published; an unknown field is left unset, never guessed;
#   * result=ok is published only once a validated lease source yields a
#     real ip+mask, or the kernel interface state yields a real ip (its
#     mask/gateway count only when actually read back); result=failed
#     only when dhcpcd exits with none;
#   * the lease file is parsed field by field and validated, not sourced:
#     a half-written or malformed file is ignored, not executed as root.
# The wrapper stays in its poll loop until dhcpcd exits (instead of giving
# up after 40 s), so a late lease - and every renewal - is republished.
DHCP_CONF=/system/etc/dhcpcd/dhcpcd.conf
HOOK=/bin/dhcpcd-hook.sh
LEASE=/data/misc/dhcp/wlan0.lease.env
IFACE=wlan0
# dhcpcd's own record of the lease: the raw DHCPACK it bound to, written
# (mode 0400, uid 1014; root reads it anyway) before it runs the hook.
LEASEPKT=/data/misc/dhcp/dhcpcd-$IFACE.lease
ACKENV=/data/misc/dhcp/ack.env
BB=/bin/busybox

L() {
	echo "N3DS-DHCP: $*" > /dev/kmsg 2>/dev/null
	/system/bin/log -t N3DS-DHCP "$*" 2>/dev/null
}

mkdir -p /data/misc/dhcp 2>/dev/null
chown 1014:1014 /data/misc/dhcp 2>/dev/null
chmod 0777 /data/misc/dhcp 2>/dev/null
L "wrapper up args=$* pid=$$"

# step 1 of dhcp_do_request(): property "dhcpcd_wlan0" == "running"
setprop dhcpcd_wlan0 running
L "step1 dhcpcd_wlan0=[$(getprop dhcpcd_wlan0)]"

# A dhcpcd orphaned by an earlier ctl.stop (init SIGTERMs the *service*, this
# script, not the dhcpcd it forked) keeps running and fights the next one for
# wlan0.
for p in $(/bin/pidof dhcpcd 2>/dev/null); do
	L "killing stale dhcpcd pid $p"
	kill "$p" 2>/dev/null
done

# (the lease packet too: /data comes back from the card, so the one on disk
# may be from another day or another network)
rm -f "$LEASE" "$LEASEPKT" "$ACKENV"
/system/bin/dhcpcd -dd -f "$DHCP_CONF" -c "$HOOK" "$IFACE" &
DHCPCD_PID=$!
L "dhcpcd started pid=$DHCPCD_PID"

# ctl.stop has to take the client down with us, not orphan it.
trap 'kill $DHCPCD_PID 2>/dev/null; L "SIGTERM, stopping dhcpcd $DHCPCD_PID"; exit 0' TERM INT

# hex little-endian word -> dotted quad (a gateway or a netmask out of
# /proc/net/route).  $((0x..)) is POSIX arithmetic and cut is in the ramdisk's
# busybox; ${var:off:len} would be shorter but is not POSIX (dash rejects it,
# and the device shell being tested only ever *seemed* to accept it).
hexip() {
	h="$1"
	o1=${h#??????}
	_o=${h#????}; o2=${_o%??}
	_o=${h#??};   o3=${_o%????}
	o4=${h%??????}
	echo $((0x$o1)).$((0x$o2)).$((0x$o3)).$((0x$o4))
}

# Dotted-quad check (four decimal octets, 0..255).  Lease values come from
# the DHCP server, i.e. from the network, so nothing is published unchecked.
valid_ipv4() {
	$BB awk -v v="$1" 'BEGIN {
		if (split(v, o, ".") != 4) exit 1
		for (i = 1; i <= 4; i++)
			if (o[i] !~ /^[0-9]+$/ || o[i] + 0 > 255) exit 1
		exit 0
	}' </dev/null 2>/dev/null
}

# lease_val KEY FILE: the value of a  key='value'  line in the hook's lease
# file, parsed (never sourced).  The last line wins, like sourcing did.
lease_val() {
	$BB awk -v k="$1=" -F"'" '$1 == k { v = $2 } END { print v }' "$2" 2>/dev/null
}

i=0
last_pub="__never__"
last_lease_sig=""
last_pkt_sig=""
last_if_sig=""
lf_ip=""; lf_mask=""; lf_gw=""; lf_dns1=""; lf_dns2=""; lf_lease=""; lf_server=""
pkt_ip=""; pkt_mask=""; pkt_gw=""; pkt_dns1=""; pkt_dns2=""; pkt_lease=""; pkt_server=""
ip=""
mask=""
gw=""
dns1=""
dns2=""
lease=""
server=""
while true; do
	ip=""
	mask=""
	gw=""
	dns1=""
	dns2=""
	lease=""
	server=""

	# The hook writes this file tmp+rename, but parse-and-validate anyway:
	# a torn or incomplete file must not be sourced as root, and its
	# fields must be complete (real ip + mask) before they count as a lease.
	# Parse/log only when the file's size or mtime changes: the hook writes
	# it on renewal, not on every loop pass.
	if [ -s "$LEASE" ]; then
		lsig=$($BB stat -c '%s:%Y' "$LEASE" 2>/dev/null)
		if [ -z "$lsig" ] || [ "$lsig" != "$last_lease_sig" ]; then
			last_lease_sig="$lsig"
			lf_ip=""; lf_mask=""; lf_gw=""; lf_dns1=""
			lf_dns2=""; lf_lease=""; lf_server=""
			lip=$(lease_val new_ip_address "$LEASE")
			lmask=$(lease_val new_subnet_mask "$LEASE")
			if valid_ipv4 "$lip" && valid_ipv4 "$lmask"; then
				lf_ip="$lip"; lf_mask="$lmask"
				lgw=$(lease_val new_routers "$LEASE")
				lgw="${lgw%% *}"
				valid_ipv4 "$lgw" && lf_gw="$lgw"
				ldns=$(lease_val new_domain_name_servers "$LEASE")
				ld1="${ldns%% *}"
				valid_ipv4 "$ld1" && lf_dns1="$ld1"
				case "$ldns" in
				*" "*)
					lrest="${ldns#* }"
					ld2="${lrest%% *}"
					valid_ipv4 "$ld2" && lf_dns2="$ld2"
					;;
				esac
				lserver=$(lease_val new_dhcp_server_identifier "$LEASE")
				valid_ipv4 "$lserver" && lf_server="$lserver"
				lleasetime=$(lease_val new_dhcp_lease_time "$LEASE")
				case "$lleasetime" in
				''|*[!0-9]*) ;;
				*) lf_lease="$lleasetime" ;;
				esac
				L "lease file: ip=$lf_ip mask=$lf_mask gw=$lf_gw dns=$lf_dns1 $lf_dns2 lease=$lf_lease server=$lf_server"
			else
				L "lease file incomplete/invalid (ip=$lip mask=$lmask), ignoring"
			fi
		fi
		ip="$lf_ip"; mask="$lf_mask"; gw="$lf_gw"; dns1="$lf_dns1"
		dns2="$lf_dns2"; lease="$lf_lease"; server="$lf_server"
	else
		last_lease_sig=""
		lf_ip=""; lf_mask=""; lf_gw=""; lf_dns1=""
		lf_dns2=""; lf_lease=""; lf_server=""
	fi

	# The dhcpcd hook may not run; dhcpcd always writes the DHCPACK itself.
	# Read it: yiaddr at offset 16, magic cookie 99.130.83.99 at 236, then
	# the options (1 mask, 3 routers, 6 DNS, 51 lease time, 54 server id).
	# Parse only when the packet file changes, and keep the validated fields
	# cached; the old code re-ran od+awk and logged the whole lease every
	# second.
	if [ -z "$ip" ] && [ -s "$LEASEPKT" ]; then
		psig=$($BB stat -c '%s:%Y' "$LEASEPKT" 2>/dev/null)
		if [ -z "$psig" ] || [ "$psig" != "$last_pkt_sig" ]; then
			last_pkt_sig="$psig"
			pkt_ip=""; pkt_mask=""; pkt_gw=""; pkt_dns1=""
			pkt_dns2=""; pkt_lease=""; pkt_server=""
			# (through a file, not eval "$(...)": no nested quoting for the
			# ROM's old ash)
			$BB od -An -v -tu1 "$LEASEPKT" 2>/dev/null | $BB awk '
				function q(o) { return b[o] "." b[o+1] "." b[o+2] "." b[o+3] }
				{ for (k = 1; k <= NF; k++) b[n++] = $k }
				END {
					if (n < 241 || b[236] != 99 || b[237] != 130 || b[238] != 83 || b[239] != 99)
						exit
					printf "ip=%s\n", q(16)
					i = 240
					while (i + 1 < n && b[i] != 255) {
						if (b[i] == 0) { i++; continue }
						t = b[i]; l = b[i+1]; v = i + 2
						if (t == 1 && l >= 4) printf "mask=%s\n", q(v)
						else if (t == 3 && l >= 4) printf "gw=%s\n", q(v)
						else if (t == 6 && l >= 4) {
							printf "dns1=%s\n", q(v)
							if (l >= 8) printf "dns2=%s\n", q(v + 4)
						}
						else if (t == 51 && l == 4) printf "lease=%d\n", ((b[v] * 256 + b[v+1]) * 256 + b[v+2]) * 256 + b[v+3]
						else if (t == 54 && l >= 4) printf "server=%s\n", q(v)
						i = v + l
					}
				}' > "$ACKENV" 2>/dev/null
			ip=""; mask=""; gw=""; dns1=""; dns2=""; lease=""; server=""
			[ -s "$ACKENV" ] && . "$ACKENV"
			# The packet awk only emits numeric dotted quads, but validate
			# before trusting it anyway, and require a mask: without one the
			# packet is not a complete lease.
			if ! valid_ipv4 "$ip" || ! valid_ipv4 "$mask"; then
				ip=""; mask=""; gw=""; dns1=""; dns2=""; lease=""; server=""
			else
				pkt_ip="$ip"; pkt_mask="$mask"; pkt_gw="$gw"; pkt_dns1="$dns1"
				pkt_dns2="$dns2"; pkt_lease="$lease"; pkt_server="$server"
				L "lease packet: ip=$ip mask=$mask gw=$gw dns=$dns1 $dns2 lease=$lease server=$server"
			fi
		fi
		if [ -n "$pkt_ip" ]; then
			ip="$pkt_ip"; mask="$pkt_mask"; gw="$pkt_gw"; dns1="$pkt_dns1"
			dns2="$pkt_dns2"; lease="$pkt_lease"; server="$pkt_server"
		fi
	else
		last_pkt_sig=""
	fi

	# Fallback: ask the kernel what address dhcpcd put on the interface.  Only
	# after 10 s: dhcpcd adds the address before it writes the lease, so
	# reading the interface any earlier publishes a half-configured link.  The
	# Local table in /proc/net/fib_trie lists it on its own line followed by
	# "/32 host LOCAL" (this is the 5.x format, not the older "IP/32" one),
	# and /proc/net/route carries the default route's gateway and netmask.
	# Everything published from here was read back from the kernel; a field
	# the kernel does not have (mask, gateway, lease time, DNS, server) is
	# left unset rather than invented.
	if [ -z "$ip" ] && [ "$i" -ge 10 ]; then
		ip=$($BB awk '/ [0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$/ { ip = $NF }
			/\/32 host LOCAL/ { if (ip != "" && ip !~ /^127\./) { print ip; exit } }' \
			/proc/net/fib_trie 2>/dev/null)
		if [ -n "$ip" ]; then
			gwh=""
			mh=""
			# gateway from the default route, netmask from the subnet
			# route (the default route's own mask is always 00000000:
			# that published "mask=0.0.0.0" and Android had no network)
			gwh=$($BB awk -v i="$IFACE" '$1==i && $2=="00000000" {print $3; exit}' /proc/net/route 2>/dev/null)
			mh=$($BB awk -v i="$IFACE" '$1==i && $2!="00000000" && $3=="00000000" {print $8; exit}' /proc/net/route 2>/dev/null)
			[ -n "$gwh" ] && gw=$(hexip "$gwh")
			[ -n "$mh" ] && mask=$(hexip "$mh")
			ifsign="$ip|$mask|$gw"
			if [ "$ifsign" != "$last_if_sig" ]; then
				last_if_sig="$ifsign"
				L "interface fallback: ip=$ip mask=$mask gw=$gw (fields not read are left unset)"
			fi
		fi
	fi

	if [ -n "$ip" ]; then
		sig="$ip|$mask|$gw|$dns1|$dns2|$lease|$server"
		if [ "$sig" != "$last_pub" ]; then
			last_pub="$sig"
			setprop dhcp.$IFACE.ipaddress "$ip"
			[ -n "$mask" ] && setprop dhcp.$IFACE.mask "$mask"
			[ -n "$gw" ] && setprop dhcp.$IFACE.gateway "$gw"
			[ -n "$server" ] && setprop dhcp.$IFACE.server "$server"
			[ -n "$lease" ] && setprop dhcp.$IFACE.leasetime "$lease"
			# WifiStateTracker reads the DNS servers from dhcp.<iface>.dns1/2
			# (unset, it configured "dns1 0.0.0.0"); bionic reads net.dns*, which
			# uid 1014 is refused ("net." is AID_SYSTEM only).  Only a DNS
			# server the lease actually carried is published - the gateway
			# is not assumed to be one.
			[ -n "$dns1" ] && setprop dhcp.$IFACE.dns1 "$dns1"
			setprop dhcp.$IFACE.dns2 "$dns2"
			if [ -n "$dns1" ]; then
				setprop net.dns1 "$dns1"
				[ -n "$dns2" ] && setprop net.dns2 "$dns2"
			fi
			setprop dhcp.$IFACE.result ok
			L "published: result=[$(getprop dhcp.$IFACE.result)] ip=[$(getprop dhcp.$IFACE.ipaddress)] mask=[$(getprop dhcp.$IFACE.mask)] gw=[$(getprop dhcp.$IFACE.gateway)] dns1=[$(getprop net.dns1)]"

			# Does traffic flow?  Nothing else in the logs says so unless an
			# app happens to use the network.
			if [ -n "$gw" ] && [ -x /system/bin/ping ]; then
				(
					sleep 5
					if /system/bin/ping -c 3 -w 10 "$gw" >/dev/null 2>&1; then
						L "traffic check: gateway $gw answers ping"
					else
						L "traffic check: gateway $gw does NOT answer ping"
					fi
				) &
			fi
		fi
	fi

	# Stay in the loop while dhcpcd lives: a lease that lands after 40 s,
	# and every renewal after it, still has to publish (the signature check
	# above republishes only on a real change).  The pass that finds
	# dhcpcd gone is the final gather; the loop then breaks with $ip
	# holding whatever that last pass saw.
	kill -0 "$DHCPCD_PID" 2>/dev/null || break

	if [ $((i % 5)) -eq 0 ]; then
		[ -s "$LEASE" ] && lf=yes || lf=no
		L "waiting ${i}s: leasefile=$lf result=[$(getprop dhcp.$IFACE.result)]"
	fi
	i=$((i + 1))
	sleep 1
done

if [ -n "$ip" ]; then
	L "dhcpcd $DHCPCD_PID exited with a lease published (ip=$ip)"
else
	L "dhcpcd $DHCPCD_PID exited at ${i}s with no lease"
	setprop dhcp.$IFACE.result failed
fi

# Stay alive as long as dhcpcd so init tracks the client (stock service
# semantics: ctl.stop stops dhcpcd, not an orphan).  The loop above already
# waited for it; this just records the exit once.
L "wrapper exit: dhcpcd $DHCPCD_PID gone"
