#!/bin/bash
# The real OpenBridge peers of the obp group (tests/test_openbridge.py), each built from a
# pinned upstream commit and run in a stack's network next to urfd-a:
#   tools/obp_peers.sh build [<tag>]   images obp-hblink3, obp-hblink4, obp-freedmr (default tag latest)
#   tools/obp_peers.sh up <stack>      after ./stack.sh up <stack> <octet>: the peers and a relay
#   tools/obp_peers.sh restart <stack> <peer>   a fresh start of one (FreeDMR resets a master's
#                                      static TGs when its last hotspot logs out)
#   tools/obp_peers.sh down <stack>    before ./stack.sh down <stack>
# The sources: a clone in out/obp-src/<name> (git ignored), made from OBP_SRC/<dir> when set
# (any clone holding the commit), else from upstream; the image gets that commit's tree only.
#
# In the stack (172.30.<octet>.x), all OpenBridges target urfd-a .10:62035 from port 62035:
#   .31 hblink3       HBlink3, OBP NETWORK_ID 31001, masters 54000 (A, TS1 9001) and 54001 (B, TS2 9002)
#   .32 hblink4       HBlink4, network_id 31002, preserve_source_peer, one master 54000 (A TS1 9001, B TS2 9002)
#   .33 freedmr       FreeDMR, SERVER_ID 2622, PROTO_VER 5 + ENHANCED_OBP, masters 54000 (A) and 54001 (B)
#   .34 freedmr1      the same with PROTO_VER 1 and without ENHANCED_OBP (plain HMAC-SHA1 DMRD)
#   .35 hblink3-long  HBlink3 with a 25 character OBP passphrase (it uses the first 20)
#   .36 freedmr4      FreeDMR with PROTO_VER 4 (85 byte DMRE, no source repeater; it upgrades on urfd's BCVE 5)
#   .101 relay        tools/udp_relay.py: runner -> relay:6000 -> urfd-a:62035 from another address
# Their logs go to out/stacks/<stack>/obp/logs/<container>.log while they run.
set -e
cd "$(dirname "$0")/.."
cmd=$1; name=$2
PEERS="hblink3|https://github.com/HBlink-org/hblink3.git|1db27305c29024a47f6c2243cb44c5df47198c13|HBlink-org_hblink3
hblink4|https://github.com/n0mjs710/HBlink4.git|72cf6423f54ce8e8ee78418a8ab2d057fd934f9c|n0mjs710_HBlink4
freedmr|https://gitlab.hacknix.net/hacknix/FreeDMR.git|13abcb5b8da2264b06c359d38f9bfb66a1db0392|FreeDMR"
LONG_PASS="obp-secret-0123456789-xyz"
# sed in place on one file (-i.bak and rm: the form BSD and GNU sed both take)
sedi() { sed -i.bak "$1" "$2" && rm -f "$2.bak"; }

case "$cmd" in
build)
    tag=${2:-latest}
    echo "$PEERS" | while IFS='|' read -r peer url sha local; do
        src="out/obp-src/$peer"
        if [ ! -d "$src/.git" ]; then
            mkdir -p out/obp-src
            if [ -n "$OBP_SRC" ] && [ -d "$OBP_SRC/$local/.git" ]; then git clone -q "$OBP_SRC/$local" "$src"
            else git clone -q "$url" "$src"; fi
        fi
        git -C "$src" cat-file -e "$sha^{commit}" 2>/dev/null || git -C "$src" fetch -q origin
        stage=$(mktemp -d "${TMPDIR:-/tmp}/obp-$peer.XXXXXX")
        git -C "$src" archive "$sha" | tar -x -C "$stage"
        docker build -q -t "obp-$peer:$tag" --build-arg PEER=$peer -f docker/Dockerfile.obp-peer "$stage"
        rm -rf "$stage"
    done
    ;;
up)
    net=$(cat "out/stacks/$name/net"); proj="e2e-$name"; dir="out/stacks/$name/obp"
    tag=${E2E_TAG:-latest}
    rm -rf "$dir"; mkdir -p "$dir/logs"
    cp -R config/obp/. "$dir/"
    cp -R "$dir/hblink3" "$dir/hblink3-long"
    sedi "s/^PASSPHRASE: obp-secret$/PASSPHRASE: $LONG_PASS/" "$dir/hblink3-long/hblink.cfg"
    cp -R "$dir/freedmr" "$dir/freedmr1"
    sedi 's/^PROTO_VER: 5$/PROTO_VER: 1/; s/^ENHANCED_OBP: True$/ENHANCED_OBP: False/' "$dir/freedmr1/freedmr.cfg"
    cp -R "$dir/freedmr" "$dir/freedmr4"
    sedi 's/^PROTO_VER: 5$/PROTO_VER: 4/' "$dir/freedmr4/freedmr.cfg"
    find "$dir" -type f \( -name '*.cfg' -o -name '*.json' \) | while read -r f; do sedi "s/172\.30\.0\./$net./g" "$f"; done
    run() {   # <container suffix> <octet> <image> <cfg dir> [cmd...]
        local n=$1 c="$proj-obp-$1" ip="$net.$2" img=$3 cfg=$4; shift 4
        docker rm -f "$c" >/dev/null 2>&1 || true
        docker run -d --name "$c" --network "${proj}_e2e" --ip "$ip" -v "$(pwd)/$cfg:/cfg" "$img" "$@" >/dev/null
        : > "$dir/logs/$n.log"
        (tools/follow_log.sh "$dir/logs/$n.log" "$c" &)
    }
    run hblink3 31 "obp-hblink3:$tag" "$dir/hblink3"
    run hblink4 32 "obp-hblink4:$tag" "$dir/hblink4"
    run freedmr 33 "obp-freedmr:$tag" "$dir/freedmr"
    run freedmr1 34 "obp-freedmr:$tag" "$dir/freedmr1"
    run hblink3-long 35 "obp-hblink3:$tag" "$dir/hblink3-long"
    run freedmr4 36 "obp-freedmr:$tag" "$dir/freedmr4"
    run relay 101 "obp-hblink3:$tag" tools python3 -u /cfg/udp_relay.py 6000 "$net.10" 62035 62035
    sleep 3
    for c in hblink3 hblink4 freedmr freedmr1 freedmr4 hblink3-long relay; do
        st=$(docker inspect -f '{{.State.Status}}' "$proj-obp-$c")
        [ "$st" = running ] || { echo "obp_peers: $c is $st:"; tail -20 "$dir/logs/$c.log"; }
    done
    ;;
restart)
    proj="e2e-$name"; c="$proj-obp-$3"
    docker restart "$c" >/dev/null
    (tools/follow_log.sh "out/stacks/$name/obp/logs/$3.log" --since 1s "$c" &)
    sleep 3
    ;;
down)
    proj="e2e-$name"
    for c in hblink3 hblink4 freedmr freedmr1 freedmr4 hblink3-long relay; do
        docker rm -f "$proj-obp-$c" >/dev/null 2>&1 || true
    done
    ;;
*) echo "usage: $0 build [<tag>] | up <stack> | down <stack>"; exit 1 ;;
esac
