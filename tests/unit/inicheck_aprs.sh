#!/bin/sh
# The [APRS] Numbers and the stations' settings as inicheck reads them.
# usage: inicheck_aprs.sh [path of inicheck]
INICHECK=${1:-../../reflector/inicheck}
EXAMPLE=../../config/urfd.full.ini
TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$TMP"' EXIT
fails=0

sed -e 's/^Callsign = URF???/Callsign = URF001/' -e 's/^IPv4Binding = .*/&\nIPv4External = 192.0.2.1/' \
	-e 's/^\[Modules\]/&\nTGA = 4712/' "$EXAMPLE" > "$TMP/base.ini"
lines=$(wc -l < "$TMP/base.ini")

# the example with [APRS] on and the lines given here, the first one is line $((lines + 5))
run() {
	{ cat "$TMP/base.ini"; printf '%s\n' "[APRS]" "Enable = true" "Callsign = N0CALL-10" "Passcode = 12345"; for l in "$@"; do echo "$l"; done; } > "$TMP/urfd.ini"
	out=$("$INICHECK" -v "$TMP/urfd.ini" 2>&1); rc=$?
}
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
expect() { printf '%s\n' "$out" | grep -q -- "$2" || fail "$1: no '$2'"; }
expect_not() { if printf '%s\n' "$out" | grep -q -- "$2"; then fail "$1: found '$2'"; fi; }
good() { [ $rc -eq 0 ] || fail "$1: refused"; expect_not "$1" "ERROR"; }
bad() { [ $rc -ne 0 ] || fail "$1: accepted"; expect "$1" "$2"; }
P="[Private]"
E="Enable = true"
T="Token = 0123456789abcdef"
NOTE="NOTE: \[APRS\] Numbers: 262999 is in PrivateIds"

run "Numbers = 262999, 262998" "Default = Off" "Interval = 600" "Id1 = 1234567; interval=600; ssid=9; text=On the road" "Id2 = 1234568; off" "$P" "$E"
good all
expect all '"aprsNumbers": "262999,262998"'
expect_not all "no position is reported"
expect_not all "$NOTE"
run "$P" "$E"
good none
expect none "neither Modules nor Numbers is set"

run "Numbers = 262999"
bad private "Numbers needs \[Private\] Enable = true"
run "Numbers = 262999" "$P" "$E" "Messages = false"
good messages
expect messages "WARNING: \[APRS\] Numbers does nothing with \[Private\] Messages = false"
run "Numbers = 4000" "$P" "$E"
bad reserved "line #$((lines + 5)): \[APRS\] Numbers: 4000 has a meaning of its own"
run "Numbers = 4712" "$P" "$E"
bad talkgroup "Numbers: 4712 is a mapped talkgroup"
run "Default = perhaps"
bad default "line #$((lines + 5)): \[APRS\] Default is on or off"
run "Id1 = 1234567; ssid=16"
bad id "line #$((lines + 5)): \[APRS\] Id1: ssid is from 0 to 15"
run "Id1 = 1234567; off" "Id2 = 1234567; on"
bad twice "line #$((lines + 6)): \[APRS\] Id2: 1234567 has a line already"

run "Numbers = 262999" "$P" "$E" "[Service.a]" "$T" "Allow = text" "Numbers = 262999"
bad service "Numbers: 262999 belongs to \[Service.a\]"
run "Numbers = 262999" "$P" "$E" "[Service.a]" "$T" "Allow = position"
good position
expect_not position "it gets none"
run "Enable = false" "$P" "$E" "[Service.a]" "$T" "Allow = position"
good off
expect off "NOTE: \[Service.a\] Allow = position: without \[APRS\] Enable = true it gets none"

for ids in 262999 "262*"; do
	run "Numbers = 262999" "$P" "$E" "[MMDVMClient.net]" "$E" "MasterAddress = 192.0.2.2" "MasterPort = 62031" "DmrId = 1234018" \
		"Password = x" "Callsign = N0CALL" "PrivateCalls = true" "PrivateIds = $ids"
	good "in $ids"
	expect "in $ids" "$NOTE of \[MMDVMClient.net\] as well"
done
# two connections with the list of [MMDVMClient]: one line
run "Numbers = 262999" "$P" "$E" "[MMDVMClient]" "$E" "MasterAddress = 192.0.2.2" "MasterPort = 62031" "DmrId = 1234018" \
	"Password = x" "Callsign = N0CALL" "PrivateCalls = true" "PrivateIds = 262999" "[MMDVMClient.50]" "$E" "[MMDVMClient.55]" "$E"
good inherited
expect inherited "$NOTE of \[MMDVMClient[^]]*\], \[MMDVMClient.*\] as well"
[ "$(printf '%s\n' "$out" | grep -c "$NOTE")" = 1 ] || fail "inherited: not one line"

[ $fails -eq 0 ] && echo "inicheck_aprs: ok"
exit $fails
