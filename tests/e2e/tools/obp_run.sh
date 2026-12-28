#!/bin/bash
# The obp group in a stack that is up (run_all.sh does this): the real peers
# (tools/obp_peers.sh), then for each phase urfd-a's [OpenBridge] for it
# (tools/obp_stack.py), a restart of urfd-a and the tests of that phase
# (tests/test_openbridge.py, OBP_PHASE). urfd-a's log of a phase goes to
# out/stacks/<stack>/obp/logs/urfd-a.<phase>.log (the tests read it).
#   tools/obp_run.sh <stack> [<phase> ...]       1 when tests failed
cd "$(dirname "$0")/.."
name=$1; shift
phases=("$@")
[ ${#phases[@]} -gt 0 ] || phases=(py-classic py-freedmr py-private-classic py-private-freedmr py-long hblink3 hblink4 freedmr freedmr-up freedmr1 freedmr4 hblink3-long)
proj="e2e-$name"; dir="out/stacks/$name/obp"
tools/obp_peers.sh up "$name" || exit 1
# what the private calls' tests ask of the host: a reload of urfd-a
ctl="out/stacks/$name/ctl"
rm -rf "$ctl"; mkdir -p "$ctl"
tools/hup_watch.sh "$name" "$ctl" & watcher=$!
trap 'kill "$watcher" 2>/dev/null' EXIT
rc=0
for ph in "${phases[@]}"; do
    echo "--- obp phase $ph"
    python3 -I tools/obp_stack.py "$name" "$ph" >/dev/null || { rc=1; continue; }
    case "$ph" in py-*) ;; freedmr-up) tools/obp_peers.sh restart "$name" freedmr ;; *) tools/obp_peers.sh restart "$name" "$ph" ;; esac
    since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    ./stack.sh restart "$name" urfd-a >/dev/null 2>&1
    log="$dir/logs/urfd-a.$ph.log"
    for i in $(seq 1 40); do
        docker logs --since "$since" "$proj-urfd-a-1" 2>&1 | grep -q "OpenBridge: initialized" &&
            docker logs --since "$since" "$proj-tcd-a-1" 2>&1 | grep -q "Connected to the reflector at" && break
        sleep 1
    done
    sleep 2
    : > "$log"
    (tools/follow_log.sh "$log" --since "$since" "$proj-urfd-a-1" &)
    ./stack.sh exec "$name" env OBP_PHASE="$ph" OBP_STACK="$name" PRIVATE_CTL="/e2e/$ctl" \
        pytest -q tests/test_openbridge.py -p no:cacheprovider || rc=1
done
tools/obp_peers.sh down "$name"
exit $rc
