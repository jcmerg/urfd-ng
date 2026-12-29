#!/bin/sh
# The [Private] section as inicheck reads it: the keys and ranges, the defaults.
# usage: inicheck_private.sh [path of inicheck]
INICHECK=${1:-../../reflector/inicheck}
EXAMPLE=../../config/urfd.full.ini
TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$TMP"' EXIT
fails=0

# the example as build.yml prepares it, plus the lines given here as a [Private] section
run() {
	sed -e 's/^Callsign = URF???/Callsign = URF001/' -e 's/^IPv4Binding = .*/&\nIPv4External = 192.0.2.1/' "$EXAMPLE" > "$TMP/urfd.ini"
	[ $# -gt 0 ] && { echo "[Private]"; for l in "$@"; do echo "$l"; done; } >> "$TMP/urfd.ini"
	"$INICHECK" -v "$TMP/urfd.ini" 2>&1
}

# expect NAME PATTERN OUTPUT: the output has the pattern
expect() {
	if ! printf '%s\n' "$3" | grep -q -- "$2"; then echo "FAIL $1: no '$2'"; fails=$((fails + 1)); fi
}
# expect_not NAME PATTERN OUTPUT
expect_not() {
	if printf '%s\n' "$3" | grep -q -- "$2"; then echo "FAIL $1: found '$2'"; fails=$((fails + 1)); fi
}

out=$(run "Enable = true" "Channels = 3" "MaxTx = 120" "LocationTimeout = 60" "ReplyTimeout = 5" "Messages = false")
expect_not accepted "Private" "$out"
expect_not accepted "ERROR" "$out"
expect accepted '"privEnable": true' "$out"
expect accepted '"privChannels": 3' "$out"
expect accepted '"privMaxTx": 120' "$out"
expect accepted '"privLocationTimeout": 60' "$out"
expect accepted '"privReplyTimeout": 5' "$out"
expect accepted '"privMessages": false' "$out"

# no section: the defaults
out=$(run)
expect_not omitted "Private" "$out"
expect omitted '"privEnable": false' "$out"
expect omitted '"privChannels": 8' "$out"
expect omitted '"privMaxTx": 0' "$out"
expect omitted '"privLocationTimeout": 1440' "$out"
expect omitted '"privReplyTimeout": 10' "$out"
expect omitted '"privMessages": true' "$out"
expect omitted '"privMessageFormat": "motorola"' "$out"
expect omitted '"privTranslateMessages": true' "$out"

# the ends of the ranges are in, one beyond is not
for pair in "Channels 0 26 27" "MaxTx 0 3600 3601" "LocationTimeout 1 10080 0" "LocationTimeout 1 10080 10081" "ReplyTimeout 0 1440 1441"; do
	set -- $pair
	out=$(run "$1 = $2" "$1 = $3")
	expect_not "range $1" "Private $1" "$out"
	out=$(run "$1 = $4")
	expect "range $1 $4" "Private $1" "$out"
done

out=$(run "Foo = 1")
expect unknown "Unexpected parameter: 'Foo'" "$out"
# one of two words in any case
for f in Motorola:motorola STANDARD:standard; do
	out=$(run "MessageFormat = ${f%:*}")
	expect_not messageformat "ERROR" "$out"
	expect messageformat "\"privMessageFormat\": \"${f#*:}\"" "$out"
done
out=$(run "MessageFormat = hytera")
expect messageformat "MessageFormat = hytera: only motorola or standard is known" "$out"
expect messageformat '"privMessageFormat": "motorola"' "$out"

# a radio's own format, by its ID
out=$(run "TranslateMessages = false" "Format1234001 = Motorola" "Format1234002 = STANDARD")
expect_not formats "ERROR" "$out"
expect_not formats "Unexpected parameter" "$out"
expect formats '"privTranslateMessages": false' "$out"
expect formats '"1234001": "motorola"' "$out"
expect formats '"1234002": "standard"' "$out"
out=$(run "Format1234001 = hytera" "Format0 = motorola" "Format16777216 = motorola" "Format12x = motorola")
expect formats_wrong "Format1234001 = hytera: only motorola or standard is known" "$out"
expect formats_wrong "0 is no DMR ID" "$out"
expect formats_wrong "16777216 is no DMR ID" "$out"
expect formats_wrong "Unexpected parameter: 'Format12x'" "$out"

# PrivateCalls of the MMDVMClient connections: off by default, a named one takes it from [MMDVMClient]
links() {
	{ cat "$TMP/base.ini"; for l in "$@"; do echo "$l"; done; } > "$TMP/urfd.ini"
	"$INICHECK" -v "$TMP/urfd.ini" 2>&1
}
sed -e 's/^Callsign = URF???/Callsign = URF001/' -e 's/^IPv4Binding = .*/&\nIPv4External = 192.0.2.1/' -e '/^\[MMDVMClient\]/,/^\[/{/^\[MMDVMClient\]/!{/^\[/!d;};}' -e '/^\[MMDVMClient\]/d' "$EXAMPLE" > "$TMP/base.ini"
login="[MMDVMClient]|Enable = true|MasterAddress = 192.0.2.2|MasterPort = 62031|DmrId = 1234567|Password = x|Callsign = N0CALL"
links_ini() { oldifs=$IFS; IFS='|'; set -- $1; IFS=$oldifs; links "$@"; }
out=$(links_ini "$login|TG91 = A")
expect_not link_default "ERROR" "$out"
expect_not link_default 'PrivateCalls": true' "$out"
out=$(links_ini "$login|TG91 = A|PrivateCalls = true")
expect_not link_on "ERROR" "$out"
expect_not link_on "Unexpected parameter" "$out"
expect link_on '"mmdvmcliPrivateCalls": true' "$out"
out=$(links_ini "$login|PrivateCalls = true|[MMDVMClient.01]|TG91 = A|[MMDVMClient.02]|TG92 = A|PrivateCalls = false")
expect_not link_named "ERROR" "$out"
expect link_named 'PrivateCalls": true' "$out"
expect link_named 'PrivateCalls": false' "$out"

# in: private calls, but no unknown stations; both keys go to a named one together
out=$(links_ini "$login|PrivateCalls = In|[MMDVMClient.01]|TG91 = A|[MMDVMClient.02]|TG92 = A|PrivateCalls = true")
expect_not link_in "ERROR" "$out"
expect link_in '"mmdvmcli2PrivateCalls": true' "$out"
expect link_in '"mmdvmcli2PrivateIn": true' "$out"
expect link_in '"mmdvmcli3PrivateIn": false' "$out"

# PrivateIds: a named one in the same network takes them, one in another does not
out=$(links_ini "$login|PrivateCalls = true|PrivateIds = 262993, 262???,26*3|[MMDVMClient.01]|TG91 = A|[MMDVMClient.02]|TG92 = A|MasterAddress = 192.0.2.3")
expect ids "PrivateIds: 26\*3 is no DMR ID" "$out"
expect ids '"mmdvmcli2PrivateIds": "262993,262???"' "$out"
expect_not ids '"mmdvmcli3PrivateIds"' "$out"
expect_not ids "does nothing without PrivateCalls" "$out"
out=$(links_ini "$login|TG91 = A|PrivateIds = 262993")
expect ids_off "PrivateIds does nothing without PrivateCalls" "$out"

# the same of [OpenBridge]
obp="[OpenBridge]|Enable = true|TargetAddress = obp.example.net|TargetPort = 62035|NetworkId = 1234567|Passphrase = x|TG91 = A"
out=$(links_ini "$obp")
expect_not obp_default "ERROR" "$out"
expect_not obp_default 'PrivateCalls": true' "$out"
out=$(links_ini "$obp|PrivateCalls = true")
expect_not obp_on "ERROR" "$out"
expect_not obp_on "Unexpected parameter" "$out"
expect obp_on '"obpPrivateCalls": true' "$out"
out=$(links_ini "$obp|PrivateCalls = in|PrivateIds = 262*")
expect_not obp_ids "ERROR" "$out"
expect obp_ids '"obpPrivateIn": true' "$out"
expect obp_ids '"obpPrivateIds": "262[*]"' "$out"

# the example is untouched by a section that is not there
sed -e 's/^Callsign = URF???/Callsign = URF001/' -e 's/^IPv4Binding = .*/&\nIPv4External = 192.0.2.1/' "$EXAMPLE" > "$TMP/urfd.ini"
"$INICHECK" -q "$TMP/urfd.ini" > /dev/null 2>&1 || { echo "FAIL example: inicheck -q"; fails=$((fails + 1)); }

[ $fails -eq 0 ] && echo "inicheck_private: ok"
exit $fails
