#!/bin/sh
# urfd.ini as inicheck reads it: the shipped files, the defaults, and what it says to mistakes.
# usage: inicheck_ini.sh [path of inicheck]
INICHECK=${1:-../../reflector/inicheck}
SHORT=../../config/urfd.ini
FULL=../../config/urfd.full.ini
TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$TMP"' EXIT
fails=0
INI=$TMP/urfd.ini
IP='[IP Addresses]
IPv4External = 192.0.2.1'

fail() { echo "FAIL $1"; fails=$((fails + 1)); }
expect() { printf '%s\n' "$out" | grep -q -- "$2" || fail "$1: no '$2'"; }
expect_not() { if printf '%s\n' "$out" | grep -q -- "$2"; then fail "$1: found '$2'"; fi; }
check() { out=$("$INICHECK" -v "$INI" 2>&1); rc=$?; }
good() { [ $rc -eq 0 ] || fail "$1: refused"; expect_not "$1" "ERROR"; }
quiet() { good "$1"; expect_not "$1" "WARNING"; expect_not "$1" "NOTE"; }
# the smallest configuration, and the lines given here
run() {
	{ printf '%s\n' "[Names]" "Callsign = URF001" "SysopEmail = me@example.com" "Country = DE" "Sponsor = Club" "DashboardUrl = https://example.com" \
		"[Modules]" "Modules = ADZ" "$IP"; for l in "$@"; do printf '%s\n' "$l"; done; } > "$INI"
	check
}

# the smallest one: everything else has a default
run
quiet smallest
expect smallest '"DCSPort": 30051'
expect smallest '"YSFPort": 42000'
expect smallest '"tcport": 0'
expect smallest "$TMP/urfd.whitelist"
expect smallest "$TMP/dmrid.dat"
expect smallest '"DescriptionA": "Module A"'
expect smallest '"DE URF001"'

# the shipped files, with a callsign and an address
for f in "$SHORT" "$FULL"; do
	sed -e 's/^Callsign = URF???/Callsign = URF001/' -e 's/^IPv4Binding = .*/&\nIPv4External = 192.0.2.1/' "$f" > "$INI"
	grep -q '^IPv4External' "$INI" || printf '\n%s\n' "$IP" >> "$INI"
	check
	good "$f"
	# (the lists of the long one are not on this machine)
	out=$(printf '%s\n' "$out" | grep -v 'No such file'); quiet "$f"
done
# every example of the long one taken in: read without an unknown key
{ sed -e 's/^Callsign = URF???/Callsign = URF001/' -e 's/^# \(\[[A-Z]\)/\1/' -e 's/^# \([A-Za-z0-9]* = \)/\1/' "$FULL"; } > "$TMP/all.ini"
cp "$TMP/all.ini" "$INI"; check
expect_not examples "Unexpected parameter"
expect_not examples "no section of urfd"

# no value at all must not end inicheck (and urfd) with an exception, whatever the key
n=$(wc -l < "$TMP/all.ini")
i=0
while [ $i -lt "$n" ]; do
	i=$((i + 1))
	sed -n "${i}p" "$TMP/all.ini" | grep -q '^[A-Za-z0-9]* *=' || continue
	{ sed "${i}s/=.*/=/" "$TMP/all.ini"; } > "$INI"
	"$INICHECK" -q "$INI" > /dev/null 2>&1
	[ $? -lt 2 ] || fail "line $i of all examples without its value: ended by a signal"
done

# booleans
run "[G3]" "Enable = yes"; good yes; expect yes '"G3Enable": true'; expect yes "Enable = yes is taken as true"
run "[G3]" "Enable = On"; expect on '"G3Enable": true'
run "[G3]" "Enable = off"; quiet off; expect off '"G3Enable": false'
run "[G3]" "Enable = maybe"; expect maybe "line #12: Enable = maybe is neither true nor false"
run "[Echo]" "Module = Z"; expect echo "\[Echo\] has no Enable = true, it is off"

# [SVXServer] TGs = auto: every module, without a talkgroup by 4001 for A to 4026 for Z; what is taken stays
run "[Modules]" "TGD = 262" "[Transcoder]" "Port = 10100" "Modules = auto" "[SVXServer]" "Enable = true" "TGs = auto" "N0CALL = secret"; good svxauto
expect svxauto '"svxsTG4001": "A"'; expect svxauto '"svxsTG262": "D"'; expect svxauto '"svxsTG4026": "Z"'; expect_not svxauto 'svxsTG4004'
run "[Modules]" "TGD = 4001" "[Transcoder]" "Port = 10100" "Modules = auto" "[SVXServer]" "Enable = true" "TGs = auto" "TG9 = Z" "N0CALL = secret"; good svxtaken
expect svxtaken '"svxsTG4001": "D"'; expect svxtaken '"svxsTG9": "Z"'; expect_not svxtaken 'svxsTG4026'

# comments and quotes
run "[Admin]" "Enable = true" "Password = ab#cd12 # mine"; good hash; expect hash '"adminPassword": "ab#cd12"'; expect hash "line #13: the '#' belongs to the value of Password"
run "[DCS]" "Port = 30052# moved"; quiet glued; expect glued '"DCSPort": 30052'
run "[Dashboard]" 'Motd = "Hello"'; expect quotes "line #12: the quotes belong to the value of Motd"

# twice, and the byte order mark
run "[DCS]" "Port = 30051" "Port = 30052"; expect twice "line #13: \[DCS\] Port is there already in line #12"; expect twice '"DCSPort": 30052'
run "[DCS]" "Port = 30051" "[DCS]" "Port = 30051"; expect section "line #13: \[DCS\] is there a second time (first in line #11)"
run; { printf '\357\273\277'; cat "$INI"; } > "$TMP/bom.ini"; mv "$TMP/bom.ini" "$INI"; check; quiet bom

# ports, passwords, talkgroups, modules
run "[DCS]" "Port = 30001"; good ports; expect ports "\[DExtra\] and \[DCS\] have the same UDP port 30001"
run "[SVXServer]" "Enable = true" "N0CALL-HS = changeme" "Port = 10102" "[Transcoder]" "Modules = A"; good tcp; expect tcp "the same TCP port 10102"; expect tcp "the password of N0CALL-HS is still changeme"
run "[Admin]" "Enable = true" "Password = changeme"; good example; expect example "\[Admin\] Password is still changeme"
run "[Admin]" "Enable = false" "Password = changeme"; quiet unused
run "[MMDVM]" "Enable = true" "TG9 = a, ts1" "TG8 = A,TS3"; good tg; expect tg '"mmdvmTG9": "A,TS1"'; expect tg "line #14: TG8 = A,TS3: after the module only TS1 or TS2"
run "[MMDVM]" "Enable = true" "TG9ABC = Secret99"; quiet prefix; expect prefix '"mmdvmUsr_TG9ABC": "Secret99"'
run "[MMDVM]" "Enable = true" "2E0ABC = Secret99"; quiet digit; expect digit '"mmdvmUsr_2E0ABC": "Secret99"'
# the lines of the talkgroups: the first of a module in the file is its primary one
run "[Modules]" "TGD = 262" "[MMDVMClient]" "Enable = true" "MasterAddress = 192.0.2.2" "DmrId = 1234567" "Password = x" "Callsign = N0CALL" "TG91 = A" "TG263 = A" "TS1 = D" "TG8 = D"
good order; expect order '"mmdvmcliTG91": 19'; expect order '"mmdvmcliTG263": 20'; expect order '"mmdvmcliTG262": 21'; expect order '"mmdvmcliTG8": 22'; expect order ': 62031'
run "[YSF]" "AutoLinkModule =" "[Echo]" "Enable = true" "Module = z"; quiet modules; expect modules '"EchoModule": "Z"'

[ $fails -eq 0 ] && echo "inicheck_ini: ok"
exit $fails
