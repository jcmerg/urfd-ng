#!/bin/bash
# Smoke test of a urfd build: two reflectors on 127.0.0.1 and 127.0.0.2, interlinked
# over URF (module A) and native DCS (module S), and stress.py against the first one: clients that link and go silent
# (keepalive timeouts), D-Star streams, a DCS header from an unlinked address,
# garbage to every port. Meanwhile the second reflector is stopped and continued, so
# the first one removes the peer and adds it again. At the end the first reflector
# must still link a client: a deadlock fails the run, also without a sanitizer.
#
#   ci/smoke/run.sh <urfd binary> [seconds]
# With a sanitizer build the reports go to $SMOKE_OUT/<a|b>/<sanitizer>.<pid>
# (TSAN_OPTIONS / ASAN_OPTIONS log_path); any report fails the run.
set -u
URFD=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
DURATION=${2:-150}
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${SMOKE_OUT:-$(mktemp -d)}
mkdir -p "$OUT"
echo "smoke: urfd $URFD, ${DURATION} s, output in $OUT"

# the configuration of reflector <name> <callsign> <address> <peer callsign> <peer address>
config() {
    local d="$OUT/$1"
    mkdir -p "$d"
    : > "$d/urfd.whitelist"; : > "$d/urfd.blacklist"; : > "$d/urfd.terminal"
    : > "$d/dmrid.dat"; : > "$d/nxdn.dat"; : > "$d/ysfnode.dat"
    # URF on module A, native DCS on module S
    printf '%s %s A\nDCS%s %s S\n' "$4" "$5" "${4#URF}" "$5" > "$d/urfd.interlink"
    sed -e "s/^Callsign = URF???/Callsign = $2/" \
        -e "s/^# Callsign = DCS363 .*/Callsign = DCS${2#URF}/" \
        -e "s/^RegistrationName = .*/RegistrationName = $2/" \
        -e "s/^IPv4Binding = .*/IPv4Binding = $3\nIPv4External = $3/" \
        -e "/^\[Transcoder\]/,/^\[/ s/^Port = .*/Port = 0/" \
        -e "/^\[WebSocket\]/,/^\[/ s/^Port = .*/Port = 10102\nBindingAddress = $3/" \
        -e "s/^Mode = http/Mode = file/" \
        -e "s|/usr/local/etc/urfd/|$d/|" \
        -e "s|^PidPath = .*|PidPath = $d/urfd.pid|" \
        "$HERE/../../config/urfd.full.ini" > "$d/urfd.ini"
    printf '\n[DHT]\nEnable = false\n\n[MMDVM]\nEnable = true\nPort = 62030\nRequireAuth = false\nTG9 = A,TS2\n' >> "$d/urfd.ini"
    # hotspots of stress.py: 2629000-2629099
    for i in $(seq 0 99); do
        printf '%d;DL9M%s;Smoke;\n' $((2629000 + i)) "$(printf "\\$(printf '%03o' $((65 + i / 26)))\\$(printf '%03o' $((65 + i % 26)))")"
    done > "$d/dmrid.dat"
}
config a URF001 127.0.0.1 URF002 127.0.0.2
config b URF002 127.0.0.2 URF001 127.0.0.1

# the sanitizers write next to the logs
export TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=0:second_deadlock_stack=1:history_size=4}"
export ASAN_OPTIONS="${ASAN_OPTIONS:-halt_on_error=0:detect_leaks=0:abort_on_error=0}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=0}"
start() {
    (cd "$OUT/$1" && TSAN_OPTIONS="$TSAN_OPTIONS:log_path=$OUT/$1/tsan" \
        ASAN_OPTIONS="$ASAN_OPTIONS:log_path=$OUT/$1/asan" UBSAN_OPTIONS="$UBSAN_OPTIONS:log_path=$OUT/$1/ubsan" \
        exec "$URFD" "$OUT/$1/urfd.ini" > "$OUT/$1/urfd.log" 2>&1) &
    eval "PID_$1=$!"
}
start a
start b
cleanup() { kill -TERM "$PID_a" "$PID_b" 2>/dev/null; sleep 3; kill -KILL "$PID_a" "$PID_b" 2>/dev/null; }
trap cleanup EXIT

# the peers are up, URF and DCS, on both sides
for _ in $(seq 60); do
    grep -q "New peer URF002" "$OUT/a/urfd.log" && grep -q "New peer DCS002" "$OUT/a/urfd.log" && grep -q "New peer URF001" "$OUT/b/urfd.log" && grep -q "New peer DCS001" "$OUT/b/urfd.log" && break
    sleep 1
done
for p in a:URF002 a:DCS002 b:URF001 b:DCS001; do
    grep -q "New peer ${p#*:}" "$OUT/${p%%:*}/urfd.log" || { echo "smoke: urfd-${p%%:*} has no peer ${p#*:} after 60 s"; tail -30 "$OUT/${p%%:*}/urfd.log"; exit 1; }
done

# the peer goes away (URF keepalive timeout 30 s) and comes back, while the stress runs
(
    end=$((SECONDS + DURATION - 45))
    while [ $SECONDS -lt $end ]; do
        sleep 10; kill -STOP "$PID_b"; sleep 35; kill -CONT "$PID_b"
    done
) &
CHURN=$!
python3 "$HERE/stress.py" 127.0.0.1 "$DURATION"
rc=$?
kill "$CHURN" 2>/dev/null; kill -CONT "$PID_b" 2>/dev/null

echo "smoke: urfd-a: $(grep -c 'keepalive timeout' "$OUT/a/urfd.log") keepalive timeouts, $(grep -c 'New peer' "$OUT/a/urfd.log") peer links, $(grep -c 'Opening stream' "$OUT/a/urfd.log") streams"
# the streams on a's interlinked modules reach b: A over URF, S over DCS
for p in A:URF001 S:DCS001; do
    n=$(grep -c "Opening stream on module ${p%%:*} for client ${p#*:}" "$OUT/b/urfd.log")
    echo "smoke: urfd-b: $n streams on module ${p%%:*} from peer ${p#*:}"
    [ "$n" -gt 0 ] || { echo "smoke: no stream of urfd-a reached urfd-b over ${p#*:}"; rc=1; }
done
kill -0 "$PID_a" 2>/dev/null || { echo "smoke: urfd-a died"; tail -40 "$OUT/a/urfd.log"; rc=1; }
kill -0 "$PID_b" 2>/dev/null || { echo "smoke: urfd-b died"; tail -40 "$OUT/b/urfd.log"; rc=1; }

reports=$(ls "$OUT"/a/tsan.* "$OUT"/a/asan.* "$OUT"/a/ubsan.* "$OUT"/b/tsan.* "$OUT"/b/asan.* "$OUT"/b/ubsan.* 2>/dev/null)
if [ -n "$reports" ]; then
    for f in $reports; do echo "===== $f"; cat "$f"; done
    echo "smoke: sanitizer reports: $(echo "$reports" | wc -l)"
    rc=1
fi
[ $rc -eq 0 ] && echo "smoke: passed"
exit $rc
