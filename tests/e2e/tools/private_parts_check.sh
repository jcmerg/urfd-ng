#!/bin/bash
# Every test of the private group in exactly one of its parts (tools/private_run.sh): the tests
# collected per phase and part against those of the whole group. Needs the runner image, no stack.
#   tools/private_parts_check.sh      0 when it is so
cd "$(dirname "$0")/.."
phases="voice samenet samemaster notcd blocked off standby multiref devices_off devices_on devices_noplugin"
collect() {   # <phase> <pytest args>
    local ph=$1; shift
    docker run --rm -v "$(pwd):/e2e" -w /e2e -e PYTHONPATH=/e2e/lib -e E2E_PHASE="$ph" \
        -e PYTEST_ADDOPTS="-p e2e_pytest" urfd-e2e-runner:${E2E_TAG:-latest} \
        pytest --collect-only -q -p no:cacheprovider "$@" | grep '::'
}
all=$(for ph in $phases; do collect $ph tests/test_private.py tests/test_private_links.py; done | sort)
parts=$(
    collect voice tests/test_private.py -k "not message"
    collect voice tests/test_private.py -k message
    collect voice tests/test_private_links.py
    for ph in $phases; do [ $ph = voice ] || collect $ph tests/test_private.py tests/test_private_links.py; done
) || exit 1
parts=$(echo "$parts" | sort)
echo "whole group: $(echo "$all" | wc -l | tr -d ' ') tests, parts: $(echo "$parts" | wc -l | tr -d ' ')"
if [ "$all" = "$parts" ] && [ -z "$(echo "$parts" | uniq -d)" ]; then echo "ok: every test in exactly one part"; exit 0; fi
diff <(echo "$all") <(echo "$parts") | head -20
echo "$parts" | uniq -d | head
exit 1
