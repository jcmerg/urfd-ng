#!/bin/bash
# Builds the images and runs every test group in a stack of its own, then the
# cross-protocol matrix and the reflector link tests. Results: out/results/.
#
#   ./run_all.sh            all groups, one after the other
#   ./run_all.sh dmr svx    only these groups (dstar dmr ysfnxdn ysfvw p25m17usrp svx lost ambe ambemany ambe3000 report obp dcszero svxpause standby multiref tcdcodecs modaccess access service aprs private matrix matrix6 links links6 ipv6 ipv4only asan)
#   ./run_all.sh -p ...     the groups at once, each in its stack (output in out/logs/<group>.log, a summary at the end),
#                           at most E2E_MAX_PARALLEL stacks at a time (default 4, 0: all): each has two tcd
#                           coding in software and a runner rating with PESQ, more starve each other's timing
#                           private (42 minutes in one stack) runs as four stacks, private-calls, private-messages,
#                           private-links and private-rest (tools/private_run.sh); one of them can be named too
#   ./run_all.sh access-asan   <group>-asan runs a group on the sanitizer images, in a stack of its own
#                           (never the one of the normal run), the reports in out/results/<group>-asan/sanitizer.txt
#   ./run_all.sh -q ...     quick: without the tests that mostly wait for timers (@pytest.mark.slow:
#                           keepalives, timeouts, lockouts, a restart) and, without groups named, without
#                           matrix and links; for a change, the release run takes everything
#   tools/affected_groups.sh [<base>]   the groups a change touches, e.g. ./run_all.sh -p -q $(tools/affected_groups.sh main)
#   URFD_NG=<dir>           the urfd-ng checkout the images are built from (default the one this suite lives in, see build.sh)
#   E2E_NO_BUILD=1          use the images as they are (built by build.sh before); else build.sh builds
#                           the images the groups use (E2E_GROUPS)
#   E2E_FIXTURES=<dir>      the speech samples (default fixtures/), mounted at /e2e/fixtures in the runner
#   ./run_all.sh --list     every group with "core" or the plugin's tests/e2e it comes from
#
# Plugins bring their own groups (tests/e2e/e2e.conf in a plugin checkout, lib/discover.sh):
# they run with the core groups, their pytest files from /e2e/plugins/<dir> in the runner,
# or their E2E_RUN script; an E2E_WATCH script runs on the host while the group runs.
#
# obp: urfd-a's [OpenBridge] against HBlink3, HBlink4, FreeDMR and a Python peer, one urfd-a
# restart per phase (tools/obp_run.sh, tools/obp_peers.sh, tests/test_openbridge.py).
# dcszero: urfd-a's [DCSClient] linked to the runner playing a DCS reflector that sends only stream id 0
# (tools/dcszero_run.sh, tests/test_dcs_zero_sid.py).
# svxpause: urfd-a's [SvxReflector] linked to the runner playing an SvxReflector whose talker pauses
# (tools/svxpause_run.sh, tests/test_svx_pause.py).
# standby: a second tcd with StandbyModules = A next to tcd-a, tcd-a stopped, back and hung,
# with and without a password (tools/standby_run.sh, tests/test_standby.py).
# multiref: one tcd for urfd-a and urfd-b (two Reflector lines), urfd-b stopped, back, hung and
# with a wrong password (tools/multiref_run.sh, tests/test_multiref.py).
# tcdcodecs: P25 and M17 on tcd's own vocoders, the group's stack started again per tcd-a
# configuration op25, nop25, nobuiltin (tools/tcdcodecs_run.sh, tests/test_tcdcodecs.py).
# modaccess: module P open to M17 only ([Modules] ProtocolsP) and HideUnlisted = P
# (config-variants/modaccess, tests/test_module_access.py).
# access: [Access], who may listen and talk, on modules S, T and A, with reloads, and a program
# that decides and has the logins
# (config-variants/access, tools/access_run.sh, tests/test_access.py).
# service: the operator's own programs ([Service.<id>]) on the WebSocket path /service, with reloads
# (config-variants/service, tools/service_run.sh, tests/test_service.py), and together with [Access],
# translated texts and [APRS] (tests/test_together.py).
# aprs: urfd-a's [APRS] upload to a pretend APRS-IS server in the runner, a SIGHUP of urfd-a
# from the host when a test asks (config-variants/aprs, tools/aprs_run.sh, tests/test_aprs.py).
# private: private calls ([Private]) between hotspots and M17 clients, a listener on every side, in phases
# (config-variants/private, tools/private_run.sh, tests/test_private.py, test_private_links.py).
# Without a codec plugin for AMBE (tcd/plugins/<dir>/tests/e2e/e2e.conf, E2E_CODEC_AMBE=1) the
# tests marked needs_ambe are skipped (lib/e2e_pytest.py), the rest runs. The groups of a codec
# plugin that E2E_CODEC leaves out are left out too (one "skip" line each).
# asan: the matrix and the link tests on the sanitizer images (build.sh ... asan), a summary of
# the sanitizer reports in out/results/asan/sanitizer.txt.
set -e
cd "$(dirname "$0")"
. lib/discover.sh
e2e_discover
if [ "$1" = --list ]; then
    for g in "${E2E_CORE_GROUPS[@]}"; do printf '%s\tcore\n' "$g"; done
    for g in ${E2E_PLUGIN_GROUPS[@]+"${E2E_PLUGIN_GROUPS[@]}"}; do
        why=$(e2e_group_skip "$g")
        printf '%s\t%s%s\n' "$g" "$(e2e_group DIR "$g")" "${why:+	left out: $why}"
    done
    exit 0
fi
parallel=""; quick=""
while getopts "pq" opt; do
    case "$opt" in p) parallel=1;; q) quick=1;; *) exit 1;; esac
done
shift $((OPTIND - 1))
groups=("$@")
if [ ${#groups[@]} -eq 0 ]; then
    groups=(dstar dmr ysfnxdn ysfvw p25m17usrp svx lost ambe ambemany ambe3000 report obp dcszero svxpause standby multiref tcdcodecs modaccess access service aprs private ipv6
            ${E2E_PLUGIN_GROUPS[@]+"${E2E_PLUGIN_GROUPS[@]}"})
    [ -n "$quick" ] || groups+=(matrix links)
fi
# a codec plugin's groups without that plugin loaded (E2E_CODEC leaves it out): left out
run=()
for g in "${groups[@]}"; do
    why=$(e2e_group_skip "$g")
    if [ -n "$why" ]; then echo "skip $g: $why"; else run+=("$g"); fi
done
groups=(${run[@]+"${run[@]}"})
[ ${#groups[@]} -gt 0 ] || { echo "no group to run"; exit 0; }
[ -n "$quick" ] && export E2E_QUICK=1

if [ -z "$E2E_NO_BUILD" ]; then
    E2E_GROUPS="${groups[*]//-asan/}" ./build.sh
    case " ${groups[*]} " in *" asan "*) E2E_GROUPS=asan ./build.sh "" latest asan;; esac
    case " ${groups[*]} " in *-asan\ *) E2E_GROUPS="${groups[*]//-asan/}" ./build.sh "" latest asan;; esac
fi

testfile() {   # bash 3.2 (macOS): no associative arrays
    case "$1" in
        dstar) echo test_dstar.py test_dcs_unknown_header.py;; dmr) echo test_dmr.py test_mmdvmclient_echo.py test_mmdvmclient_unknown_id.py;; ysfnxdn) echo test_ysf_nxdn.py;;
        p25m17usrp) echo test_p25_m17_usrp.py;; ysfvw) echo test_ysf_vw.py;; svx) echo test_svx.py;;
        lost) echo test_lost_frames.py;; ipv6) echo test_ipv6.py;; obp) echo test_openbridge.py;; ambe) echo test_ambe.py test_tcd_direct.py;; ambemany) echo test_ambe_many.py test_ambe_balance.py;; ambe3000) echo test_ambe_many.py;; report) echo test_stream_report.py;; modaccess) echo test_module_access.py;;
    esac
}

# one group in its stack; 1 when its tests fail
run_group() {
    # g: the stack's name; grp: the group it runs (<group>-asan: on the sanitizer images)
    local g=$1 octet=$2 rc=0 grp=${1%-asan} base part=""
    base=$grp
    case "$grp" in private-*) base=private; part=${grp#private-};; esac
    echo "=== $g (172.30.$octet.0/24)"
    # the sanitizer images for every ./stack.sh of this group (an environment of its own)
    local E2E_ASAN=""; { [ "$g" = asan ] || [ "$grp" != "$g" ]; } && E2E_ASAN=1
    [ -z "$E2E_ASAN" ] || rm -rf "out/e2e-$g"
    export E2E_ASAN
    case "$base" in ipv4only|modaccess|access|service|aprs|private) E2E_VARIANT=$base ./stack.sh up "$g" $octet >/dev/null;; *) ./stack.sh up "$g" $octet >/dev/null;; esac
    tools/wait_ready.sh "$g"
    # a plugin group's host helper, for as long as the group runs (TERM then reaches only the
    # script itself: a watcher that starts children traps TERM and stops them)
    local wpid="" pdir=""
    if e2e_is_plugin_group "$g"; then
        pdir=$(e2e_group DIR "$g")
        if [ -n "$(e2e_group WATCH "$g")" ]; then
            e2e_env "$g" "$g" exec "$pdir/$(e2e_group WATCH "$g")" "$g" &
            wpid=$!
        fi
    fi
    # links6: urfd-a's connectors and the URF interlink to urfd-b's IPv6 address, and back
    if [ "$grp" = links6 ]; then
        c="out/stacks/$g/config"
        # (sed -i.bak and rm: the form BSD and GNU sed both take)
        for f in "$c/urfd-a/urfd.ini" "$c/urfd-a/urfd.interlink"; do
            sed -i.bak "s/172\.30\.$octet\.20/fd00:30:$octet::20/g" "$f" && rm -f "$f.bak"
        done
        sed -i.bak "s/172\.30\.$octet\.10/fd00:30:$octet::10/g" "$c/urfd-b/urfd.interlink" && rm -f "$c/urfd-b/urfd.interlink.bak"
        # (wait_ready.sh would see the lines of before the restart): the links' retries
        ./stack.sh restart "$g" urfd-a >/dev/null && ./stack.sh restart "$g" urfd-b >/dev/null && sleep 20
    fi
    # ambe: tcd-a with a pretend DV3003 (tools/ambe_stack.sh)
    if [ "$grp" = ambe ]; then tools/ambe_stack.sh up "$g"; fi
    if [ "$grp" = ambemany ]; then tools/ambe_stack.sh up "$g" 4; fi
    if [ "$grp" = ambe3000 ]; then tools/ambe_stack.sh up "$g" 6 3000; fi
    if [ -n "$pdir" ]; then
        if [ -n "$(e2e_group RUN "$g")" ]; then
            e2e_env "$g" "$g" "$pdir/$(e2e_group RUN "$g")" "$g" || rc=1
        else
            local pin="/e2e/plugins/$(e2e_group PLUGIN "$g")"
            ./stack.sh exec "$g" pytest -q $(for f in $(e2e_group FILES "$g"); do echo "$pin/$f"; done) -p no:cacheprovider || rc=1
        fi
    else case "$grp" in
        matrix) ./stack.sh exec "$g" python3 tests/matrix.py --module A --label A || rc=1
                ./stack.sh exec "$g" python3 tests/matrix.py --module A --only usrp --parallel B --label A_parallelB || rc=1 ;;
        # every protocol over IPv6 (USRP talks to the address in [USRP] IPAddress, the IPv4 one)
        matrix6) ./stack.sh exec "$g" python3 tests/matrix.py --module A --ipv6 --label A_ipv6 || rc=1 ;;
        links|links6) ./stack.sh exec "$g" python3 tests/links.py || rc=1 ;;
        asan)   ./stack.sh exec "$g" python3 tests/matrix.py --module A --label asan || rc=1
                ./stack.sh exec "$g" python3 tests/matrix.py --module A --only usrp,mmdvm --parallel B --label asan_parallelB || rc=1
                ./stack.sh exec "$g" env LINKS_LABEL=_asan python3 tests/links.py || rc=1 ;;
        ipv4only) ./stack.sh exec "$g" pytest -q tests/test_ipv4only.py tests/test_svx.py -p no:cacheprovider || rc=1
                  ./stack.sh exec "$g" python3 tests/links.py || rc=1 ;;
        obp)    tools/obp_run.sh "$g" || rc=1 ;;
        dcszero) tools/dcszero_run.sh "$g" || rc=1 ;;
        svxpause) tools/svxpause_run.sh "$g" || rc=1 ;;
        standby) tools/standby_run.sh "$g" || rc=1 ;;
        multiref) tools/multiref_run.sh "$g" || rc=1 ;;
        tcdcodecs) tools/tcdcodecs_run.sh "$g" || rc=1 ;;
        access) tools/access_run.sh "$g" || rc=1 ;;
        service) tools/service_run.sh "$g" || rc=1 ;;
        aprs)   tools/aprs_run.sh "$g" || rc=1 ;;
        private|private-*) PRIVATE_PART=$part tools/private_run.sh "$g" || rc=1 ;;
        ambe3000) AMBE_DEVICES=6 AMBE_KIND=3000 ./stack.sh exec "$g" pytest -q "tests/$(testfile "$grp")" -p no:cacheprovider || rc=1 ;;
        ambemany) ./stack.sh exec "$g" pytest -q $(for f in $(testfile "$grp"); do echo "tests/$f"; done) -p no:cacheprovider || rc=1
                  tools/tcd_link_run.sh "$g" || rc=1 ;;
        *)      ./stack.sh exec "$g" pytest -q $(for f in $(testfile "$grp"); do echo "tests/$f"; done) -p no:cacheprovider || rc=1 ;;
    esac; fi
    if [ -n "$wpid" ]; then kill "$wpid" 2>/dev/null || true; wait "$wpid" 2>/dev/null || true; fi
    case "$grp" in ambe|ambemany|ambe3000) tools/ambe_stack.sh down "$g";; esac
    ./stack.sh down "$g" >/dev/null
    if [ -n "$E2E_ASAN" ]; then   # the reports, most frequent first
        mkdir -p out/results/$g
        for f in out/e2e-$g/*/*san*; do
            [ -f "$f" ] || continue
            echo "== $f"
            grep -hE "runtime error|ERROR: AddressSanitizer|^    #[0-4] " "$f" | sort | uniq -c | sort -rn | head -30
        done > out/results/$g/sanitizer.txt
        echo "sanitizer reports: out/results/$g/sanitizer.txt ($(grep -c '^== ' out/results/$g/sanitizer.txt) files)"
    fi
    return $rc
}

# private as its four parts at once; one stack after the other it stays one
if [ -n "$parallel" ]; then
    run=()
    for g in "${groups[@]}"; do
        if [ "$g" = private ]; then run+=(private-calls private-messages private-links private-rest); else run+=("$g"); fi
    done
    groups=("${run[@]}")
fi
octet=50
rc=0
if [ -z "$parallel" ]; then
    for g in "${groups[@]}"; do
        octet=$((octet + 1))
        run_group "$g" $octet || rc=1
    done
    exit $rc
fi

mkdir -p out/logs
max=${E2E_MAX_PARALLEL:-4}
pids=()
for g in "${groups[@]}"; do
    octet=$((octet + 1))
    # bash 3.2 (macOS) has no wait -n: wait for a free place by the running jobs
    while [ "$max" -gt 0 ] && [ "$(jobs -rp | wc -l)" -ge "$max" ]; do sleep 2; done
    ( run_group "$g" $octet > "out/logs/$g.log" 2>&1 ) &
    pids+=($!)
done
i=0
for g in "${groups[@]}"; do
    if wait "${pids[$i]}"; then r=ok; else r=FAILED; rc=1; fi
    echo "$g: $r - $(grep -E 'passed|failed|error' "out/logs/$g.log" | tail -1)"
    i=$((i + 1))
done
exit $rc
