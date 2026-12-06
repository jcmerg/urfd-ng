#!/bin/bash
# The test groups a change of urfd-ng touches, from the files changed against <base>:
#   tools/affected_groups.sh [<base>] [<urfd-ng dir>]     (default main, the checkout this suite lives in)
#   ./run_all.sh -p -q $(tools/affected_groups.sh main)
# The reflector's core (streams, packets, configuration, routing) touches every
# group, a protocol its group; in tcd the device code the
# device groups, the software vocoders (codec plugins, OP25, Codec2) dmr and
# p25m17usrp, the monitor page ambe (it switches vocoders there), the build one
# group that builds and starts it, the rest of tcd every transcoding group and
# multiref (one tcd for two reflectors), the transcoder link multiref too; docs
# and templates none. Before a release all groups run anyway.
cd "$(dirname "$0")/.."
base=${1:-main}
src=${2:-${URFD_NG:-$(git rev-parse --show-toplevel)}}
all="dstar dmr ysfnxdn ysfvw p25m17usrp svx lost ambe ambemany obp ipv6"
out=""
add() { for g in "$@"; do case " $out " in *" $g "*) ;; *) out="$out $g";; esac; done; }
files=$(git -C "$src" diff --name-only "$base"...HEAD; git -C "$src" diff --name-only)
for f in $files; do
    case "$f" in
        *.md|docs/*|config/*|*/config/*|dashboard/*) ;;
        reflector/DStar*|reflector/DCS*|reflector/DExtra*|reflector/DPlus*|reflector/G3*) add dstar ;;
        reflector/OpenBridge*) add obp ;;
        reflector/MMDVMClient*) add dmr obp ;;
        reflector/Configure*) add $all ;;
        reflector/DMR*|reflector/MMDVM*|reflector/BrandMeister*|reflector/BPTC*|reflector/Golay*) add dmr ;;
        reflector/YSFVW*) add ysfvw ;;
        reflector/YSF*|reflector/NXDN*) add ysfnxdn ysfvw ;;
        reflector/P25*|reflector/M17*|reflector/USRP*) add p25m17usrp ;;
        reflector/Svx*|reflector/SVX*) add svx ;;
        reflector/TCSocket*|reflector/TCPacketDef*|reflector/ModuleIndex*) add $all multiref ;;
        reflector/*) add $all ;;
        tcd/DVSIDevice*|tcd/DV300*) add ambe ambemany lost dstar dmr multiref ;;
        tcd/CodecPlugin*) add dmr p25m17usrp ;;
        tcd/BuiltinCodecs*|tcd/codec2/*|tcd/imbe/*) add p25m17usrp ;;
        tcd/monitor.html|tcd/embed_html.sh|tcd/MonitorServer*) add ambe ;;
        tcd/Makefile|tcd/tcd.mk|tcd/Version.h|tcd/tools/*) add p25m17usrp ;;
        tcd/*) add dstar dmr ysfnxdn p25m17usrp lost ambe ambemany multiref ;;
        *) add $all ;;
    esac
done
echo $out
