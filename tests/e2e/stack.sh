#!/bin/bash
# Isolated e2e stacks side by side (one per developer/agent):
#   ./stack.sh up   <name> <octet>   e.g. ./stack.sh up dstar 31  -> net 172.30.31.0/24
#   ./stack.sh down <name>
#   ./stack.sh exec <name> <cmd...>  runs in that stack's runner (PYTHONPATH=/e2e/lib)
#   ./stack.sh logs <name> [service]
#   E2E_TAG=<tag> ./stack.sh up ...   images urfd-e2e:<tag> (see build.sh); E2E_ASAN=1 for the sanitizer images
#   E2E_VARIANT=<name> ./stack.sh up ...   patches the stack's config, see config-variants/README.md
#   ./stack.sh --dry-run up <name> <octet>  writes the config and the compose override, prints the
#                                           overlays applied, starts nothing
# The default stack (docker compose up in this directory) uses 172.30.0.0/24 and ./config.
#
# Plugins (lib/discover.sh): the stack's config is the core config, then the base overlays of the
# plugins (tests/e2e/overlay/base/<container>/<file>, ini fragments for tools/ini_patch.py): first the
# codec plugins of E2E_CODECS, tcd-a in their order and tcd-b in reverse order (the +Key appends in
# that order, the other lines in the opposite one: the leading plugin's Codec* lines win), then the
# other plugins alphabetical; last the E2E_OVERLAY of the group (E2E_GROUP, default the stack's name).
# A codec plugin's own group puts that plugin first in E2E_CODECS (lib/discover.sh e2e_lead_codec).
# out/stacks/<name>/compose.override.yml mounts each plugin's tests/e2e at /e2e/plugins/<dir> in
# the runner and puts their clients/ on PYTHONPATH.
# With a codec plugin (E2E_CODECS) the runner gets E2E_AMBE=1, VOCODER_PLUGIN (the first one's .so)
# and E2E_CODEC_FLOORS (its tests/e2e/floors.py, lib/floors.py); without one E2E_AMBE is empty
# and the tests marked needs_ambe are skipped (lib/e2e_pytest.py).
set -e
cd "$(dirname "$0")"
. lib/discover.sh
dry=""; [ "$1" = --dry-run ] && { dry=1; shift; }
cmd=$1; name=$2
proj="e2e-$name"
ovr="out/stacks/$name/compose.override.yml"
FILES=(-f docker-compose.yml); [ -n "$E2E_ASAN" ] && FILES+=(-f docker-compose.asan.yml)
[ "$cmd" != up ] && [ -f "$ovr" ] && FILES+=(-f "$ovr")
cfg="out/stacks/$name/config"
# one overlay dir: each <container>/<file> fragment (tcd-a only, tcd-b only or the other containers)
# (+: only its +Key appends, =: only the rest, for the codec plugins' tcd-a and tcd-b)
overlay() {   # <plugin> <dir> all|tcd-a|tcd-b|rest [+|=]
    local f rel frag
    [ -d "$2" ] || return 0
    for f in $(cd "$2" && find . -type f ! -name '.*' | sed 's|^\./||' | sort); do
        case "$3:$f" in all:*|tcd-a:tcd-a/*|tcd-b:tcd-b/*) ;; rest:tcd-a/*|rest:tcd-b/*) continue;; rest:*) ;; *) continue;; esac
        rel=${2#"$(e2e_plugin DIR "$1")/"}
        frag="$2/$f"
        if [ -n "$4" ]; then
            frag="$cfg/.fragment"
            case "$4" in
                +) grep -E '^[[:space:]]*[[+]' "$2/$f" > "$frag" || true ;;
                =) grep -vE '^[[:space:]]*\+' "$2/$f" > "$frag" || true ;;
            esac
            # nothing of this part in the fragment
            grep -vE '^[[:space:]]*#' "$frag" | grep -q = || { command rm -f "$frag"; continue; }
        fi
        echo "overlay $1/$rel/$f${4:+ ($4)}"
        mkdir -p "$(dirname "$cfg/$f")"
        [ -f "$cfg/$f" ] || : > "$cfg/$f"   # a new file: the fragment applied to an empty one
        python3 -I tools/ini_patch.py "$cfg/$f" "$frag"
        [ -z "$4" ] || command rm -f "$frag"
    done
}
# a codec plugin's .so in the images: the first CodecPlugin path of its tcd-a overlay,
# else /usr/local/lib/tcd/<dir, - as _>_codec.so
codec_so() {   # <plugin>
    local so
    so=$(sed -nE 's|^[[:space:]]*\+?CodecPlugin[[:space:]]*=[[:space:]]*(/[^[:space:]#]+).*|\1|p' \
        "$(e2e_plugin DIR "$1")/overlay/base/tcd-a/tcd.ini" 2>/dev/null | head -1)
    echo "${so:-/usr/local/lib/tcd/$(printf '%s' "$1" | tr - _)_codec.so}"
}
case "$cmd" in
up)
    octet=$3; [ -n "$octet" ] || { echo "octet missing"; exit 1; }
    net="172.30.$octet"; net6="fd00:30:$octet"
    e2e_discover
    g=${E2E_GROUP:-$name}
    # a codec plugin's own group: that plugin leads tcd-a and is the runner's vocoder
    e2e_lead_codec "$g"
    rm -rf "$cfg"; mkdir -p "$cfg"
    cp -R config/. "$cfg/"
    if [ -n "$E2E_VARIANT" ]; then   # config-variants/<name>/<dir>__<file>, see its README
        for p in config-variants/$E2E_VARIANT/*__*; do
            f=$(basename "$p"); python3 -I tools/ini_patch.py "$cfg/${f%%__*}/${f#*__}" "$p"
        done
    fi
    # tcd-a: the codec plugins' +CodecPlugin appends in E2E_CODECS order, their other lines
    # (Codec* replacements) in reverse order, so the first plugin's land last and win;
    # tcd-b the other way round, the last plugin leads there
    n=${#E2E_CODECS[@]}
    for c in ${E2E_CODECS[@]+"${E2E_CODECS[@]}"}; do overlay "$c" "$(e2e_plugin DIR "$c")/overlay/base" tcd-a +; done
    for ((i = n - 1; i >= 0; i--)); do c=${E2E_CODECS[$i]}; overlay "$c" "$(e2e_plugin DIR "$c")/overlay/base" tcd-a =; done
    for ((i = n - 1; i >= 0; i--)); do c=${E2E_CODECS[$i]}; overlay "$c" "$(e2e_plugin DIR "$c")/overlay/base" tcd-b +; done
    for c in ${E2E_CODECS[@]+"${E2E_CODECS[@]}"}; do overlay "$c" "$(e2e_plugin DIR "$c")/overlay/base" tcd-b =; done
    for c in ${E2E_CODECS[@]+"${E2E_CODECS[@]}"}; do overlay "$c" "$(e2e_plugin DIR "$c")/overlay/base" rest; done
    for p in ${E2E_PLUGINS[@]+"${E2E_PLUGINS[@]}"}; do
        e2e_is_codec "$p" && continue
        # a codec plugin left out of E2E_CODEC stays out of tcd
        [ "$(e2e_plugin CODEC_AMBE "$p")" = 1 ] && continue
        overlay "$p" "$(e2e_plugin DIR "$p")/overlay/base" all
    done
    if e2e_is_plugin_group "$g" && [ -n "$(e2e_group OVERLAY "$g")" ] && [ -z "$(e2e_group_skip "$g")" ]; then
        overlay "$(e2e_group PLUGIN "$g")" "$(e2e_group DIR "$g")/$(e2e_group OVERLAY "$g")" all
    fi
    # (sed -i.bak and rm: the form BSD and GNU sed both take)
    find "$cfg" -type f \( -name '*.ini' -o -name '*.interlink' \) | while read -r f; do
        sed -i.bak "s/172\.30\.0\./$net./g; s/fd00:30:0::/$net6::/g" "$f" && rm -f "$f.bak"
    done
    # the plugins' tests in the runner
    pp=/e2e/lib; mc=""
    {
        echo "services:"
        echo "  runner:"
        [ ${#E2E_PLUGINS[@]} -gt 0 ] && echo "    volumes:" || echo "    volumes: []"
        for p in ${E2E_PLUGINS[@]+"${E2E_PLUGINS[@]}"}; do
            echo "      - $(e2e_plugin DIR "$p"):/e2e/plugins/$p:ro"
            if [ -d "$(e2e_plugin DIR "$p")/clients" ]; then pp="$pp:/e2e/plugins/$p/clients"; fi
            # the plugins' matrix clients "module:Class@dir" (lib/plugins.py)
            if [ -n "$(e2e_plugin MATRIX_CLIENT "$p")" ]; then mc="$mc $(e2e_plugin MATRIX_CLIENT "$p")@$p"; fi
        done
        echo "    environment:"
        echo "      - PYTHONPATH=$pp"
        echo "      - E2E_MATRIX_CLIENTS=${mc# }"
        # the codec plugins in use, by name (a test that must not find them in urfd's output)
        echo "      - E2E_CODECS=${E2E_CODECS[*]+${E2E_CODECS[*]}}"
        # the first codec plugin: AMBE for the tests (lib/e2e_pytest.py needs_ambe), the
        # runner's vocoder (its .so from the tcd image) and its floors (lib/floors.py)
        if [ $n -gt 0 ]; then
            c=${E2E_CODECS[0]}
            echo "      - E2E_AMBE=1"
            echo "      - VOCODER_PLUGIN=$(codec_so "$c")"
            echo "      - E2E_CODEC_FLOORS=/e2e/plugins/$c/floors.py"
        else
            echo "      - E2E_AMBE="
            echo "      - VOCODER_PLUGIN="
            echo "      - E2E_CODEC_FLOORS="
        fi
    } > "$ovr"
    echo "$pp" > "out/stacks/$name/pythonpath"
    echo "$net" > "out/stacks/$name/net"
    if [ -n "$dry" ]; then echo "dry-run: $name not started"; exit 0; fi
    E2E_PROJECT=$proj E2E_NET=$net E2E_NET6=$net6 E2E_CONFIG=./$cfg docker compose -p $proj "${FILES[@]}" -f "$ovr" up -d --no-build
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
    pp=$(cat "out/stacks/$name/pythonpath" 2>/dev/null || echo /e2e/lib)
    docker exec -i -e PYTHONPATH=$pp -e E2E_QUICK=${E2E_QUICK:-} -e AMBE_DEVICES=${AMBE_DEVICES:-} -e AMBE_KIND=${AMBE_KIND:-} -w /e2e $proj-runner-1 "$@"
    ;;
logs)
    docker logs $proj-${3:-urfd-a}-1 2>&1
    ;;
*) echo "usage: $0 up|down|restart|exec|logs <name> ..."; exit 1;;
esac
