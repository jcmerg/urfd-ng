#!/bin/bash
# Rebuild the images from this checkout and restart the containers, for what this
# machine has a configuration for in $URFD_DATA (default /opt/urfd):
#
#   urfd   config/urfd.ini
#   tcd    tcd/tcd.ini (tcd in Docker, see "tcd in Docker" in tcd/README.md); with a
#          DeviceSerial or without a codec plugin (a CodecPlugin line other than
#          tcd's own op25 and codec2) it uses AMBE sticks and the
#          container gets them (docker-compose.tcd-sticks.yml), with
#          DeviceSerial = none never
#   caddy  caddy/Caddyfile: HTTPS for the dashboard (docs/HTTPS.md), the official
#          caddy image, pulled instead of built
#
# So the same script serves a reflector, a reflector with tcd and a machine with
# only tcd. Unchanged sources come from the build cache.
#
# Usage:
#   docker/build.sh               # rebuild, restart what runs
#   docker/build.sh start         # rebuild and start
#   docker/build.sh [start] urfd  # only urfd (or only tcd or caddy), the others keep running
#
# APT_MIRROR=<url> docker/build.sh: the images' packages from another Ubuntu mirror
# (see the Dockerfiles), when Ubuntu's own is down or slow
set -e

START=false
ONLY=
for arg in "$@"; do
    case "$arg" in
        start) START=true ;;
        urfd|tcd|caddy) ONLY=$arg ;;
        *) echo "Usage: $0 [start] [urfd|tcd|caddy]"; exit 1 ;;
    esac
done

cd "$(dirname "${BASH_SOURCE[0]}")"

DATA="${URFD_DATA:-/opt/urfd}"
TCD_INI="$DATA/tcd/tcd.ini"
FILES=(-f docker-compose.yml)
SERVICES=()

[ -f "$DATA/config/urfd.ini" ] && SERVICES+=(urfd)
if [ -f "$TCD_INI" ]; then
    SERVICES+=(tcd)
    if grep -qE '^[[:space:]]*DeviceSerial[[:space:]]*=[[:space:]]*[Nn][Oo][Nn][Ee]([[:space:]#]|$)' "$TCD_INI"; then
        echo "=== tcd without AMBE sticks (DeviceSerial = none) ==="
    # a codec plugin of a shared object, not tcd's own op25 and codec2 (tcd 0.22.0)
    elif grep -qE '^[[:space:]]*DeviceSerial[[:space:]]*=' "$TCD_INI" || ! grep -E '^[[:space:]]*CodecPlugin[[:space:]]*=' "$TCD_INI" | grep -qviE '=[[:space:]]*(op25|codec2)[[:space:]]*(#.*)?$'; then
        echo "=== tcd with AMBE sticks: the container gets /dev (docker-compose.tcd-sticks.yml) ==="
        FILES+=(-f docker-compose.tcd-sticks.yml)
    fi
    # the dashboard's /tcd/ goes to the monitor port of this tcd.ini
    port=$(sed -n 's/^[[:space:]]*MonitorHttpPort[[:space:]]*=[[:space:]]*\([0-9][0-9]*\).*/\1/p' "$TCD_INI" | tail -1)
    export TCD_MONITOR_PORT="${TCD_MONITOR_PORT:-${port:-8080}}"
fi
[ -f "$DATA/caddy/Caddyfile" ] && SERVICES+=(caddy)
# the machine's time zone for the logs: the last line of its zone file is the rule as a
# POSIX string (CET-1CEST,M3.5.0,M10.5.0/3), which needs no zone files in the image
tz=$(tail -n 1 /etc/localtime 2>/dev/null | tr -d '\0' || true)
[[ "$tz" =~ ^[A-Za-z0-9\<\>,./:+-]+$ ]] || tz=
export URFD_TZ="${URFD_TZ:-$tz}"
[ ${#SERVICES[@]} -gt 0 ] || { echo "Neither $DATA/config/urfd.ini nor $TCD_INI exists, nothing to build"; exit 1; }
if [ -n "$ONLY" ]; then
    [[ " ${SERVICES[*]} " == *" $ONLY "* ]] || { echo "$ONLY has no configuration in $DATA, nothing to build"; exit 1; }
    SERVICES=("$ONLY")
fi

# caddy is the official image: pulled, not built
BUILD=()
for s in "${SERVICES[@]}"; do [ "$s" = caddy ] || BUILD+=("$s"); done
if [ ${#BUILD[@]} -gt 0 ]; then
    echo "=== Building ${BUILD[*]} ==="
    docker compose "${FILES[@]}" --profile tcd build "${BUILD[@]}"
fi
if [[ " ${SERVICES[*]} " == *" caddy "* ]]; then
    echo "=== Pulling caddy ==="
    docker compose --profile caddy pull caddy
fi

# the containers' names: caddy runs as urfd-caddy, next to a Caddy of the machine's own
NAMES=("${SERVICES[@]/#caddy/urfd-caddy}")
running=false
for s in "${NAMES[@]}"; do
    docker ps -q -f name="^$s\$" | grep -q . && running=true
done
if [ "$running" = true ] || [ "$START" = true ]; then
    echo "=== (Re)starting ${SERVICES[*]} ==="
    docker compose "${FILES[@]}" --profile tcd --profile caddy up -d --force-recreate "${SERVICES[@]}"
else
    echo "Not running. Run '$0 start' to start ${SERVICES[*]}."
fi

docker ps --filter "name=^($(IFS='|'; echo "${NAMES[*]}"))\$"
