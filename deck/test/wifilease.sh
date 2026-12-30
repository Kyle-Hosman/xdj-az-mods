#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# shellcheck shell=busybox
# shellcheck disable=SC1091,SC2002,SC2034 # the block is cut from the loader at run time; the eval'd checks read the variables
# The loader's WiFi lease check: the block of az-usbload, run on its own against
# stub ip, ps, udhcpc, avahi-autoipd and wpa_cli. Every round that expects nothing has a
# control beside it that expects the lease request, so a check that never fires fails.
set -u
P=${AZ_PAYLOAD:-/p}
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
chk() { if eval "$2"; then echo "PASS $1"; else echo "FAIL $1"; fi; }
sed -n '/^wl_bad=0;/,/^modupdate_watch() {/p' "$P/usr/sbin/az-usbload" | sed '$d' > "$T/block"
chk "w0 the block is there" '[ -s "$T/block" ]'
chk "w0 the watcher calls it" 'grep -q "^ *wifi_lease_tick$" "$P/usr/sbin/az-usbload"'
mkdir -p "$T/bin" "$T/net/mlan0"
printf '#!/bin/sh\ncat %s/addr 2>/dev/null\n' "$T" > "$T/bin/ip"
# like procps from a service: only "auxww" lists anything
printf '#!/bin/sh\n[ "$1" = auxww ] && cat %s/ps 2>/dev/null\n' "$T" > "$T/bin/ps"
# a DHCP server answers when $T/server exists: the probe (-n) succeeds, the other sets a lease
cat > "$T/bin/udhcpc" <<EOT
#!/bin/sh
echo "udhcpc \$*" >> $T/calls
[ -e $T/server ] || exit 1
case "\$*" in *" -n "*) ;; *) echo "3: mlan0    inet 192.0.2.20/24 scope global mlan0" >> $T/addr ;; esac
EOT
printf '#!/bin/sh\necho "autoipd $*" >> %s/calls\n' "$T" > "$T/bin/avahi-autoipd"
printf '#!/bin/sh\ncase "$3" in status) echo wpa_state=INACTIVE ;; *) echo "network id / ssid"; printf "0\\tx\\n" ;; esac\n' > "$T/bin/wpa_cli"
chmod +x "$T"/bin/*
PATH="$T/bin:$PATH"; AZ_NET=$T/net; AZ_CGROUP=$T/cg; CG=$T/cg/systemd/system.slice/start-mlan0.service
mkdir -p "$CG" "$T/cg/unified/system.slice/start-mlan0.service"; AZ_WIFI_JSON=$T/wifi.json
log() { echo "$*" >> "$T/log"; }
. "$T/block"
A169='3: mlan0    inet 169.254.7.7/16 brd 169.254.255.255 scope link mlan0:avahi'
AOK='3: mlan0    inet 192.0.2.20/24 brd 192.0.2.255 scope global mlan0'
new() { rm -f "$T/calls" "$T/log" "$T/addr" "$T/ps" "$T/server" "$CG/cgroup.procs"; wl_bad=0; wl_done=0; wl_down=0; wl_noted=0; echo "${1:-1}" > "$T/net/mlan0/carrier"; }
ticks() { n=$1; while [ "$n" -gt 0 ]; do wifi_lease_tick; n=$((n - 1)); done; sleep 0.3; }
calls() { cat "$T/calls" 2>/dev/null | tr '\n' ';'; }
PROBE='udhcpc -f -n -q -t 3 -T 2 -s /bin/true -i mlan0;'
ASK='udhcpc -R -b -p /var/run/udhcpc.mlan0.pid -T 2 -i mlan0;'
KILL='autoipd -k mlan0;'

echo "== no DHCP server: 169.254 is the working address"
new; echo "$A169" > "$T/addr"; ticks 2; chk "w1 two looks: nothing yet" '[ -z "$(calls)" ]'
ticks 1; chk "w1 third look: one probe, nothing else" '[ "$(calls)" = "$PROBE" ]'
chk "w1 the address is kept" '[ "$(cat "$T/addr")" = "$A169" ] && grep -q "the 169.254 address stays" "$T/log"'
ticks 20; chk "w2 one try per join" '[ "$(calls)" = "$PROBE" ]'
echo 0 > "$T/net/mlan0/carrier"; ticks 1; echo 1 > "$T/net/mlan0/carrier"; ticks 3
chk "w3 a new join may try again" '[ "$(calls)" = "$PROBE$PROBE" ]'
echo "== a server answers: the lease, then 169.254 goes"
new; echo "$A169" > "$T/addr"; : > "$T/server"; ticks 3
chk "w4 probe, the stock udhcpc, only then autoipd -k" '[ "$(calls)" = "$PROBE$ASK$KILL" ]'
chk "w4 in the stock WiFi service control group" '[ "$(cat "$CG/cgroup.procs")" = 0 ]'
ticks 9; chk "w4 leased: nothing more" '[ "$(calls)" = "$PROBE$ASK$KILL" ]'
echo "== no address at all: nothing to keep, the stock command"
new; ticks 3; chk "w4b no server: the stock command, nothing killed" '[ "$(calls)" = "$ASK" ]'
new; : > "$T/server"; ticks 3; chk "w4b server: lease, then autoipd -k" '[ "$(calls)" = "$ASK$KILL" ]'
new; echo "$AOK" > "$T/addr"; ticks 9; chk "w5 a real address: nothing" '[ -z "$(calls)" ]'
new; printf '%s\n%s\n' "$AOK" "$A169" > "$T/addr"; ticks 9; chk "w5 a real address beside 169.254: nothing" '[ -z "$(calls)" ]'
new 0; echo "$A169" > "$T/addr"; ticks 9; chk "w6 not joined: nothing" '[ -z "$(calls)" ]'
new; echo ' 99 root udhcpc -R -b -p /var/run/udhcpc.mlan0.pid -T 2 -i mlan0' > "$T/ps"; ticks 9
chk "w7 udhcpc still alive: nothing" '[ -z "$(calls)" ]'
new; echo ' 99 root udhcpc -R -b -p /var/run/udhcpc.eth0.pid -t 5 -T 3 -i eth0' > "$T/ps"; ticks 3
chk "w7 the wired port's udhcpc does not count" '[ "$(calls)" = "$ASK" ]'

printf '{ "start": "true" }\n' > "$T/wifi.json"
new 0; ticks 23; chk "w8 not joined, under 2 minutes: silent" '[ ! -s "$T/log" ]'
ticks 30; chk "w8 then one line, once" '[ "$(grep -c "not joined" "$T/log")" = 1 ] && grep -q "wpa_state=\[INACTIVE\] networks=\[1\]" "$T/log"'
chk "w8 nothing is changed" '[ -z "$(calls)" ]'
printf '{ "start": "false" }\n' > "$T/wifi.json"; new 0; ticks 40; chk "w9 WiFi off in the settings: silent" '[ ! -s "$T/log" ]'
