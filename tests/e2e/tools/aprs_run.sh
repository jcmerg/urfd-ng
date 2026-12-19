#!/bin/bash
# The aprs group in a stack that is up (run_all.sh does this, with E2E_VARIANT=aprs):
# tests/test_aprs.py in the runner, which plays APRS-IS itself (tools/fake_aprsis.py).
# The runner has no Docker: a test asks for a SIGHUP of urfd-a with a file <n>.hup in
# APRS_CTL (out/stacks/<stack>/aprs), this script sends it and renames the file <n>.done.
#   tools/aprs_run.sh <stack>       1 when tests failed
cd "$(dirname "$0")/.."
name=$1
proj="e2e-$name"; ctl="out/stacks/$name/aprs"
rm -rf "$ctl"; mkdir -p "$ctl"
( while :; do
    for f in "$ctl"/*.hup; do
        [ -e "$f" ] || continue
        docker exec "$proj-urfd-a-1" pkill -HUP -x urfd
        mv -f "$f" "${f%.hup}.done"
    done
    sleep 0.2
  done ) & watcher=$!
rc=0
./stack.sh exec "$name" env APRS_CTL="/e2e/$ctl" pytest -q tests/test_aprs.py -p no:cacheprovider || rc=1
kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null
exit $rc
