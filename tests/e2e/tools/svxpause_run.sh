#!/bin/bash
# The svxpause group in a stack that is up (run_all.sh does this): urfd-a's [SvxReflector] pointed at the runner
# (the stack's config copy), a restart of urfd-a, its log followed into out/stacks/<stack>/svxpause/urfd-a.log,
# and tests/test_svx_pause.py, which plays the SvxReflector.
#   tools/svxpause_run.sh <stack>       1 when tests failed
cd "$(dirname "$0")/.."
name=$1
proj="e2e-$name"; dir="out/stacks/$name/svxpause"; ini="out/stacks/$name/config/urfd-a/urfd.ini"
mkdir -p "$dir"
# [SvxReflector] Host = <urfd-b> -> <runner> (urfd-b is .20, the runner .100 of the stack's net), with a callsign
# whose suffix must not reach the header, and heartbeats every 3 s
sed -i.bak -E '/^\[SvxReflector\]/,/^\[SVXServer\]/{s/^(Host = [0-9]+\.[0-9]+\.[0-9]+)\.20$/\1.100/;s/^Callsign = .*/Callsign = DB0XYZ-HS\nUdpHeartbeatInterval = 3/;}' "$ini" && rm -f "$ini.bak"
sed -n '/^\[SvxReflector\]/,/^\[SVXServer\]/p' "$ini" | grep -q '^Host = .*\.100$' || { echo "svxpause: no [SvxReflector] Host to point at the runner in $ini"; exit 1; }
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
./stack.sh restart "$name" urfd-a >/dev/null 2>&1
for i in $(seq 1 40); do
    docker logs --since "$since" "$proj-urfd-a-1" 2>&1 | grep -q "SvxReflector: initialized" && break
    sleep 1
done
log="$dir/urfd-a.log"
# the log written anew every half second: Docker Desktop's file sharing shows the runner what
# "docker logs -f > file" appends to a file it holds open only much later, a new file at once
( while :; do
    docker logs --since "$since" "$proj-urfd-a-1" > "$log.tmp" 2>&1 && mv -f "$log.tmp" "$log"
    sleep 0.5
  done ) & pump=$!
rc=0
./stack.sh exec "$name" env SVXPAUSE_LOG="/e2e/$log" pytest -q tests/test_svx_pause.py -p no:cacheprovider || rc=1
kill $pump 2>/dev/null; wait $pump 2>/dev/null
exit $rc
