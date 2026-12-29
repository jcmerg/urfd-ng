#!/bin/bash
# The test groups a change of urfd-ng touches, from the files changed against <base>:
#   tools/affected_groups.sh [<base>] [<urfd-ng dir>]     (default main, the checkout this suite lives in)
#   ./run_all.sh -p -q $(tools/affected_groups.sh main)
# The reflector's core (streams, packets, configuration, routing) touches every
# group, a protocol its group; in tcd the device code the
# device groups, the software vocoders (codec plugins, OP25, Codec2) dmr,
# p25m17usrp and tcdcodecs, the monitor page ambe (it switches vocoders there), the build one
# group that builds and starts it, the rest of tcd every transcoding group and
# multiref (one tcd for two reflectors), the transcoder link multiref too; docs
# and templates none. A plugin's groups (lib/discover.sh) follow its E2E_AFFECTS globs and
# its own directory. Before a release all groups run anyway.
cd "$(dirname "$0")/.."
base=${1:-main}
src=$(cd "${2:-${URFD_NG:-$(pwd)/../..}}" && pwd)
. lib/discover.sh
URFD_NG=$src e2e_discover
set -f   # the paths and globs below are patterns, not files here
all="dstar dmr ysfnxdn ysfvw p25m17usrp svx lost ambe ambemany obp ipv6 modaccess access service aprs private"
out=""
add() { for g in "$@"; do case " $out " in *" $g "*) ;; *) out="$out $g";; esac; done; }
files=$(git -C "$src" diff --name-only "$base"...HEAD; git -C "$src" diff --name-only)
for f in $files; do
    for p in ${E2E_PLUGINS[@]+"${E2E_PLUGINS[@]}"}; do
        own=$(cd "$(e2e_plugin DIR "$p")/../.." && pwd); own=${own#"$src/"}
        for glob in "$own/*" $(e2e_plugin AFFECTS "$p"); do
            case "$f" in $glob) for g in ${E2E_PLUGIN_GROUPS[@]+"${E2E_PLUGIN_GROUPS[@]}"}; do
                [ "$(e2e_group PLUGIN "$g")" = "$p" ] && add "$g"; done ;; esac
        done
    done
    case "$f" in
        docs/examples/gate*) add access ;;
        docs/examples/urfd_service.py) add access service ;;
        docs/examples/*) add service ;;
        *.md|docs/*|config/*|*/config/*|dashboard/*) ;;
        reflector/DStar*|reflector/DCS*|reflector/DExtra*|reflector/DPlus*|reflector/G3*) add dstar ;;
        reflector/OpenBridge*) add obp ;;
        reflector/MMDVMClient*) add dmr obp ;;
        reflector/Configure*) add $all ;;
        reflector/DMR*|reflector/MMDVM*|reflector/BrandMeister*|reflector/BPTC*|reflector/Golay*) add dmr private ;;
        reflector/Access*) add access ;;
        reflector/Service*) add access service ;;
        reflector/Credential*) add access dmr svx ;;
        reflector/Private*|reflector/StationTable*) add private ;;
        reflector/YSFVW*) add ysfvw ;;
        reflector/YSF*|reflector/NXDN*) add ysfnxdn ysfvw ;;
        reflector/M17*) add p25m17usrp private ;;
        reflector/SlotOwner*) add dmr p25m17usrp private ;;
        reflector/P25*|reflector/USRP*) add p25m17usrp ;;
        reflector/Svx*|reflector/SVX*) add svx ;;
        reflector/TCSocket*|reflector/TCPacketDef*|reflector/ModuleIndex*) add $all multiref ;;
        reflector/*) add $all ;;
        tcd/DVSIDevice*|tcd/DV300*) add ambe ambemany lost dstar dmr multiref ;;
        tcd/CodecPlugin*) add dmr p25m17usrp tcdcodecs ;;
        tcd/BuiltinCodecs*|tcd/codec2/*|tcd/imbe/*) add p25m17usrp tcdcodecs ;;
        tcd/monitor.html|tcd/embed_html.sh|tcd/MonitorServer*) add ambe ;;
        tcd/Makefile|tcd/tcd.mk|tcd/Version.h|tcd/tools/*) add p25m17usrp ;;
        tcd/*) add dstar dmr ysfnxdn p25m17usrp lost ambe ambemany multiref private ;;
        *) add $all ;;
    esac
done
echo $out
