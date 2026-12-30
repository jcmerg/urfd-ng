#!/bin/bash
# The multiref group in a stack that is up (run_all.sh does this): one tcd for both
# reflectors. tcd-a and tcd-b stopped, urfd-b's [Transcoder] with a password, and one tcd in
# urfd-a's network namespace with two Reflector lines (module A of each), then the phases
# of tests/test_multiref.py, each after its step here:
#   both     both reflectors up: a stream on module A of each at once
#   bdown    urfd-b stopped: urfd-a's stream passes, tcd tries rb again ("rb: " lines)
#   bback    urfd-b started: rb/A linked again (MULTIREF_SECONDS), a stream on urfd-b passes
#   hung     urfd-b paused (docker pause) during a stream on urfd-a (and one on urfd-b)
#   fixed    the tcd with a pretend DV3003 (mixed, image tcd-fake as the ambe group) and
#            DeviceChannels = fixed: DeviceModules = rb/A ra/A; the test sets ra/A rb/A by
#            the monitor and saves tcd.ini; fixedswap: the tcd started again from that file
#   wrongpw  urfd-b with another password, restarted: tcd's rb is refused, urfd-a passes
# The tcd's monitor is on 8090; the logs of urfd-a, urfd-b and the tcd go to
# out/stacks/<stack>/multiref/ (the tests read them).
#   tools/multiref_run.sh <stack>       1 when tests failed
cd "$(dirname "$0")/.."
name=$1
proj="e2e-$name"; dir="out/stacks/$name/multiref"; cfg="out/stacks/$name/config"
net=$(cat "out/stacks/$name/net")
urfdb_ini="$cfg/urfd-b/urfd.ini"
mkdir -p "$dir/cfg"
command rm -f "$dir"/*.log
command cp -f "$urfdb_ini" "$dir/urfd-b.ini.orig"

# killed or not: urfd-b unpaused with its config, no tcd of this group left, tcd-a and tcd-b back
pump=""
cleanup() {
    docker unpause "$proj-urfd-b-1" >/dev/null 2>&1
    docker rm -f "$proj-multiref" "$proj-multiref-fake" >/dev/null 2>&1
    command cp -f "$dir/urfd-b.ini.orig" "$urfdb_ini"
    ./stack.sh restart "$name" urfd-b >/dev/null 2>&1   # tcd-b follows (stack.sh)
    docker start "$proj-tcd-a-1" >/dev/null 2>&1
    [ -n "$pump" ] && { kill $pump 2>/dev/null; wait $pump 2>/dev/null; }
}
trap cleanup EXIT
trap 'exit 1' INT TERM

# urfd-b's [Transcoder] with a password (BindingAddress 0.0.0.0: the tcd comes from urfd-a's address)
urfdb_pw() {   # <password>
    awk -v pw="$1" '/^\[/ { sect = $0 }
        sect == "[Transcoder]" && /^(Password|BindingAddress)[[:space:]]*=/ { next }
        { print }
        /^\[Transcoder\]/ { print "BindingAddress = 0.0.0.0"; print "Password = " pw }' "$dir/urfd-b.ini.orig" > "$urfdb_ini"
}
# the tcd's ini: tcd-a's without the reflector keys, with a Reflector line per reflector
{ grep -vE '^(ServerAddress|Port|Password|Modules|StandbyModules|DeviceModules|DeviceSerial|DeviceChannels|MonitorHttpPort|MonitorStatsPort|StatsLog|StatsLogDir)[[:space:]]*=' "$cfg/tcd-a/tcd.ini"
  echo "Reflector = ra 127.0.0.1   10100 -         A"
  echo "Reflector = rb $net.20 10100 multiref1 A"
  echo "MonitorHttpPort = 8090"
  echo "MonitorStatsPort = 8091"
  echo "StatsLog = false"; } > "$dir/cfg/tcd.ini"

# waits up to <s> seconds for <pattern> in the log of <container> since <since>; prints the seconds it took
wait_log() {   # <container> <since> <pattern> <s>
    local t0=$(date +%s)
    while [ $(( $(date +%s) - t0 )) -lt "$4" ]; do
        docker logs --since "$2" "$1" 2>&1 | grep -qE "$3" && { echo $(( $(date +%s) - t0 )); return 0; }
        sleep 0.5
    done
    echo -1; return 1
}

docker stop "$proj-tcd-a-1" "$proj-tcd-b-1" >/dev/null
urfdb_pw multiref1
docker restart "$proj-urfd-b-1" >/dev/null    # not stack.sh: it would start tcd-b again
start=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker rm -f "$proj-multiref" >/dev/null 2>&1
docker run -d --name "$proj-multiref" --network "container:$proj-urfd-a-1" --cap-add SYS_NICE \
    -v "$(pwd)/$dir/cfg:/usr/local/etc/tcd" "urfd-e2e-tcd:${E2E_TAG:-latest}" >/dev/null

# the logs written anew every half second (see dcszero_run.sh: Docker Desktop's file sharing)
( while :; do
    for c in urfd-a-1 urfd-b-1 multiref multiref-fake; do
        docker logs --since "$start" "$proj-$c" > "$dir/$c.log.tmp" 2>&1 && mv -f "$dir/$c.log.tmp" "$dir/$c.log"
    done
    sleep 0.5
  done ) & pump=$!

rc=0
phase() {   # <name> [VAR=value ...]: the tests of a phase, after the logs caught up
    local ph=$1; shift
    echo "--- multiref phase $ph $*"
    sleep 1.5
    ./stack.sh exec "$name" env MULTIREF_PHASE="$ph" MULTIREF_LOGS="/e2e/$dir" "$@" \
        pytest -q tests/test_multiref.py -p no:cacheprovider || rc=1
}

wait_log "$proj-multiref" "$start" "rb: Connected to the reflector at .*: modules? A" 30 >/dev/null
wait_log "$proj-multiref" "$start" "[0-9] Connected to the reflector at .*: modules? A|ra: Connected to the reflector at .*: modules? A" 10 >/dev/null
phase both

docker stop "$proj-urfd-b-1" >/dev/null
phase bdown

since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker start "$proj-urfd-b-1" >/dev/null
s=$(wait_log "$proj-multiref" "$since" "rb: Connected to the reflector at .*: modules? A" 30)
phase bback MULTIREF_SECONDS="$s"

# paused about 2 s into the stream on urfd-a (the test waits 1 s before it sends)
( sleep 4.5; docker pause "$proj-urfd-b-1" >/dev/null ) & pauser=$!
phase hung
wait $pauser 2>/dev/null
docker unpause "$proj-urfd-b-1" >/dev/null

# fixed channels: the tcd with a pretend DV3003 in mixed mode (as tools/ambe_stack.sh): its
# first module in the order gets D-Star (channel 0) and DMR (channel 1), the second DMR (2)
stick="usb-FTDI_DVstick-33_FAKE3003-if00-port0"
fake_ini() {   # <DeviceModules>
    mkdir -p "$dir/fake"
    # D-Star and DMR on the stick: a codec plugin's CodecDStar/CodecDMR lines left out
    { grep -vE '^[[:space:]]*(CodecDStar|CodecDMR)[[:space:]]*=' "$dir/cfg/tcd.ini"
      echo "DeviceSerial = $stick mixed"
      echo "DeviceChannels = fixed"
      echo "DeviceModules = $1"; } > "$dir/fake/tcd.ini"
}
fake_start() {
    docker rm -f "$proj-multiref-fake" >/dev/null 2>&1
    local since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    docker run -d --name "$proj-multiref-fake" --network "container:$proj-urfd-a-1" --cap-add SYS_NICE \
        -v "$(pwd)/$dir/fake:/cfg" -e LD_PRELOAD=/usr/local/lib/fake_serial_shim.so "tcd-fake:${E2E_TAG:-latest}" sh -c \
        "fake_ambe.py $stick --channels 3 --answer-voice 1e9 --tty ttyUSB8 --control 4999 & sleep 1; exec tcd /cfg/tcd.ini" >/dev/null
    wait_log "$proj-multiref-fake" "$since" "rb: Connected to the reflector at .*: modules? A" 30 >/dev/null
    wait_log "$proj-multiref-fake" "$since" "ra: Connected to the reflector at .*: modules? A" 10 >/dev/null
}
docker stop "$proj-multiref" >/dev/null
fake_ini "rb/A ra/A"; fake_start
phase fixed MULTIREF_FIRST=b
fake_start   # from the tcd.ini the monitor saved: DeviceModules = ra/A rb/A
phase fixedswap MULTIREF_FIRST=a
docker rm -f "$proj-multiref-fake" >/dev/null 2>&1
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker start "$proj-multiref" >/dev/null
wait_log "$proj-multiref" "$since" "ra: Connected to the reflector at .*: modules? A" 30 >/dev/null

urfdb_pw multiref2
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker restart "$proj-urfd-b-1" >/dev/null
wait_log "$proj-multiref" "$since" "rb: Module A: the reflector refused the password" 30 >/dev/null
phase wrongpw

# as before (cleanup): the stack's config, tcd-a and tcd-b running, no tcd of this group
exit $rc
