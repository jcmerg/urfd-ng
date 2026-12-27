#!/bin/bash
# The runner has no Docker: a test asks for a SIGHUP of urfd-a with a file <n>.hup in <dir>
# (lib/reload.py), this script sends it and renames the file <n>.done. Runs until it is killed.
#   tools/hup_watch.sh <stack> <dir>
while :; do
    for f in "$2"/*.hup; do
        [ -e "$f" ] || continue
        docker exec "e2e-$1-urfd-a-1" pkill -HUP -x urfd
        mv -f "$f" "${f%.hup}.done"
    done
    sleep 0.2
done
