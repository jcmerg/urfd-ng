#!/bin/bash
# The runner has no Docker: a test asks for something with a file <n>.ask in <dir> (lib/reload.py),
# this script does it and leaves what it printed in <n>.done. Runs until it is killed. It knows
#   hup | term                             that signal to urfd-a's urfd (supervisord starts it again), term: until it has ended
#   stop|start|pause|unpause <container>   a container of the stack, without its e2e-<stack>-
#   logs <container>                       its log with the times (UTC)
#   tools/hup_watch.sh <stack> <dir>
while :; do
    for f in "$2"/*.ask; do
        [ -e "$f" ] || continue
        read -r what which < "$f"
        case "$what" in
            hup)  docker exec "e2e-$1-urfd-a-1" pkill -HUP -x urfd ;;
            term) docker exec "e2e-$1-urfd-a-1" sh -c 'p=$(pgrep -x urfd) && kill -TERM $p && while kill -0 $p; do sleep 0.1; done 2>/dev/null' ;;
            stop|start|pause|unpause) docker "$what" "e2e-$1-$which" ;;
            logs) docker logs -t "e2e-$1-$which" ;;
            *)    echo "hup_watch.sh: $what?" ;;
        esac > "${f%.ask}.out" 2>&1
        command rm -f "$f"
        mv -f "${f%.ask}.out" "${f%.ask}.done"
    done
    sleep 0.2
done
