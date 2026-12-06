#!/bin/bash
# Isolated e2e stacks side by side (one per developer/agent):
#   ./stack.sh up   <name> <octet>   e.g. ./stack.sh up dstar 31  -> net 172.30.31.0/24
#   ./stack.sh down <name>
#   ./stack.sh exec <name> <cmd...>  runs in that stack's runner (PYTHONPATH=/e2e/lib)
#   ./stack.sh logs <name> [service]
#   E2E_TAG=<tag> ./stack.sh up ...   images urfd-e2e:<tag> (see build.sh); E2E_ASAN=1 for the sanitizer images
#   E2E_VARIANT=<name> ./stack.sh up ...   patches the stack's config, see config-variants/README.md
# The default stack (docker compose up in this directory) uses 172.30.0.0/24 and ./config.
set -e
cd "$(dirname "$0")"
cmd=$1; name=$2
proj="e2e-$name"
FILES=(-f docker-compose.yml); [ -n "$E2E_ASAN" ] && FILES+=(-f docker-compose.asan.yml)
cfg="out/stacks/$name/config"
case "$cmd" in
up)
    octet=$3; [ -n "$octet" ] || { echo "octet missing"; exit 1; }
    net="172.30.$octet"; net6="fd00:30:$octet"
    rm -rf "$cfg"; mkdir -p "$cfg"
    cp -R config/. "$cfg/"
    find "$cfg" -type f \( -name '*.ini' -o -name '*.interlink' \) -exec sed -i '' "s/172\.30\.0\./$net./g; s/fd00:30:0::/$net6::/g" {} +
    if [ -n "$E2E_VARIANT" ]; then   # config-variants/<name>/<dir>__<file>, see its README
        for p in config-variants/$E2E_VARIANT/*__*; do
            f=$(basename "$p"); python3 -I tools/ini_patch.py "$cfg/${f%%__*}/${f#*__}" "$p"
        done
    fi
    echo "$net" > "out/stacks/$name/net"
    E2E_PROJECT=$proj E2E_NET=$net E2E_NET6=$net6 E2E_CONFIG=./$cfg docker compose -p $proj "${FILES[@]}" up -d --no-build
    ;;
restart)
    net=$(cat out/stacks/$name/net); net6="fd00:30:${net##*.}"
    E2E_PROJECT=$proj E2E_NET=$net E2E_NET6=$net6 E2E_CONFIG=./$cfg docker compose -p $proj "${FILES[@]}" restart ${3:-}
    # tcd shares the netns of its urfd: it has to follow a urfd restart
    case "${3:-}" in urfd-a) docker restart $proj-tcd-a-1;; urfd-b) docker restart $proj-tcd-b-1;; esac
    ;;
down)
    net=$(cat out/stacks/$name/net); net6="fd00:30:${net##*.}"
    E2E_PROJECT=$proj E2E_NET=$net E2E_NET6=$net6 E2E_CONFIG=./$cfg docker compose -p $proj "${FILES[@]}" down
    ;;
exec)
    shift 2
    docker exec -i -e PYTHONPATH=/e2e/lib -e E2E_QUICK=${E2E_QUICK:-} -e AMBE_DEVICES=${AMBE_DEVICES:-} -e AMBE_KIND=${AMBE_KIND:-} -w /e2e $proj-runner-1 "$@"
    ;;
logs)
    docker logs $proj-${3:-urfd-a}-1 2>&1
    ;;
*) echo "usage: $0 up|down|restart|exec|logs <name> ..."; exit 1;;
esac
