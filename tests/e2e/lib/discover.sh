# Plugin discovery for the e2e suite, sourced by run_all.sh, stack.sh, build.sh and
# tools/affected_groups.sh (bash 3.2 on macOS: no associative arrays, the per-group and
# per-plugin values are variables named after them, read with e2e_group / e2e_plugin).
#
# A plugin takes part when it has tests/e2e/e2e.conf: every plugins/<dir>/ and
# tcd/plugins/<dir>/ of the urfd-ng checkout (URFD_NG, default the one this suite lives in),
# or the colon-separated plugin directories (globs) in E2E_PLUGIN_DIRS (for selftest/run.sh).
# The format of e2e.conf is in README.md.
#
# e2e_discover fills
#   E2E_PLUGINS          the plugins' directory names, alphabetical
#   E2E_PLUGIN_GROUPS    their groups (E2E_ALL_GROUPS: the core groups and these)
#   E2E_CODECS           the codec plugins in use: E2E_CODEC="<dir> ..." in that order, else
#                        every plugin with E2E_CODEC_AMBE=1, alphabetical (e2e_lead_codec puts a
#                        codec plugin first for its own groups)
#   e2e_group DIR|FILES|OVERLAY|RUN|WATCH|IMAGE <group>     a plugin group's value (DIR: its tests/e2e)
#   e2e_plugin DIR|AFFECTS|CODEC_AMBE|MATRIX_CLIENT <dir>   a plugin's value
# and exits 1 on an e2e.conf that does not source and on a group name taken twice.

# every group of the core suite (run_all.sh), for the name clash check
E2E_CORE_GROUPS=(dstar dmr ysfnxdn ysfvw p25m17usrp svx lost ambe ambemany ambe3000 report obp dcszero svxpause
                 standby multiref tcdcodecs modaccess access service aprs private ipv6 matrix matrix6 links links6 ipv4only
                 asan)
E2E_SUITE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

# a group or plugin name as part of a variable name
e2e_var() { printf '%s' "$1" | tr -c 'A-Za-z0-9_' '_'; }
e2e_group()  { local n="E2E_G_$1__$(e2e_var "$2")"; printf '%s' "${!n}"; }
e2e_plugin() { local n="E2E_P_$1__$(e2e_var "$2")"; printf '%s' "${!n}"; }
e2e_is_plugin_group() { [ -n "$(e2e_group DIR "$1")" ]; }

e2e_discover() {
    local root dirs d e2e name g v out k val i
    root=$(cd "${URFD_NG:-$E2E_SUITE/../..}" && pwd)
    dirs=${E2E_PLUGIN_DIRS:-$root/plugins/*:$root/tcd/plugins/*}
    E2E_PLUGINS=(); E2E_PLUGIN_GROUPS=(); E2E_CODECS=()
    # the plugin directories with an e2e.conf, sorted by their name
    local found
    found=$(IFS=:; for d in $dirs; do [ -f "$d/tests/e2e/e2e.conf" ] && echo "$(basename "$d") $d"; done | sort)
    while read -r name d; do
        [ -n "$name" ] || continue
        e2e=$(cd "$d/tests/e2e" && pwd)
        if [ -n "$(e2e_plugin DIR "$name")" ]; then
            echo "e2e: two plugins named $name: $(e2e_plugin DIR "$name") and $e2e" >&2; exit 1
        fi
        # sourced in a shell of its own; prints "<key>\t<value>" per line
        # (env -i: nothing of the caller's environment, e.g. run_all.sh's E2E_GROUPS, leaks in)
        out=$(env -i PATH="$PATH" HOME="$HOME" bash -c 'set -e; cd "$1"; . ./e2e.conf
            v() { local n="$1"; printf "%s\t%s\n" "$2" "${!n}"; }
            v E2E_AFFECTS AFFECTS; v E2E_CODEC_AMBE CODEC_AMBE; v E2E_MATRIX_CLIENT MATRIX_CLIENT
            for g in $E2E_GROUPS; do
                s=$(printf "%s" "$g" | tr -c "A-Za-z0-9_" "_")
                printf "GROUP\t%s\n" "$g"
                for f in FILES OVERLAY RUN WATCH IMAGE; do v "E2E_${f}_$s" "$f"; done
            done' _ "$e2e") || { echo "e2e: $e2e/e2e.conf does not source" >&2; exit 1; }
        E2E_PLUGINS+=("$name")
        eval "E2E_P_DIR__$(e2e_var "$name")=\$e2e"
        g=""
        while IFS=$'\t' read -r k val; do
            case "$k" in
                AFFECTS|CODEC_AMBE|MATRIX_CLIENT) eval "E2E_P_${k}__$(e2e_var "$name")=\$val" ;;
                GROUP)
                    g=$val
                    for v in "${E2E_CORE_GROUPS[@]}"; do
                        [ "$v" = "$g" ] && { echo "e2e: group $g of $e2e is a core group (core and $e2e)" >&2; exit 1; }
                    done
                    if e2e_is_plugin_group "$g"; then
                        echo "e2e: group $g in $(e2e_group DIR "$g") and in $e2e" >&2; exit 1
                    fi
                    E2E_PLUGIN_GROUPS+=("$g")
                    eval "E2E_G_DIR__$(e2e_var "$g")=\$e2e; E2E_G_PLUGIN__$(e2e_var "$g")=\$name" ;;
                *) eval "E2E_G_${k}__$(e2e_var "$g")=\$val" ;;
            esac
        done <<< "$out"
    done <<< "$found"
    if [ -n "$E2E_CODEC" ]; then
        for name in $E2E_CODEC; do
            [ -n "$(e2e_plugin DIR "$name")" ] || { echo "e2e: E2E_CODEC: no plugin $name with tests/e2e/e2e.conf" >&2; exit 1; }
            E2E_CODECS+=("$name")
        done
    else
        for name in ${E2E_PLUGINS[@]+"${E2E_PLUGINS[@]}"}; do
            [ "$(e2e_plugin CODEC_AMBE "$name")" = 1 ] && E2E_CODECS+=("$name")
        done
    fi
    E2E_ALL_GROUPS=("${E2E_CORE_GROUPS[@]}" ${E2E_PLUGIN_GROUPS[@]+"${E2E_PLUGIN_GROUPS[@]}"})
    return 0
}

# whether a plugin is one of E2E_CODECS
e2e_is_codec() {
    local c; for c in ${E2E_CODECS[@]+"${E2E_CODECS[@]}"}; do [ "$c" = "$1" ] && return 0; done
    return 1
}

# a codec plugin's own group runs with that plugin leading: moves it to the front of
# E2E_CODECS (tcd-a's leading plugin and the runner's VOCODER_PLUGIN), the others keep their
# order; the core groups and the groups of the other plugins leave E2E_CODECS as it is
e2e_lead_codec() {   # <group>
    local p c rest=()
    p=$(e2e_group PLUGIN "$1")
    [ -n "$p" ] && e2e_is_codec "$p" || return 0
    for c in "${E2E_CODECS[@]}"; do [ "$c" = "$p" ] || rest+=("$c"); done
    E2E_CODECS=("$p" ${rest[@]+"${rest[@]}"})
}

# why a plugin group is left out, empty when it runs: a codec plugin's groups need it loaded,
# so they are left out when E2E_CODEC leaves the plugin out
e2e_group_skip() {
    local p; p=$(e2e_group PLUGIN "$1")
    [ -n "$p" ] && [ "$(e2e_plugin CODEC_AMBE "$p")" = 1 ] && ! e2e_is_codec "$p" &&
        echo "codec plugin $p is not in E2E_CODEC"
    return 0
}

# the environment of a group's E2E_RUN / E2E_WATCH script: e2e_env <stack> <group> <cmd...>
# (E2E_IMAGE: the group's image from build.sh, urfd-e2e-<group>:<tag>, empty without E2E_IMAGE_<group>)
e2e_env() {
    local s=$1 g=$2 p="e2e-$1"; shift 2
    E2E_STACK=$s E2E_PROJECT=$p E2E_URFD_A=$p-urfd-a-1 E2E_URFD_B=$p-urfd-b-1 \
    E2E_TCD_A=$p-tcd-a-1 E2E_TCD_B=$p-tcd-b-1 E2E_RUNNER=$p-runner-1 \
    E2E_DIR=$(e2e_group DIR "$g") E2E_ROOT=$E2E_SUITE E2E_TAG=${E2E_TAG:-latest} \
    E2E_IMAGE=$([ -n "$(e2e_group IMAGE "$g")" ] && echo "urfd-e2e-$g:${E2E_TAG:-latest}") "$@"
}
