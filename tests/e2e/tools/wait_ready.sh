#!/bin/bash
# Waits until a stack is up: both reflectors listen and both transcoders are
# connected (at most 60 s), then 3 s more for the links between them. In place
# of a fixed pause after ./stack.sh up.
#   tools/wait_ready.sh <stack>
cd "$(dirname "$0")/.."
proj="e2e-$1"
ready() {
    docker logs "$proj-urfd-a-1" 2>&1 | grep -q "Listening on" &&
    docker logs "$proj-urfd-b-1" 2>&1 | grep -q "Listening on" &&
    docker logs "$proj-tcd-a-1" 2>&1 | grep -q "Connected to the reflector at" &&
    docker logs "$proj-tcd-b-1" 2>&1 | grep -q "Connected to the reflector at"
}
for i in $(seq 1 60); do
    ready && { sleep 3; exit 0; }
    sleep 1
done
echo "wait_ready: $1 not ready after 60 s, going on" >&2
exit 0
