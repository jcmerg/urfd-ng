#!/bin/bash
# The dcszero group in a stack that is up (run_all.sh does this): urfd-a's [DCSClient] mapping C pointed at the
# runner (the stack's config copy), a restart of urfd-a, its log followed into out/stacks/<stack>/dcszero/urfd-a.log,
# and tests/test_dcs_zero_sid.py, which plays the DCS reflector.
#   tools/dcszero_run.sh <stack>       1 when tests failed
cd "$(dirname "$0")/.."
name=$1
proj="e2e-$name"; dir="out/stacks/$name/dcszero"; ini="out/stacks/$name/config/urfd-a/urfd.ini"
mkdir -p "$dir"
# Map1 = <urfd-b>,30051,C,C -> <runner>,30051,C,C (urfd-b is .20, the runner .100 of the stack's net)
sed -i.bak -E 's/^(Map1 = [0-9]+\.[0-9]+\.[0-9]+)\.20,30051,C,C/\1.100,30051,C,C/' "$ini" && rm -f "$ini.bak"
grep -q '^Map1 = .*\.100,30051,C,C' "$ini" || { echo "dcszero: no DCSClient Map1 to point at the runner in $ini"; exit 1; }
since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
./stack.sh restart "$name" urfd-a >/dev/null 2>&1
for i in $(seq 1 40); do
    docker logs --since "$since" "$proj-urfd-a-1" 2>&1 | grep -q "DCSClient: initialized" && break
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
./stack.sh exec "$name" env DCSZERO_LOG="/e2e/$log" pytest -q tests/test_dcs_zero_sid.py -p no:cacheprovider || rc=1
kill $pump 2>/dev/null; wait $pump 2>/dev/null
exit $rc
