#!/system/bin/sh
# N3DS_CM7_DHCP_PROPERTY_PUBLISHER, hook half.  Installed with dhcpcd -c, so it
# runs *instead of* the stock /system/etc/dhcpcd/dhcpcd-run-hooks, as dhcpcd's
# uid 1014 (switchUser()).
#
# It does not source the stock /system/etc/dhcpcd/dhcpcd-run-hooks chain:
# with it, dhcpcd ran the hook and the hook produced nothing at all.  The
# publication happens first, in the first statements, with a file marker
# that survives to the SD card (logcat is not available here:
# /dev/socket/logdriv is root:log 0771 and dhcpcd's gid is 1014, so `log` from
# this hook cannot connect).
#
# The stock chain is not needed: 20-dns.conf setprops dhcp.<iface>.dns1..4,
# which this script does itself, and 95-configured is the stock publisher
# whose "result=failed" on a dying client races the framework.  Nothing else
# in it matters: resolv.conf is not read by anything on this ROM (bionic reads
# net.dns*, which only uid 0 can set, and the root wrapper sets it from the
# lease file written below).
skip_hooks=configured
export skip_hooks

# dhcpcd sanitizes PATH to /usr/bin:/usr/sbin:/bin:/sbin (strings of its
# binary), so every unqualified command below (echo, mkdir, mv, rm, setprop,
# getprop) was "not found": the redirections still created zero-byte files
# (hook.ran, wlan0.lease.env.tmp.PID), which is why the root half never saw
# the lease file.  Android's shell/applets live in /system/bin and
# /system/xbin; put those back before the first command.
PATH=/system/xbin:/system/bin:/bin:/sbin
export PATH

MARK=/data/misc/dhcp/hook.ran

# Two traces, both working as uid 1014:
#   * /system/bin/log -> logcat, when the log socket lets us in
#   * a marker file -> archived by /bin/dataflush into android/data-cm7.tar on
#     the SD card, which is always readable from the PC
log() {
	/system/bin/log -t N3DS-DHCP "$1" 2>/dev/null
	echo "$1" >> "$MARK" 2>/dev/null
}

mkdir -p /data/misc/dhcp 2>/dev/null
log "hook entered reason=$reason iface=$interface"

# Dotted-quad check with case patterns + test(1) (decimal, so leading
# zeros are not an octal trap).  Lease values come from the DHCP server -
# the network - so a malformed one is dropped here, not published to the
# framework and not written into a file the root half parses.
valid_ipv4() {
	case "$1" in
	*[!0-9.]*) return 1 ;;
	*.*.*.*) ;;
	*) return 1 ;;
	esac
	_r=${1#*.}
	case "$_r" in
	*.*.*) ;;
	*) return 1 ;;
	esac
	_r=${_r#*.}
	case "$_r" in
	*.*) ;;
	*) return 1 ;;
	esac
	case "${_r#*.}" in
	*.*) return 1 ;;
	esac
	_o=${1%%.*}
	_rest=${1#*.}; _o2=${_rest%%.*}; _rest=${_rest#*.}; _o3=${_rest%%.*}; _o4=${_rest#*.}
	for _oct in "$_o" "$_o2" "$_o3" "$_o4"; do
		case "$_oct" in
		''|*[!0-9]*) return 1 ;;
		esac
		[ "$_oct" -gt 255 ] && return 1
	done
	return 0
}

# valid_list WORDS...: echo back only the words that are dotted quads.
valid_list() {
	out=""
	for w in $@; do
		valid_ipv4 "$w" && out="$out $w"
	done
	echo "${out# }"
}

case "$reason" in
BOUND|RENEW|REBIND|REBOOT)
	log "lease ip=${new_ip_address} mask=${new_subnet_mask} gw=${new_routers} dns=${new_domain_name_servers} lease=${new_dhcp_lease_time} server=${new_dhcp_server_identifier}"

	# A lease without a real ip and mask publishes nothing (and certainly
	# not result=ok): the root half would ignore the file anyway, so do
	# not put half a lease in front of the framework either.
	if ! valid_ipv4 "${new_ip_address}" || ! valid_ipv4 "${new_subnet_mask}"; then
		log "lease ip/mask invalid, publishing nothing"
		exit 0
	fi
	gw_list=$(valid_list ${new_routers})
	dns_list=$(valid_list ${new_domain_name_servers})
	gw1="${gw_list%% *}"
	dns1="${dns_list%% *}"
	case "$dns_list" in
	*" "*)
		drest="${dns_list#* }"
		dns2="${drest%% *}"
		;;
	*) dns2="" ;;
	esac

	# Publish first, record second: the properties are what the framework
	# waits for, the file is only the root half's source for net.dns*.
	# uid 1014 may set dhcp.* (init's property_perms has {"dhcp.", AID_DHCP}).
	# Only fields that validated are set; an absent DNS/gateway/lease-time
	# is left unset here and in the file, never invented.
	setprop dhcp.${interface}.ipaddress "${new_ip_address}"
	setprop dhcp.${interface}.mask "${new_subnet_mask}"
	valid_ipv4 "${gw1}" && setprop dhcp.${interface}.gateway "${gw1}"
	valid_ipv4 "${new_dhcp_server_identifier}" && \
		setprop dhcp.${interface}.server "${new_dhcp_server_identifier}"
	case "${new_dhcp_lease_time}" in
	''|*[!0-9]*) ;;
	*) setprop dhcp.${interface}.leasetime "${new_dhcp_lease_time}" ;;
	esac
	valid_ipv4 "${dns1}" && setprop dhcp.${interface}.dns1 "${dns1}"
	setprop dhcp.${interface}.dns2 "${dns2}"
	log "set lease properties, result now [$(getprop dhcp.${interface}.result)]"

	# Values are single-quoted and pre-validated (dotted quads / digits
	# only, so no quote can break out): new_routers and
	# new_domain_name_servers are space-separated lists, written back as
	# the validated words only.  tmp + rename, so the root half never
	# parses a half-written file.
	LEASETMP=/data/misc/dhcp/wlan0.lease.env.tmp.$$
	s_server=""
	valid_ipv4 "${new_dhcp_server_identifier}" && s_server="${new_dhcp_server_identifier}"
	s_lease=""
	case "${new_dhcp_lease_time}" in
	''|*[!0-9]*) ;;
	*) s_lease="${new_dhcp_lease_time}" ;;
	esac
	if (
		echo "new_ip_address='${new_ip_address}'"
		echo "new_subnet_mask='${new_subnet_mask}'"
		echo "new_routers='${gw_list}'"
		echo "new_domain_name_servers='${dns_list}'"
		echo "new_dhcp_server_identifier='${s_server}'"
		echo "new_dhcp_lease_time='${s_lease}'"
	) > "$LEASETMP" 2>/dev/null && [ -s "$LEASETMP" ] && \
	   mv -f "$LEASETMP" /data/misc/dhcp/wlan0.lease.env 2>/dev/null; then
		log "lease file written"
	else
		rm -f "$LEASETMP" 2>/dev/null
		log "lease file write FAILED"
	fi

	setprop dhcp.${interface}.result ok
	log "set dhcp.${interface}.result ok, readback [$(getprop dhcp.${interface}.result)]"
	;;
*)
	log "reason=$reason (publishing nothing)"
	;;
esac
exit 0
