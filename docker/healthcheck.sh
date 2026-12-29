#!/bin/bash
# Docker health check of the urfd container. urfd must run and, with [WebSocket]
# on, send its state over the WebSocket: building that state takes the clients
# and users locks, so a hung reflector does not answer although the process lives.
# After FAILS failed checks in a row urfd is stopped (KILL when TERM does not end it
# in 5 s, a hung urfd does not get through its shutdown); supervisord starts it again.
INI=/usr/local/etc/urfd/urfd.ini
STATE=/run/urfd-health-fails
FAILS=3

# the value of <key> in [WebSocket], without a comment
ws() {
    awk -v k="$1" '
        /^[[:space:]]*\[/ { s = ($0 ~ /^[[:space:]]*\[WebSocket\]/); next }
        s { sub(/[#;].*/, ""); n = index($0, "="); if (!n) next
            key = substr($0, 1, n - 1); gsub(/[[:space:]]/, "", key)
            if (tolower(key) == tolower(k)) { v = substr($0, n + 1); gsub(/[[:space:]]/, "", v); print v; exit } }' "$INI"
}

check() {
    pgrep -x urfd > /dev/null || return 0      # not running: supervisord restarts it, nothing to judge
    case "$(ws Enable)" in ""|[tT1]*|[yY]|[yY][eE][sS]|[oO][nN]) ;; *) return 0;; esac   # as urfd reads it, on by default
    local port host
    port=$(ws Port); port=${port:-10102}
    host=$(ws BindingAddress); case "$host" in ""|0.0.0.0) host=127.0.0.1;; ::) host=::1;; esac
    exec 3<>"/dev/tcp/$host/$port" || return 1
    printf 'GET / HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dXJmZC1oZWFsdGgtY2hlY2s=\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Protocol: urfd\r\n\r\n' >&3
    # read until the snapshot arrives (no newline in the stream: grep would wait for one)
    local buf="" chunk end=$((SECONDS + 5)) rc=1
    while [ $SECONDS -lt $end ]; do
        IFS= read -r -t 1 -N 4096 chunk <&3 2>/dev/null; local r=$?
        buf="${buf: -64}$chunk"
        case "$buf" in *state_snapshot*) rc=0; break;; esac
        [ $r -ne 0 ] && [ -z "$chunk" ] && [ $r -le 128 ] && break   # closed
    done
    exec 3>&-
    return $rc
}

if check; then
    rm -f "$STATE"
    exit 0
fi
n=$(( $(cat "$STATE" 2>/dev/null || echo 0) + 1 ))
if [ "$n" -ge "$FAILS" ]; then
    rm -f "$STATE"
    echo "healthcheck: urfd did not answer on its WebSocket $n times in a row, restarting it" > /proc/1/fd/2
    pkill -TERM -x urfd
    for _ in 1 2 3 4 5; do pgrep -x urfd > /dev/null || break; sleep 1; done
    pkill -KILL -x urfd
else
    echo "$n" > "$STATE"
fi
exit 1
