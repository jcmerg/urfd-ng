#!/bin/bash
# The aprs group in a stack that is up (run_all.sh does this, with E2E_VARIANT=aprs):
# tests/test_aprs.py in the runner, which plays APRS-IS itself (tools/fake_aprsis.py), with
# tools/hup_watch.sh for the reloads the tests ask for in APRS_CTL (out/stacks/<stack>/aprs).
#   tools/aprs_run.sh <stack>       1 when tests failed
cd "$(dirname "$0")/.."
name=$1
ctl="out/stacks/$name/aprs"
rm -rf "$ctl"; mkdir -p "$ctl"
tools/hup_watch.sh "$name" "$ctl" & watcher=$!
rc=0
./stack.sh exec "$name" env APRS_CTL="/e2e/$ctl" pytest -q tests/test_aprs.py -p no:cacheprovider || rc=1
kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null
exit $rc
