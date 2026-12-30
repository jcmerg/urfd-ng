#!/bin/bash
# The private group in a stack that is up (run_all.sh does this, with E2E_VARIANT=private):
# the phases of tests/test_private.py and test_private_links.py (@pytest.mark.phase, E2E_PHASE), each after its step
# here:
#   voice     private calls between the hotspots and M17 clients, urfd-a and tcd-a as
#             config-variants/private has them
#   samenet   urfd-a restarted with both connections in one Network
#   samemaster  urfd-a restarted with both connections to one master
#   notcd     tcd-a stopped
#   blocked   urfd-a restarted with [MMDVM] BlockProtocols = M17
#   off       urfd-a restarted with [Private] Enable = false, tcd-a with PrivateChannels = 1
#   standby   a second tcd with StandbyModules = A in urfd-a's network namespace (its monitor
#             on 8090), all with a Password
#   multiref  tcd-a for urfd-a and urfd-b (Reflector lines), PrivateChannels = ra/2
#   devices_off, devices_on, devices_noplugin
#             tcd-a with a pretend DV3003 (tools/ambe_stack.sh) and one codec plugin:
#             PrivateDevices = off, on, and off without that plugin
# tools/hup_watch.sh does what the tests ask of the host in PRIVATE_CTL (out/stacks/<stack>/private).
# PRIVATE_PART runs a part of the group (run_all.sh -p runs the four at once, each in a stack of its
# own); a test lands in one part by its file and name, nothing to list:
#   calls     phase voice of test_private.py, the tests without "message" in their name
#   messages  phase voice of test_private.py, the tests with "message" in their name
#   links     phases voice, samenet and samemaster of test_private_links.py
#   rest      all other phases
#   [PRIVATE_PART=<part>] tools/private_run.sh <stack> [<phase> ...]       1 when tests failed
cd "$(dirname "$0")/.."
name=$1; shift
case "${PRIVATE_PART:-}" in
    calls)    files=tests/test_private.py; sel="not message"; phases="voice" ;;
    messages) files=tests/test_private.py; sel="message"; phases="voice" ;;
    links)    files=tests/test_private_links.py; sel=""; phases="voice samenet samemaster" ;;
    rest)     files="tests/test_private.py tests/test_private_links.py"; sel=""
              phases="notcd blocked off standby multiref devices_off devices_on devices_noplugin" ;;
    "")       files="tests/test_private.py tests/test_private_links.py"; sel=""
              phases="voice samenet samemaster notcd blocked off standby multiref devices_off devices_on devices_noplugin" ;;
    *)        echo "private_run.sh: no part $PRIVATE_PART" >&2; exit 1 ;;
esac
[ $# -gt 0 ] || set -- $phases
proj="e2e-$name"; ctl="out/stacks/$name/private"; cfg="out/stacks/$name/config"
pw="e2eprivate"
rm -rf "$ctl"; mkdir -p "$ctl/standby"
command cp -f "$cfg/tcd-a/tcd.ini" "$ctl/tcd.ini.orig"
command cp -f "$cfg/urfd-a/urfd.ini" "$ctl/urfd.ini.orig"
tools/hup_watch.sh "$name" "$ctl" & watcher=$!

# killed or not: nothing paused, no container of this script left, the config as it was and
# the stack as it was up (a kept stack is good for a phase named later)
touched=""
cleanup() {
    kill "$watcher" 2>/dev/null; wait "$watcher" 2>/dev/null
    docker unpause "$proj-tcd-a-1" >/dev/null 2>&1
    docker rm -f "$proj-standby" >/dev/null 2>&1
    tools/ambe_stack.sh down "$name" >/dev/null 2>&1
    command cp -f "$ctl/tcd.ini.orig" "$cfg/tcd-a/tcd.ini"
    command cp -f "$ctl/urfd.ini.orig" "$cfg/urfd-a/urfd.ini"
    docker start "$proj-tcd-a-1" "$proj-tcd-b-1" >/dev/null 2>&1
    # urfd-a and tcd-a read their files again
    [ -z "$touched" ] || ./stack.sh restart "$name" urfd-a >/dev/null 2>&1
}
trap cleanup EXIT
trap 'exit 1' INT TERM

rc=0
# the logs of urfd-a and of the tcd containers that run, kept in out/logs
save_logs() {   # <phase>
    local c
    mkdir -p out/logs
    for c in "$proj-urfd-a-1" $(docker ps --format '{{.Names}}' | grep -E "^$proj-(tcd-|standby)"); do
        docker logs -t "$c" > "out/logs/$name-$1-${c#$proj-}.log" 2>&1
    done
}

phase() {   # <name>: the tests of a phase
    local t0=$SECONDS
    echo "--- private phase $1"
    ./stack.sh exec "$name" env E2E_PHASE="$1" PRIVATE_CTL="/e2e/$ctl" \
        pytest -q $files ${sel:+-k "$sel"} -p no:cacheprovider || { rc=1; save_logs "$1"; }
    echo "--- private phase $1: $((SECONDS - t0)) s"
}

# tcd-a's tcd.ini: the one of the stack with a change (stdin, tools/ini_patch.py syntax)
tcd_ini() {
    touched=1
    command cp -f "$ctl/tcd.ini.orig" "$cfg/tcd-a/tcd.ini"
    python3 -I tools/ini_patch.py "$cfg/tcd-a/tcd.ini" /dev/stdin
}

wait_tcd() {   # <since>: tcd-a has its modules
    local i
    for i in $(seq 1 40); do
        docker logs --since "$1" "$proj-tcd-a-1" 2>&1 | grep -q "Connected to the reflector at" && break
        sleep 1
    done
}

# urfd-a (and tcd-a) restarted with a change of its urfd.ini (stdin)
changed() {
    local since
    touched=1
    python3 -I tools/ini_patch.py "$cfg/urfd-a/urfd.ini" /dev/stdin
    since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    ./stack.sh restart "$name" urfd-a >/dev/null 2>&1
    wait_tcd "$since"
    sleep 3
}

# urfd-a with private calls and a [Transcoder] Password, restarted for it once
with_password() {
    grep -q "^Password = $pw" "$cfg/urfd-a/urfd.ini" ||
        changed <<< $'[MMDVM]\nBlockProtocols = -\n[Private]\nEnable = true\n[Transcoder]\nPassword = '"$pw"
}

devices() {   # <phase> <codec plugin or empty> <PrivateDevices>
    { echo "CodecPlugin = op25"; echo "CodecPlugin = codec2"
      # without one tcd takes only as many modules as the stick codes
      if [ -n "$2" ]; then echo "CodecPlugin = $2"; else echo "Modules = A"; fi
      echo "CodecM17 = -"; echo "PrivateDevices = $3"; echo "Password = $pw"; } | tcd_ini
    with_password
    tools/ambe_stack.sh up "$name"
    phase "$1"
}
# the first codec plugin of tcd-a: the balance test needs all plugin lanes kept, by one module
plugin=$(sed -nE 's/^[[:space:]]*CodecPlugin[[:space:]]*=[[:space:]]*([^[:space:]#]*\.so).*/\1/p' "$ctl/tcd.ini.orig" | head -1)

for ph in "$@"; do
    case "$ph" in
    voice) phase voice ;;
    samenet)
        changed <<< $'[MMDVMClient.NET2]\nNetwork = net1'
        phase samenet
        changed <<< $'[MMDVMClient.NET2]\nNetwork = net2' ;;
    samemaster)
        changed <<< $'[MMDVMClient.NET2]\nNetwork = net1\nMasterPort = 62041'
        phase samemaster
        changed <<< $'[MMDVMClient.NET2]\nNetwork = net2\nMasterPort = 62042' ;;
    notcd)
        docker stop "$proj-tcd-a-1" >/dev/null
        phase notcd
        docker start "$proj-tcd-a-1" >/dev/null ;;
    blocked)
        changed <<< $'[MMDVM]\nBlockProtocols = M17'
        phase blocked ;;
    off)
        tcd_ini <<< "PrivateChannels = 1"
        changed <<< $'[MMDVM]\nBlockProtocols = -\n[Private]\nEnable = false'
        phase off ;;
    standby)
        tcd_ini <<< "Password = $pw"
        # its own copy: tcd-a's with module A as its only (standby) module and other monitor ports
        command cp -f "$cfg/tcd-a/tcd.ini" "$ctl/standby/tcd.ini"
        python3 -I tools/ini_patch.py "$ctl/standby/tcd.ini" /dev/stdin \
            <<< $'Modules = -\nStandbyModules = A\nMonitorHttpPort = 8090\nMonitorStatsPort = 8091\nStatsLog = false'
        with_password
        docker rm -f "$proj-standby" >/dev/null 2>&1
        docker run -d --name "$proj-standby" --network "container:$proj-urfd-a-1" --cap-add SYS_NICE \
            -v "$(pwd)/$ctl/standby:/usr/local/etc/tcd" "urfd-e2e-tcd:${E2E_TAG:-latest}" >/dev/null
        phase standby
        docker rm -f "$proj-standby" >/dev/null ;;
    multiref)
        tcd_ini <<< "ServerAddress = -
Port = -
Modules = -
Reflector = ra 127.0.0.1 10100 $pw ABCEFHIVYZ
Reflector = rb $(cat "out/stacks/$name/net").20 10100 - A
PrivateChannels = ra/2"
        with_password
        docker stop "$proj-tcd-b-1" >/dev/null
        since=$(date -u +%Y-%m-%dT%H:%M:%SZ)
        docker restart "$proj-tcd-a-1" >/dev/null
        wait_tcd "$since"
        phase multiref
        docker start "$proj-tcd-b-1" >/dev/null ;;
    devices_off)      devices devices_off "$plugin" off ;;
    devices_on)       devices devices_on "$plugin" on ;;
    devices_noplugin) devices devices_noplugin "" off ;;
    *) echo "private_run.sh: no phase $ph" >&2; rc=1 ;;
    esac
done
exit $rc
