#!/bin/bash
# Group tcdcodecs (run_all.sh): P25 and M17 on tcd's own vocoders, a stack per tcd-a
# configuration (config-variants/op25, nop25, nobuiltin; tests/test_tcdcodecs.py).
#   tools/tcdcodecs_run.sh <stack> [<config> ...]   default: op25 nop25 nobuiltin
# The group's stack (run_all.sh started it) is started again with each configuration, on its
# network (no other group's network is taken); run_all.sh stops it at the end.
# Results: out/results/tcdcodecs/<config>/.
set -e
cd "$(dirname "$0")/.."
stack=$1; shift
configs=("$@"); [ ${#configs[@]} -gt 0 ] || configs=(op25 nop25 nobuiltin)
net=$(cat "out/stacks/$stack/net"); octet=${net##*.}
name=$stack; ini=/e2e/out/stacks/$name/config/tcd-a/tcd.ini
rc=0
for c in "${configs[@]}"; do
    echo "=== tcdcodecs $c"
    command rm -f "out/results/tcdcodecs/$c/result.txt"; mkdir -p "out/results/tcdcodecs/$c"
    ./stack.sh down "$name" >/dev/null 2>&1 || true
    E2E_VARIANT=$c ./stack.sh up "$name" $octet >/dev/null
    tools/wait_ready.sh "$name"
    ok=1
    state=$(docker inspect -f '{{.State.Status}}' "e2e-$name-tcd-a-1")
    [ "$state" = running ] || { echo "$c: tcd-a is $state"; ok=""; }
    # a codec plugin's overlay that chooses itself for P25 (CodecP25): OP25 is not loaded without
    # its line, test_tcdcodecs.py leaves itself out, Save writes that choice: those checks are left out
    p25=$(sed -nE 's/^[[:space:]]*CodecP25[[:space:]]*=[[:space:]]*([^[:space:]#]*).*/\1/p' "out/stacks/$name/config/tcd-a/tcd.ini" | tail -1)
    onplugin=""; [ -n "$p25" ] && [ "$p25" != op25 ] && onplugin=1 && echo "$c: CodecP25 = $p25, the OP25 checks are left out"
    # the same for M17 (CodecM17, e.g. tcd-a's first codec plugin): Codec2 is not loaded without its line
    m17=$(sed -nE 's/^[[:space:]]*CodecM17[[:space:]]*=[[:space:]]*([^[:space:]#]*).*/\1/p' "out/stacks/$name/config/tcd-a/tcd.ini" | tail -1)
    m17plugin=""; [ -n "$m17" ] && [ "$m17" != codec2 ] && m17plugin=1 && echo "$c: CodecM17 = $m17, the Codec2 check is left out"
    # without their lines tcd loads its own vocoders anyway, and says so
    want=""
    [ "$c" != op25 ] && [ -z "$onplugin" ] && want="op25"
    [ "$c" = nobuiltin ] && [ -z "$m17plugin" ] && want="$want codec2"
    for v in $want; do
        line=$(docker logs "e2e-$name-tcd-a-1" 2>&1 | grep "CodecPlugin $v is loaded without its line" || true)
        echo "$c: ${line:-no 'CodecPlugin $v is loaded without its line'}" | tee -a "out/results/tcdcodecs/$c/result.txt"
        [ -n "$line" ] || ok=""
    done
    ./stack.sh exec "$name" env TCDCODECS_CONFIG=$c TCDCODECS_INI=$ini pytest -q tests/test_tcdcodecs.py -p no:cacheprovider || ok=""
    if [ "$c" = nop25 ] && [ -z "$onplugin" ]; then
        # Save in the monitor (test_save_writes_codecp25) writes the op25 line it was loaded without
        line=$(grep -E '^CodecPlugin *= *op25' "out/stacks/$name/config/tcd-a/tcd.ini" || true)
        echo "$c: save: ${line:-no CodecPlugin = op25 line}" | tee -a "out/results/tcdcodecs/$c/result.txt"
        [ -n "$line" ] || ok=""
    fi
    if [ -n "$ok" ]; then echo "$c: PASS"; else echo "$c: FAIL"; rc=1; fi
done
exit $rc
