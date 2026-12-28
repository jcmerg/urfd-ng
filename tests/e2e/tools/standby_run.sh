#!/bin/bash
# The standby group in a stack that is up (run_all.sh does this): a second tcd in urfd-a's
# network namespace with "StandbyModules = A" (urfd 4.26.0, tcd 0.11.0), and the phases
# of tests/test_standby.py, each after its step here:
#   busy      both run: the standby is told 'B' (another transcoder has the module)
#   takeover  tcd-a stopped (its connection closes): the standby takes module A over
#   back      tcd-a started again: it takes module A back, the standby gives it up
#   hung      tcd-a paused (frozen, its connection open, the kernel answers the keepalive):
#             urfd 4.40.6 closes it 20 s after its pings stopped (tcd 0.22.8), the standby
#             takes over; tcd-a unpaused takes module A back
#   wrongpw   urfd-a with a [Transcoder] Password, tcd-a with it, the standby with a wrong
#             one: refused, and tcd-a stopped it still does not take module A over
#   rightpw   the standby with the right one: it takes module A over
# The standby's monitor is on 8090 (tcd-a's on 8080); the logs of urfd-a, tcd-a and the
# standby go to out/stacks/<stack>/standby/ (the tests read them).
#   tools/standby_run.sh <stack>       1 when tests failed
cd "$(dirname "$0")/.."
name=$1
proj="e2e-$name"; dir="out/stacks/$name/standby"; cfg="out/stacks/$name/config"
urfd_ini="$cfg/urfd-a/urfd.ini"; tcd_ini="$cfg/tcd-a/tcd.ini"
mkdir -p "$dir/cfg"
command rm -f "$dir"/*.log
cp "$urfd_ini" "$dir/urfd.ini.orig"; cp "$tcd_ini" "$dir/tcd.ini.orig"

# the standby's tcd.ini: tcd-a's, with module A as its only (standby) module, its own monitor ports
standby_ini() {   # <password or empty>
    { grep -vE '^(Modules|StandbyModules|MonitorHttpPort|MonitorStatsPort|StatsLog|StatsLogDir|Password)[[:space:]]*=' "$dir/tcd.ini.orig"
      echo "StandbyModules = A"
      echo "MonitorHttpPort = 8090"
      echo "MonitorStatsPort = 8091"
      echo "StatsLog = false"
      [ -n "$1" ] && echo "Password = $1"; } > "$dir/cfg/tcd.ini"
}
standby_start() {
    docker rm -f "$proj-standby" >/dev/null 2>&1
    docker run -d --name "$proj-standby" --network "container:$proj-urfd-a-1" --cap-add SYS_NICE \
        -v "$(pwd)/$dir/cfg:/usr/local/etc/tcd" "urfd-e2e-tcd:${E2E_TAG:-latest}" >/dev/null
}
# waits up to <s> seconds for <pattern> in the log of <container> since <since>; prints the seconds it took
wait_log() {   # <container> <since> <pattern> <s>
    local t0=$(date +%s)
    while [ $(( $(date +%s) - t0 )) -lt "$4" ]; do
        docker logs --since "$2" "$1" 2>&1 | grep -qE "$3" && { echo $(( $(date +%s) - t0 )); return 0; }
        sleep 0.5
    done
    echo -1; return 1
}
# the logs written anew every half second (see dcszero_run.sh: Docker Desktop's file sharing)
start=$(date -u +%Y-%m-%dT%H:%M:%SZ)
( while :; do
    for c in urfd-a-1 tcd-a-1 standby; do
        docker logs --since "$start" "$proj-$c" > "$dir/$c.log.tmp" 2>&1 && mv -f "$dir/$c.log.tmp" "$dir/$c.log"
    done
    sleep 0.5
  done ) & pump=$!

rc=0
phase() {   # <name> [VAR=value ...]: the tests of a phase, after the logs caught up
    local ph=$1; shift
    echo "--- standby phase $ph $*"
    sleep 1.5
    ./stack.sh exec "$name" env STANDBY_PHASE="$ph" STANDBY_LOGS="/e2e/$dir" "$@" \
        pytest -q tests/test_standby.py -p no:cacheprovider || rc=1
}

standby_ini ""
standby_start
wait_log "$proj-standby" "$start" "Standby, another transcoder is there.*: module A" 30 >/dev/null
phase busy

since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker stop "$proj-tcd-a-1" >/dev/null
s=$(wait_log "$proj-urfd-a-1" "$since" "Standby transcoder from .* takes over: module A" 30)
phase takeover STANDBY_SECONDS="$s"

since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker start "$proj-tcd-a-1" >/dev/null
s=$(wait_log "$proj-urfd-a-1" "$since" "Transcoder is back.*: module A" 30)
phase back STANDBY_SECONDS="$s"

since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker pause "$proj-tcd-a-1" >/dev/null
s=$(wait_log "$proj-urfd-a-1" "$since" "Standby transcoder from .* takes over: module A" 60)
phase hung STANDBY_SECONDS="$s"
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker unpause "$proj-tcd-a-1" >/dev/null
wait_log "$proj-urfd-a-1" "$since" "Transcoder is back.*: module A" 60 >/dev/null

# with a password: urfd-a and tcd-a get it, the standby a wrong one first
pw="e2e-standby-pw"
awk -v pw="$pw" '{ print } /^\[Transcoder\]/ { print "Password = " pw }' "$dir/urfd.ini.orig" > "$urfd_ini"
{ grep -vE '^Password[[:space:]]*=' "$dir/tcd.ini.orig"; echo "Password = $pw"; } > "$tcd_ini"
standby_ini "not-$pw"
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
./stack.sh restart "$name" urfd-a >/dev/null 2>&1   # tcd-a follows (stack.sh)
standby_start                                       # so does the standby
wait_log "$proj-tcd-a-1" "$since" "Connected to the reflector at .*: modules? A" 40 >/dev/null
wait_log "$proj-standby" "$since" "Module A \(standby\): the reflector refused it" 30 >/dev/null
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker stop "$proj-tcd-a-1" >/dev/null
sleep 10                                            # more than three of the standby's tries (every 3 s)
n=$(docker logs --since "$since" "$proj-urfd-a-1" 2>&1 | grep -cE "Standby transcoder from .* takes over: module A")
phase wrongpw STANDBY_TAKEOVERS="$n"

standby_ini "$pw"
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
docker restart "$proj-standby" >/dev/null
s=$(wait_log "$proj-urfd-a-1" "$since" "Standby transcoder from .* takes over: module A" 30)
phase rightpw STANDBY_SECONDS="$s"

# as before: the stack's config, tcd-a running, no standby
cp "$dir/urfd.ini.orig" "$urfd_ini"; cp "$dir/tcd.ini.orig" "$tcd_ini"
docker rm -f "$proj-standby" >/dev/null 2>&1
./stack.sh restart "$name" urfd-a >/dev/null 2>&1
sleep 1
kill $pump 2>/dev/null; wait $pump 2>/dev/null
exit $rc
