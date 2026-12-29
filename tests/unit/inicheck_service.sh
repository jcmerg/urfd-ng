#!/bin/sh
# The [Service.<id>] sections as inicheck reads them: collisions, what they need elsewhere, the token.
# usage: inicheck_service.sh [path of inicheck]
INICHECK=${1:-../../reflector/inicheck}
EXAMPLE=../../config/urfd.full.ini
TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$TMP"' EXIT
fails=0

sed -e 's/^Callsign = URF???/Callsign = URF001/' -e 's/^IPv4Binding = .*/&\nIPv4External = 192.0.2.1/' \
	-e 's/^\[Modules\]/&\nTGS = 4712/' "$EXAMPLE" > "$TMP/base.ini"
printf '%s\n' "[Private]" "Enable = true" >> "$TMP/base.ini"
lines=$(wc -l < "$TMP/base.ini")

# the example with [Private] on and the lines given here, the first one is line $((lines + 1))
run() {
	{ cat "$TMP/base.ini"; for l in "$@"; do echo "$l"; done; } > "$TMP/urfd.ini"
	out=$("$INICHECK" -v "$TMP/urfd.ini" 2>&1); rc=$?
	expect_not "a token" "0123456789abc"
}
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
expect() { printf '%s\n' "$out" | grep -q -- "$2" || fail "$1: no '$2'"; }
expect_not() { if printf '%s\n' "$out" | grep -q -- "$2"; then fail "$1: found '$2'"; fi; }
good() { [ $rc -eq 0 ] || fail "$1: refused"; expect_not "$1" "ERROR"; }
bad() { [ $rc -ne 0 ] || fail "$1: accepted"; expect "$1" "$2"; }
T="Token = 0123456789abcdef"

run "[Service.status]" "$T" "Allow = text,voice" "Numbers = 4711,4713" "Name = STATUS" \
	"[Service.gate]" "$T" "Allow = access,credentials" \
	"[Service.rund]" "$T" "Allow = announce,listen,position" "Modules = A" "Callsign = N0CALL"
good three
expect_not three "is no section of urfd"
expect three '"Numbers": "4711,4713"'
run
good none

run "[Service.status]" "$T" "Allow = text" "Numbers = 4712"
bad talkgroup "line #$((lines + 4)): \[Service.status\] Numbers: 4712 is a mapped talkgroup"
run "[Service.status]" "$T" "Allow = text" "Numbers = 4710" "[MMDVM]" "TG4710 = A"
bad mmdvm "Numbers: 4710 is a mapped talkgroup"
run "[Service.a]" "$T" "Allow = text" "Numbers = 4711" "Name = RUND" "[Service.b]" "$T" "Allow = voice" "Numbers = 4711" "Name = rund"
bad number "line #$((lines + 9)): \[Service.b\] Numbers: 4711 belongs to \[Service.a\] already"
bad name "line #$((lines + 10)): \[Service.b\] Name: RUND belongs to \[Service.a\] already"
for r in access credentials; do
	run "[Service.a]" "$T" "Allow = $r" "[Service.b]" "$T" "Allow = $r"
	bad "$r" "line #$((lines + 6)): \[Service.b\] Allow: only one service has $r, \[Service.a\] already"
done
run "[Service.a]" "$T" "Allow = access" "[Service.A]" "$T" "Allow = position"
bad twice "line #$((lines + 4)): \[Service.A\] is there twice"
run "[Service.a b]" "$T"
bad id "line #$((lines + 1)): \[Service.a b\] needs a name"
run "[Service.a]" "Allow = position"
bad token "line #$((lines + 1)): \[Service.a\] Token: at least 16 characters"
run "[Service.a]" "$T" "Allow = position" "Foo = 1"
good unknown
expect unknown "Unexpected parameter: 'Foo'"
run "[Service.a]" "$T" "Allow = position" "Numbers = 4711"
good unused
expect unused "WARNING: line #$((lines + 4)): \[Service.a\] Numbers does nothing"

# where a program sends and listens: transcoded, and open to it
M="Allow = announce,listen"
run "[Service.a]" "$T" "$M" "Callsign = N0CALL" "Modules = AS"
bad "no transcoder" "line #$((lines + 5)): \[Service.a\] Modules: S is not a transcoded module"
expect_not "no transcoder" "Modules: A is"
run "[Modules]" "ProtocolsA = M17" "[Service.a]" "$T" "$M" "Callsign = N0CALL" "Modules = A"
bad "module closed" "\[Service.a\] Modules: A is closed to Service (\[Modules\] ProtocolsA)"
run "[Modules]" "ProtocolsA = M17,Service" "[Service.a]" "$T" "$M" "Callsign = N0CALL" "Modules = A"
good "module open"

run "Enable = false" "[Service.a]" "$T" "Allow = text" "Numbers = 4711"
bad private "text and voice need \[Private\] Enable = true"
run "Enable = false" "[Service.a]" "$T" "Allow = access"
good "access without private calls"
run "[WebSocket]" "Enable = false" "[Service.a]" "$T" "Allow = access"
bad websocket "line #$((lines + 3)): \[Service.a\] needs \[WebSocket\] Enable = true"

# the logins from a program
C="Allow = credentials"
run "[Service.gate]" "$T" "$C"
good "not used"
expect "not used" "WARNING: \[Service.gate\] Allow = credentials does nothing"
run "[Credentials]" "Backend = api" "Service = gate" "[Service.gate]" "$T" "$C"
good logins
expect_not logins "WARNING: \[Service.gate\]"
expect logins '"credBackend": "api"'
expect logins '"credService": "gate"'
run "[Credentials]" "Backend = api" "[Service.gate]" "$T" "$C"
bad "logins alone" "\[Credentials\] Backend = api needs Service"
run "[Credentials]" "Backend = api" "Service = gate" "[Service.gate]" "$T" "Allow = access"
bad "no right" "\[Credentials\] Service = gate: \[Service.gate\] needs Allow = credentials"

[ $fails -eq 0 ] && echo "inicheck_service: ok"
exit $fails
