#!/bin/sh
# The [Access] section as inicheck reads it: the keys, the rules with their lines, the defaults.
# usage: inicheck_access.sh [path of inicheck]
INICHECK=${1:-../../reflector/inicheck}
EXAMPLE=../../config/urfd.full.ini
TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$TMP"' EXIT
fails=0

sed -e 's/^Callsign = URF???/Callsign = URF001/' -e 's/^IPv4Binding = .*/&\nIPv4External = 192.0.2.1/' "$EXAMPLE" > "$TMP/base.ini"
lines=$(wc -l < "$TMP/base.ini")

# the example as build.yml prepares it, plus an [Access] section with the lines given here;
# the first of them is line $((lines + 2)). Sets out and rc
run() {
	{ cat "$TMP/base.ini"; echo "[Access]"; for l in "$@"; do echo "$l"; done; } > "$TMP/urfd.ini"
	out=$("$INICHECK" -v "$TMP/urfd.ini" 2>&1); rc=$?
}
fail() { echo "FAIL $1"; fails=$((fails + 1)); }
expect() { printf '%s\n' "$out" | grep -q -- "$2" || fail "$1: no '$2'"; }
expect_not() { if printf '%s\n' "$out" | grep -q -- "$2"; then fail "$1: found '$2'"; fi; }
good() { [ $rc -eq 0 ] || fail "$1: refused"; expect_not "$1" "ERROR"; }
bad() { [ $rc -ne 0 ] || fail "$1: accepted"; expect "$1" "$2"; }

# good rules, stored in the order of their numbers
run "Backend = ini" "Default = Listen" "Rule10 = 12345*; modules=-; talk=no" "Rule2 = N0CALL; mode=m17; modules=ST; talk=no; until=2030-01-10T18:00"
good rules
expect_not rules "Unexpected parameter"
expect rules '"accessEnable": true'
expect rules '"accessBackend": "ini"'
expect rules '"accessDefault": "listen"'
expect rules '"accessRules": "N0CALL; mode=m17.*12345'

# the section alone, and none
run
good empty
expect empty '"accessEnable": true'
expect empty '"accessBackend": "ini"'
expect empty '"accessDefault": "allow"'
out=$("$INICHECK" -v "$TMP/base.ini" 2>&1); rc=$?
good none
expect none '"accessEnable": false'

# a bad rule is named with its line
run "Rule1 = N0CALL" "Rule2 = N0CALL; talk=maybe"
bad answer "line #$((lines + 3)): \[Access\] Rule2: talk \"maybe\""
run "Rule1 = N0*CALL"
bad who "line #$((lines + 2)): \[Access\] Rule1: who"
run "Rule1 = N0CALL; until=tomorrow"
bad time "Rule1: until \"tomorrow\" is no time"
run "Rule1 = N0CALL" "Rule01 = 1234567"
bad twice "line #$((lines + 3)): \[Access\] Rule01 is there twice"

run "Backend = redis"
bad backend "\[Access\] Backend must be ini, sqlite, mysql, postgresql or api"
run "Default = maybe"
bad default "line #$((lines + 2)): \[Access\] Default = maybe: allow, listen or deny"
for a in listen talk; do
	run "Rule1 = *; $a=ask"
	bad ask "Rule1: ask needs Service"
done

# a login beside the protocol
run "Rule1 = *; modules=S; talk=login" "LoginDays = 7"
good login
expect login '"accessLoginDays": 7'
run "Rule1 = link; modules=S; listen=no" "LoginNet = 192.0.2.0/24, ipv6/56"
good link
expect link '"accessLoginNet": "192.0.2.0/24 ipv6/56"'
run "Rule1 = *; listen=login" "LoginNet = none"
good none
for net in 24 ipv6 ipv6/32; do
	run "Rule1 = *; listen=login" "LoginNet = $net"
	bad "LoginNet $net" "LoginNet: .$net. is no network"
done
run "Rule1 = link; listen=login"
bad link "Rule1: link: no ip="
run "Rule1 = *; listen=login"
good "login to listen"

# an address
run "Rule1 = *; ip=192.0.2.0/24; modules=S" "Rule2 = *; ip=2001:db8:1:2::/64"
good address
run "Rule1 = *; ip=192.0.2.0/33"
bad "no address" "Rule1: ip \"192.0.2.0/33\" is no address or network"

# a program that decides
GATE="[Service.gate]
Token = 0123456789abcdef
Allow = access"
run "Rule1 = *; talk=ask" "Service = gate" "$GATE"
good "ask with a service"
expect_not "ask with a service" "Allow = access does nothing"
expect "ask with a service" '"accessService": "gate"'
expect "ask with a service" '"accessAskTimeout": 1000'
expect "ask with a service" '"accessOnTimeout": "last"'
run "Backend = api" "Service = gate" "AskTimeout = 500" "OnTimeout = Deny" "$GATE"
good api
expect api '"accessBackend": "api"'
expect api '"accessAskTimeout": 500'
expect api '"accessOnTimeout": "deny"'
run "Backend = api" "$GATE"
bad "api alone" "\[Access\] Backend = api needs Service"
run "Service = gate"
bad "no service" "\[Access\] Service = gate: there is no \[Service.gate\]"
run "Service = gate" "[Service.gate]" "Token = 0123456789abcdef" "Allow = position"
bad "no right" "\[Access\] Service = gate: \[Service.gate\] needs Allow = access"
run "$GATE"
good "not named"
expect "not named" "WARNING: \[Service.gate\] Allow = access does nothing"
run "OnTimeout = maybe"
bad timeout "line #$((lines + 2)): \[Access\] OnTimeout = maybe: last, deny or allow"

# a database: the login's settings unless the section has its own; a build may lack the backend
for b in sqlite mysql postgresql; do
	run "Backend = $b" "Refresh = 5" "Host = db.example" "Path = /tmp/access.db" "Rule1 = N0CALL; talk=no"
	expect_not database "Unexpected parameter"
	case "$out" in
		*"Backend = $b, but this urfd was built without it"*) [ $rc -ne 0 ] || fail "$b: accepted" ;;
		*) good "$b" ;;
	esac
	expect "$b" "\"accessBackend\": \"$b\""
	expect "$b" '"accessTable": "urfd_access"'
	expect "$b" '"accessRefresh": 5'
	expect "$b" '"accessHost": "db.example"'
	expect "$b" '"accessPath": "/tmp/access.db"'
done
sed -i.bak 's/^\[Credentials\]/&\nHost = login.example\nPort = 3307\nUser = reader\nPassword = changeme\nTimeout = 7/' "$TMP/base.ini"
run "Port = 3308"
good inherited
expect inherited '"accessHost": "login.example"'
expect inherited '"accessPort": 3308'
expect inherited '"accessDatabase": "urfd"'
expect inherited '"accessUser": "reader"'
expect inherited '"accessPassword": "changeme"'
expect inherited '"accessTimeout": 7'
expect inherited '"accessRefresh": 60'
expect inherited '"accessPath": ".*/credentials.db"'
mv -f "$TMP/base.ini.bak" "$TMP/base.ini"
run "Refresh = 4"
expect refresh '"accessRefresh": 60'
run "Table = a;b"
bad table "\[Access\] Table may only contain"

# a protocol of no built-in name may be a plugin's
run "Rule1 = *; mode=DCS,DExtra; talk=no"
good modes
expect_not modes "is no protocol"
run "Rule1 = *; mode=DCS,Foo; talk=no"
good mode
expect mode "NOTE: line #$((lines + 2)): \[Access\] Rule1: Foo is no protocol of urfd"
run "Foo = 1" "Rule = N0CALL"
expect unknown "Unexpected parameter: 'Foo'"
expect unknown "Unexpected parameter: 'Rule'"

[ $fails -eq 0 ] && echo "inicheck_access: ok"
exit $fails
