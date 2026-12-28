#!/bin/bash
# The access group in a stack that is up (run_all.sh does this, with E2E_VARIANT=access):
# tests/test_access.py in the runner, with tools/hup_watch.sh for the reloads the tests ask for
# in ACCESS_CTL (out/stacks/<stack>/access).
#   tools/access_run.sh <stack> [<pytest option> ...]       1 when tests failed
cd "$(dirname "$0")/.."
name=$1; shift
ctl="out/stacks/$name/access"
rm -rf "$ctl"; mkdir -p "$ctl"
tools/hup_watch.sh "$name" "$ctl" & watcher=$!
rc=0
./stack.sh exec "$name" env ACCESS_CTL="/e2e/$ctl" pytest -q tests/test_access.py -p no:cacheprovider "$@" || rc=1
kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null
exit $rc
