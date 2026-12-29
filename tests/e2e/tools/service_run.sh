#!/bin/bash
# The service group in a stack that is up (run_all.sh does this, with E2E_VARIANT=service):
# tests/test_service.py and tests/test_together.py in the runner, with tools/hup_watch.sh for the
# reloads the tests ask for in SERVICE_CTL (out/stacks/<stack>/service), and tools/tcp_relay.py in urfd-a's network
# namespace: a program at urfd-a's port 10112 comes to urfd from loopback, as behind a TLS proxy.
#   tools/service_run.sh <stack> [<pytest option> ...]       1 when tests failed
cd "$(dirname "$0")/.."
name=$1; shift
ctl="out/stacks/$name/service"
rm -rf "$ctl"; mkdir -p "$ctl"
docker run -d --rm --name "e2e-$name-relay" --network "container:e2e-$name-urfd-a-1" -v "$PWD/tools:/tools:ro" \
    "urfd-e2e-runner:${E2E_TAG:-latest}" python3 /tools/tcp_relay.py 10112 127.0.0.1 10102 >/dev/null || exit 1
tools/hup_watch.sh "$name" "$ctl" & watcher=$!
rc=0
./stack.sh exec "$name" env SERVICE_CTL="/e2e/$ctl" pytest -q tests/test_service.py tests/test_together.py -p no:cacheprovider "$@" || rc=1
kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null
docker rm -f "e2e-$name-relay" >/dev/null
exit $rc
