#!/bin/bash
# The private group in a stack that is up (run_all.sh does this, with E2E_VARIANT=private):
# the phases of tests/test_private.py (@pytest.mark.phase, E2E_PHASE), each after its step
# here:
#   voice     private calls between the hotspots, urfd-a and tcd-a as config-variants/private has them
# tools/hup_watch.sh does the reloads the tests ask for in PRIVATE_CTL (out/stacks/<stack>/private).
#   tools/private_run.sh <stack>       1 when tests failed
cd "$(dirname "$0")/.."
name=$1
ctl="out/stacks/$name/private"
rm -rf "$ctl"; mkdir -p "$ctl"
tools/hup_watch.sh "$name" "$ctl" & watcher=$!
rc=0
phase() {   # <name> [VAR=value ...]: the tests of a phase
    local ph=$1; shift
    echo "--- private phase $ph $*"
    ./stack.sh exec "$name" env E2E_PHASE="$ph" PRIVATE_CTL="/e2e/$ctl" "$@" \
        pytest -q tests/test_private.py -p no:cacheprovider || rc=1
}

phase voice

kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null
exit $rc
