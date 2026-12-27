#!/bin/bash
# The private group in a stack that is up (run_all.sh does this, with E2E_VARIANT=private):
# the phases of tests/test_private.py (@pytest.mark.phase, E2E_PHASE), each after its step
# here:
#   voice     private calls between the hotspots and M17 clients, urfd-a and tcd-a as
#             config-variants/private has them
#   blocked   urfd-a restarted with [MMDVM] BlockProtocols = M17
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

# urfd-a restarted with a change of its urfd.ini (stdin, tools/ini_patch.py syntax)
changed() {
    local since i
    cat > "$ctl/patch.ini"
    python3 -I tools/ini_patch.py "out/stacks/$name/config/urfd-a/urfd.ini" "$ctl/patch.ini"
    since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    ./stack.sh restart "$name" urfd-a >/dev/null 2>&1
    for i in $(seq 1 40); do
        docker logs --since "$since" "e2e-$name-tcd-a-1" 2>&1 | grep -q "opened for module" && break
        sleep 1
    done
    sleep 3
}

phase voice
changed <<< $'[MMDVM]\nBlockProtocols = M17'
phase blocked

kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null
exit $rc
